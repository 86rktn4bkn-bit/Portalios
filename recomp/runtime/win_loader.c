// Chargeur Windows (Portalios) : modules PE préparés par tools/winprep.py
// (DllMain __stdcall dans l'ordre des dépendances, TLS statique, rappels TLS),
// LoadLibrary/GetProcAddress/GetModuleHandle, image factice de hl2.exe, ligne de
// commande, entrée par LauncherMain de launcher.dll ; et le routeur des imports
// « dll!fonction » vers les tables WinApi des fichiers win_*.c.
#include "win32.h"
#include <ctype.h>
#include <pthread.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>

// ---- Tables WinApi -----------------------------------------------------------
static WinTable *tables;
void win_register_table(WinTable *table) { table->next = tables; tables = table; }
typedef struct { const char *name; const WinApi *api; } Slot;
static Slot *index_slots;
static size_t index_capacity;
static uint64_t hash_name(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) h = (h ^ (uint8_t)*s++) * 1099511628211ull; return h; }
static void build_index(void) {
    size_t total = 0;
    for (WinTable *t = tables; t; t = t->next) total += t->count;
    index_capacity = 16;
    while (index_capacity < total * 2) index_capacity *= 2;
    index_slots = calloc(index_capacity, sizeof(*index_slots));
    for (WinTable *t = tables; t; t = t->next)
        for (size_t i = 0; i < t->count; ++i) {
            size_t at = hash_name(t->apis[i].name) & (index_capacity - 1);
            while (index_slots[at].name) {
                if (!strcmp(index_slots[at].name, t->apis[i].name)) { fprintf(stderr, "[win] %s declared twice\n", t->apis[i].name); break; }
                at = (at + 1) & (index_capacity - 1);
            }
            index_slots[at] = (Slot){t->apis[i].name, &t->apis[i]};
        }
}
const WinApi *win_find_api(const char *name) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, build_index);
    for (size_t at = hash_name(name) & (index_capacity - 1); index_slots[at].name; at = (at + 1) & (index_capacity - 1))
        if (!strcmp(index_slots[at].name, name)) return index_slots[at].api;
    return NULL;
}
int win_has_api(const char *dll, const char *function) {
    char name[160];
    snprintf(name, sizeof(name), "%s!%s", dll, function);
    return win_find_api(name) != NULL;
}
// Pouls (journal) : dernier appel Windows du thread principal, pour voir où un
// écran noir s'arrête sans débogueur (iPhone). Écrit sans verrou : indicatif.
static const char *volatile main_last_api;
static volatile uint32_t main_last_caller, main_in_api;
static volatile unsigned long api_calls;
static pthread_t main_thread_id;
static void run_api(CPU *c, const WinApi *api) {
    uint32_t ret = R32(c->esp);
    __atomic_add_fetch(&api_calls, 1, __ATOMIC_RELAXED);
    int on_main = pthread_equal(pthread_self(), main_thread_id);
    if (on_main) { main_last_api = api->name; main_last_caller = ret; main_in_api = 1; }
    api->fn(c);
    if (on_main) main_in_api = 0;
    if (api->args > 0) {
        // __stdcall : l'appelé retire ses arguments. L'adresse de retour (éventuellement
        // déjà remplacée par la fonction elle-même) monte au-dessus des arguments ;
        // rt_return la dépile ensuite comme pour un appel cdecl.
        uint32_t now = R32(c->esp);
        (void)ret;
        c->esp += 4u * (uint32_t)api->args;
        W32(c->esp, now);
    }
}
static int win_handler(CPU *c, const char *name, void *data) { (void)name; run_api(c, data); return 1; }
static int win_shim(CPU *c, const char *name) {
    const WinApi *api = strchr(name, '!') ? win_find_api(name) : NULL;
    if (!api) return 0;
    run_api(c, api);
    return 1;
}
static int win_resolve(const char *name, RtShimRoute *route) {
    const WinApi *api = strchr(name, '!') ? win_find_api(name) : NULL;
    if (!api) return 0;
    route->handler = win_handler; route->data = (void *)api;
    return 1;
}
RT_SHIM_PROVIDER_RESOLVER(win_shim, win_resolve)

// ---- Modules ----------------------------------------------------------------
enum { MOD_NONE, MOD_LOADING, MOD_READY, MOD_FAILED };
static unsigned char *module_state;
static unsigned *module_refs;
static unsigned char *module_no_thread_calls;
static pthread_mutex_t loader_lock = PTHREAD_MUTEX_INITIALIZER;   // pour l'énumération des modules prêts
#define EXE_BASE 0x00400000u
uint32_t win_exe_base(void) { return EXE_BASE; }

static void ensure_state(void) {
    if (module_state) return;
    module_state = calloc(rt_module_count + 1, 1);
    module_refs = calloc(rt_module_count + 1, sizeof(*module_refs));
    module_no_thread_calls = calloc(rt_module_count + 1, 1);
}
int win_program_is_pe(const char *program) {
    size_t n = program ? strlen(program) : 0;
    return n > 4 && !strcasecmp(program + n - 4, ".dll");
}
static const char *base_name(const char *path) {
    const char *slash = path;
    for (const char *p = path; *p; ++p) if (*p == '\\' || *p == '/' || *p == ':') slash = p + 1;
    return slash;
}
static const GuestModule *module_named(const char *path) {
    const char *name = base_name(path);
    size_t n = strlen(name);
    for (size_t i = 0; i < rt_module_count; ++i) {
        const char *candidate = rt_modules[i].name;
        if (!strcasecmp(candidate, name)) return &rt_modules[i];
        // « engine » sans extension : LoadLibrary ajoute « .dll ».
        size_t m = strlen(candidate);
        if (m == n + 4 && !strncasecmp(candidate, name, n) && !strcasecmp(candidate + n, ".dll")) return &rt_modules[i];
    }
    return NULL;
}
static uint32_t pe_header(uint32_t base) { return base + R32(base + 0x3c); }
static uint32_t pe_size(uint32_t base) { return R32(pe_header(base) + 24 + 56); }
const GuestModule *win_module_by_handle(uint32_t handle) {
    for (size_t i = 0; i < rt_module_count; ++i) if (rt_modules[i].base == handle) return &rt_modules[i];
    return NULL;
}
const GuestModule *win_module_by_address(uint32_t address) {
    for (size_t i = 0; i < rt_module_count; ++i) {
        uint32_t base = rt_modules[i].base;
        if (address >= base && address < base + pe_size(base)) return &rt_modules[i];
    }
    return NULL;
}
static int is_loaded(const GuestModule *m) { ensure_state(); return module_state[m - rt_modules] == MOD_READY || module_state[m - rt_modules] == MOD_LOADING; }

// Modules système : poignées factices non projetées (une lecture invitée y piège
// avec un message clair). GetProcAddress n'y trouve que ce que win_*.c implémente.
static const char *const system_modules[] = {
    "kernel32.dll", "ntdll.dll", "user32.dll", "gdi32.dll", "advapi32.dll", "shell32.dll", "ole32.dll",
    "oleaut32.dll", "winmm.dll", "ws2_32.dll", "wsock32.dll", "imm32.dll", "shlwapi.dll", "rpcrt4.dll",
    "wininet.dll", "version.dll", "kernelbase.dll", NULL};
#define SYSTEM_BASE 0x7f000000u
static int system_module_index(const char *path) {
    const char *name = base_name(path);
    for (int i = 0; system_modules[i]; ++i) {
        size_t n = strlen(system_modules[i]) - 4;
        if (!strcasecmp(name, system_modules[i]) || (strlen(name) == n && !strncasecmp(name, system_modules[i], n))) return i;
    }
    return -1;
}
static const char *system_module_by_handle(uint32_t handle) {
    if (handle < SYSTEM_BASE || (handle - SYSTEM_BASE) % 0x10000) return NULL;
    uint32_t i = (handle - SYSTEM_BASE) / 0x10000;
    for (uint32_t k = 0; system_modules[k]; ++k) if (k == i) return system_modules[k];
    return NULL;
}

static void call_tls_callbacks(CPU *c, const GuestModule *m, uint32_t reason) {
    uint32_t pe = pe_header(m->base), rva = R32(pe + 24 + 96 + 9 * 8);
    if (!rva) return;
    uint32_t list = R32(m->base + rva + 12);
    for (; list && R32(list); list += 4) {
        uint32_t args[] = {m->base, reason, 0};
        rt_invoke_stdcall(c, R32(list), args, 3);
    }
}
void win_static_tls_register(CPU *c, uint32_t start, uint32_t end, uint32_t index_address, uint32_t zero_fill);
static int initialize(CPU *c, const GuestModule *m) {
    ensure_state();
    size_t i = (size_t)(m - rt_modules);
    if (module_state[i] == MOD_READY || module_state[i] == MOD_LOADING) return 0;
    if (module_state[i] == MOD_FAILED) return -1;
    module_state[i] = MOD_LOADING;
    for (size_t k = 0; k < m->needed_count; ++k) {
        const GuestModule *dependency = module_named(m->needed[k]);
        if (dependency && initialize(c, dependency)) { module_state[i] = MOD_FAILED; return -1; }
    }
    uint32_t pe = pe_header(m->base), tls = R32(pe + 24 + 96 + 9 * 8);
    if (tls) {
        uint32_t dir = m->base + tls;
        win_static_tls_register(c, R32(dir), R32(dir + 4), R32(dir + 8), R32(dir + 16));
    }
    call_tls_callbacks(c, m, 1);
    int ok = 1;
    if (m->entry) {
        fprintf(stderr, "[win] DllMain %s (PROCESS_ATTACH)\n", m->name);
        uint32_t args[] = {m->base, 1, 0};
        ok = rt_invoke_stdcall(c, m->entry, args, 3) != 0;
    }
    pthread_mutex_lock(&loader_lock);
    module_state[i] = ok ? MOD_READY : MOD_FAILED;
    pthread_mutex_unlock(&loader_lock);
    if (!ok) fprintf(stderr, "[win] %s: DllMain failed\n", m->name);
    return ok ? 0 : -1;
}
void win_thread_attach_all(CPU *c, int reason) {
    ensure_state();
    for (size_t i = 0; i < rt_module_count; ++i) {
        if (module_state[i] != MOD_READY) continue;
        call_tls_callbacks(c, &rt_modules[i], (uint32_t)reason);
        if (rt_modules[i].entry && !module_no_thread_calls[i]) {
            uint32_t args[] = {rt_modules[i].base, (uint32_t)reason, 0};
            rt_invoke_stdcall(c, rt_modules[i].entry, args, 3);
        }
    }
}
uint32_t win_load_library(CPU *c, const char *path) {
    if (!path) return 0;
    const GuestModule *m = module_named(path);
    if (m) {
        if (initialize(c, m)) { win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); return 0; }
        ++module_refs[m - rt_modules];
        return m->base;
    }
    int system = system_module_index(path);
    if (system >= 0) return SYSTEM_BASE + 0x10000u * (uint32_t)system;
    fprintf(stderr, "[win] LoadLibrary(%s): not available\n", path);
    win_set_error(c, WIN_ERROR_MOD_NOT_FOUND);
    return 0;
}

static void k_LoadLibraryA(CPU *c) { RET(win_load_library(c, win_guest_ansi(ARG(0)))); }
static void k_LoadLibraryW(CPU *c) {
    char path[1024]; win_wide_to_utf8(ARG(0), path, sizeof(path));
    RET(win_load_library(c, ARG(0) ? path : NULL));
}
static void k_LoadLibraryExA(CPU *c) {
    // LOAD_LIBRARY_AS_DATAFILE (2) / AS_IMAGE_RESOURCE (0x20) : pas de ressources ici.
    if (ARG(2) & 0x22) { win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); RET(0); }
    RET(win_load_library(c, win_guest_ansi(ARG(0))));
}
static void k_LoadLibraryExW(CPU *c) {
    char path[1024]; win_wide_to_utf8(ARG(0), path, sizeof(path));
    if (ARG(2) & 0x22) { win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); RET(0); }
    // La CRT universelle sonde « api-ms-win-core-*.dll » : absent, elle passe à kernel32.
    if (!strncasecmp(base_name(path), "api-ms-", 7) || !strncasecmp(base_name(path), "ext-ms-", 7)) {
        win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); RET(0);
    }
    RET(win_load_library(c, path));
}
static void k_FreeLibrary(CPU *c) {
    const GuestModule *m = win_module_by_handle(ARG(0));
    if (m && module_refs[m - rt_modules]) --module_refs[m - rt_modules];   // jamais déchargé (code AOT)
    RET(1);
}
static void k_DisableThreadLibraryCalls(CPU *c) {
    const GuestModule *m = win_module_by_handle(ARG(0));
    ensure_state();
    if (m) module_no_thread_calls[m - rt_modules] = 1;
    RET(1);
}
static uint32_t module_handle(CPU *c, const char *name) {
    if (!name) return EXE_BASE;
    const GuestModule *m = module_named(name);
    if (m) return is_loaded(m) ? m->base : 0;
    int system = system_module_index(name);
    if (system >= 0) return SYSTEM_BASE + 0x10000u * (uint32_t)system;
    const char *b = base_name(name);
    if (!strcasecmp(b, "hl2.exe") || !strcasecmp(b, "hl2")) return EXE_BASE;
    win_set_error(c, WIN_ERROR_MOD_NOT_FOUND);
    return 0;
}
static void k_GetModuleHandleA(CPU *c) { RET(module_handle(c, win_guest_ansi(ARG(0)))); }
static void k_GetModuleHandleW(CPU *c) {
    char name[512];
    if (!ARG(0)) RET(EXE_BASE);
    win_wide_to_utf8(ARG(0), name, sizeof(name));
    RET(module_handle(c, name));
}
static void k_GetModuleHandleExW(CPU *c) {
    uint32_t flags = ARG(0), name = ARG(1), out = ARG(2), handle = 0;
    if (flags & 4) {   // GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
        const GuestModule *m = win_module_by_address(name);
        handle = m ? m->base : (name >= EXE_BASE && name < EXE_BASE + 0x1000 ? EXE_BASE : 0);
    } else if (!name) handle = EXE_BASE;
    else { char text[512]; win_wide_to_utf8(name, text, sizeof(text)); handle = module_handle(c, text); }
    if (out) W32(out, handle);
    if (!handle) win_set_error(c, WIN_ERROR_MOD_NOT_FOUND);
    RET(handle != 0);
}
static void k_GetProcAddress(CPU *c) {
    uint32_t handle = ARG(0), name = ARG(1);
    char wanted[160];
    if (name < 0x10000) snprintf(wanted, sizeof(wanted), "#%u", name);
    else snprintf(wanted, sizeof(wanted), "%s", (const char *)GPTR(name));
    const GuestModule *m = win_module_by_handle(handle);
    if (m) {
        uint32_t address = rt_module_symbol(m, wanted);
        if (!address) { win_set_error(c, WIN_ERROR_PROC_NOT_FOUND); fprintf(stderr, "[win] GetProcAddress(%s, %s): absent\n", m->name, wanted); }
        RET(address);
    }
    const char *system = system_module_by_handle(handle);
    if (system) {
        char dll[64];
        snprintf(dll, sizeof(dll), "%s", system);
        dll[strlen(dll) - 4] = 0;
        char full[256];
        // kernelbase/ntdll : mêmes fonctions que kernel32 quand elles existent.
        const char *owner = !strcmp(dll, "kernelbase") || !strcmp(dll, "ntdll") ? "kernel32" : dll;
        snprintf(full, sizeof(full), "%s!%s", owner, wanted);
        if (win_find_api(full)) RET(rt_dynamic_import(full));
        win_set_error(c, WIN_ERROR_PROC_NOT_FOUND);
        RET(0);
    }
    win_set_error(c, WIN_ERROR_INVALID_HANDLE);
    RET(0);
}
static const char *module_directory(const char *name) {
    static const char *const game_bin[] = {"client.dll", "server.dll", "gamepadui.dll", NULL};
    for (int i = 0; game_bin[i]; ++i) if (!strcasecmp(name, game_bin[i])) return WIN_ROOT "\\portal\\bin\\";
    return WIN_ROOT "\\bin\\";
}
static size_t module_file_name(uint32_t handle, char *out, size_t size) {
    const GuestModule *m = handle && handle != EXE_BASE ? win_module_by_handle(handle) : NULL;
    if (handle && handle != EXE_BASE && !m) return 0;
    if (!m) return (size_t)snprintf(out, size, "%s\\hl2.exe", WIN_ROOT);
    return (size_t)snprintf(out, size, "%s%s", module_directory(m->name), m->name);
}
static void k_GetModuleFileNameA(CPU *c) {
    char path[512]; size_t n = module_file_name(ARG(0), path, sizeof(path));
    uint32_t out = ARG(1), size = ARG(2);
    if (!n) { win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); RET(0); }
    if (!size) RET(0);
    if (n >= size) { memcpy(GPTR(out), path, size - 1); W8(out + size - 1, 0); win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(size); }
    memcpy(GPTR(out), path, n + 1);
    RET(n);
}
static void k_GetModuleFileNameW(CPU *c) {
    char path[512]; size_t n = module_file_name(ARG(0), path, sizeof(path));
    uint32_t out = ARG(1), size = ARG(2);
    if (!n) { win_set_error(c, WIN_ERROR_MOD_NOT_FOUND); RET(0); }
    if (!size) RET(0);
    size_t written = win_utf8_to_wide(path, out, size);
    if (written + 1 >= size && n >= size) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(size); }
    RET(written);
}

// ---- Ligne de commande, image de hl2.exe, sortie -----------------------------
static uint32_t command_a, command_w, command_tail;
uint32_t win_command_line_a(void) { return command_a; }
uint32_t win_command_line_w(void) { return command_w; }
static void make_exe_image(void) {
    rt_map(EXE_BASE, 0x1000);
    uint8_t *p = GPTR(EXE_BASE);
    memset(p, 0, 0x1000);
    p[0] = 'M'; p[1] = 'Z'; W32(EXE_BASE + 0x3c, 0x40);
    uint32_t pe = EXE_BASE + 0x40;
    memcpy(GPTR(pe), "PE\0\0", 4);
    W16(pe + 4, 0x14c); W16(pe + 6, 0); W16(pe + 20, 0xe0); W16(pe + 22, 0x0102);
    uint32_t opt = pe + 24;
    W16(opt, 0x10b); W32(opt + 28, EXE_BASE); W32(opt + 32, 0x1000); W32(opt + 36, 0x200);
    W16(opt + 40, 6); W16(opt + 48, 6); W32(opt + 56, 0x1000); W32(opt + 60, 0x400); W16(opt + 68, 2);
    W32(opt + 72, 0x100000); W32(opt + 76, 0x1000); W32(opt + 92, 16);
}
static void make_command_line(int argc, char **argv) {
    char line[8192];
    size_t at = (size_t)snprintf(line, sizeof(line), "\"%s\\hl2.exe\"", WIN_ROOT);
    size_t tail = at + 1;
    for (int i = 0; i < argc && at + 4 < sizeof(line); ++i) {
        int quote = !argv[i][0] || strpbrk(argv[i], " \t") != NULL;
        at += (size_t)snprintf(line + at, sizeof(line) - at, quote ? " \"%s\"" : " %s", argv[i]);
    }
    command_a = rt_guest_strdup(line);
    command_tail = command_a + (uint32_t)(tail < at ? tail : at);
    command_w = rt_alloc((uint32_t)(strlen(line) + 1) * 2);
    win_utf8_to_wide(line, command_w, strlen(line) + 1);
}
static void k_GetCommandLineA(CPU *c) { RET(command_a); }
static void k_GetCommandLineW(CPU *c) { RET(command_w); }
void win_exit_process(CPU *c, uint32_t code) {
    (void)c;
    fprintf(stderr, "[win] ExitProcess(%u)\n", code);
    fflush(NULL);
    _exit((int)code);
}
static void k_ExitProcess(CPU *c) { win_exit_process(c, ARG(0)); }

int rt_win_mode;   // 1 : jeu Windows (conventions MSVC pour les ponts, steam.c)
static void *heartbeat(void *unused) {
    (void)unused;
    unsigned long before = 0;
    for (unsigned seconds = 15;; seconds += 15) {
        sleep(15);
        unsigned long now = __atomic_load_n(&api_calls, __ATOMIC_RELAXED);
        const char *name = main_last_api;
        uint32_t caller = main_last_caller;
        const GuestModule *m = caller ? win_module_by_address(caller) : NULL;
        fprintf(stderr, "[win] alive %u s: %lu Windows calls (+%lu); main thread %s %s from %s+%#x\n", seconds, now,
                now - before, main_in_api ? "inside" : "last called", name ? name : "-", m ? m->name : "?",
                m ? caller - m->base : caller);
        before = now;
    }
    return NULL;
}

int rt_win_main(CPU *c, const char *program, int argc, char **argv) {
    rt_win_mode = 1;
    main_thread_id = pthread_self();
    pthread_t beat;
    if (!pthread_create(&beat, NULL, heartbeat, NULL)) pthread_detach(beat);
    make_exe_image();
    make_command_line(argc, argv);
    rt_teb(c);
    win_teb_set_stack(c, 0x70800000u, 0x70000000u);
    win_thread_tls_setup(c);
    fprintf(stderr, "[win] command line: %s\n", (const char *)GPTR(command_a));
    const GuestModule *launcher = module_named(program);
    if (!launcher) { fprintf(stderr, "[win] %s is not a prepared module\n", program); return 2; }
    if (initialize(c, launcher)) return 2;
    ++module_refs[launcher - rt_modules];
    uint32_t entry = rt_module_symbol(launcher, "LauncherMain");
    if (!entry) { fprintf(stderr, "[win] %s: LauncherMain is absent\n", program); return 2; }
    fprintf(stderr, "[win] LauncherMain at %#x\n", entry);
    uint32_t args[] = {EXE_BASE, 0, command_tail, 1};
    int result = (int32_t)rt_invoke(c, entry, args, 4);
    fprintf(stderr, "[win] LauncherMain returned %d\n", result);
    return result;
}

static const WinApi loader_apis[] = {
    {"kernel32!LoadLibraryA", k_LoadLibraryA, 1}, {"kernel32!LoadLibraryW", k_LoadLibraryW, 1},
    {"kernel32!LoadLibraryExA", k_LoadLibraryExA, 3}, {"kernel32!LoadLibraryExW", k_LoadLibraryExW, 3},
    {"kernel32!FreeLibrary", k_FreeLibrary, 1}, {"kernel32!DisableThreadLibraryCalls", k_DisableThreadLibraryCalls, 1},
    {"kernel32!GetModuleHandleA", k_GetModuleHandleA, 1}, {"kernel32!GetModuleHandleW", k_GetModuleHandleW, 1},
    {"kernel32!GetModuleHandleExW", k_GetModuleHandleExW, 3}, {"kernel32!GetProcAddress", k_GetProcAddress, 2},
    {"kernel32!GetModuleFileNameA", k_GetModuleFileNameA, 3}, {"kernel32!GetModuleFileNameW", k_GetModuleFileNameW, 3},
    {"kernel32!GetCommandLineA", k_GetCommandLineA, 0}, {"kernel32!GetCommandLineW", k_GetCommandLineW, 0},
    {"kernel32!ExitProcess", k_ExitProcess, 1},
};
WIN_TABLE(loader_apis)
