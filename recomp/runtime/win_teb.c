// TEB/PEB Windows (segment fs:), TLS (TlsAlloc et TLS statique du répertoire
// TLS des modules PE), dernière erreur, appel __stdcall, chaînes UTF-16.
//
// Disposition TEB 32 bits : 0x00 ExceptionList (chaîne SEH), 0x04 StackBase,
// 0x08 StackLimit, 0x18 Self, 0x20 ClientId (processus, thread), 0x2C
// ThreadLocalStoragePointer, 0x30 PEB, 0x34 LastErrorValue, 0xE10 TlsSlots[64],
// 0xF94 TlsExpansionSlots.
#include "win32.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#define TEB_SIZE 0x2000u
#define TLS_SLOTS 64u
#define TLS_EXPANSION 1024u
#define PEB_SIZE 0x1000u

typedef struct TebEntry { uint32_t tid, teb, tls_array; struct TebEntry *next; } TebEntry;
static TebEntry *tebs;
static pthread_mutex_t teb_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t peb_address;
static uint32_t next_thread_id = 0x1004;

uint32_t win_peb(void) {
    if (!peb_address) {
        peb_address = rt_alloc_page_aligned(PEB_SIZE);
        if (!peb_address) return 0;
        memset(GPTR(peb_address), 0, PEB_SIZE);
        W32(peb_address + 0x08, win_exe_base());       // ImageBaseAddress
        W32(peb_address + 0x18, 0x00ff0000u);          // ProcessHeap (poignée factice, voir win_kernel32.c)
        W32(peb_address + 0x64, (uint32_t)sysconf(_SC_NPROCESSORS_ONLN));   // NumberOfProcessors
        W32(peb_address + 0xa4, 6); W32(peb_address + 0xa8, 2);             // OSMajor/MinorVersion
        W16(peb_address + 0xac, 9200); W32(peb_address + 0xb0, 2);         // OSBuildNumber, OSPlatformId
    }
    return peb_address;
}

static TebEntry *find_entry(uint32_t tid) {
    for (TebEntry *e = tebs; e; e = e->next) if (e->tid == tid) return e;
    return NULL;
}

uint32_t rt_teb(CPU *c) {
    static _Thread_local uint32_t cached_tid, cached_teb;
    if (!c->tid) c->tid = 1;
    if (cached_teb && cached_tid == c->tid) return cached_teb;
    pthread_mutex_lock(&teb_lock);
    TebEntry *e = find_entry(c->tid);
    if (!e) {
        uint32_t teb = rt_alloc_page_aligned(TEB_SIZE);
        e = calloc(1, sizeof(*e));
        if (!teb || !e) { pthread_mutex_unlock(&teb_lock); rt_trap(c, c->eip, "cannot allocate a Windows TEB"); }
        memset(GPTR(teb), 0, TEB_SIZE);
        W32(teb + 0x00, 0xffffffffu);                  // fin de chaîne SEH
        W32(teb + 0x04, c->esp ? (c->esp + 0xfff) & ~0xfffu : 0);
        W32(teb + 0x08, 0);
        W32(teb + 0x18, teb);
        W32(teb + 0x20, 0x1000);                       // identifiant de processus
        W32(teb + 0x24, c->tid == 1 ? 0x1000 : next_thread_id);
        if (c->tid != 1) next_thread_id += 4;
        W32(teb + 0x30, win_peb());
        e->tid = c->tid; e->teb = teb; e->next = tebs; tebs = e;
    }
    pthread_mutex_unlock(&teb_lock);
    cached_tid = c->tid; cached_teb = e->teb;
    return e->teb;
}

uint32_t win_thread_id(CPU *c) { return R32(rt_teb(c) + 0x24); }
void win_set_error(CPU *c, uint32_t code) { W32(rt_teb(c) + 0x34, code); }
uint32_t win_get_error(CPU *c) { return R32(rt_teb(c) + 0x34); }
void win_teb_set_stack(CPU *c, uint32_t base, uint32_t limit) {
    uint32_t teb = rt_teb(c);
    W32(teb + 0x04, base); W32(teb + 0x08, limit);
}

uint32_t win_error_from_errno(int error) {
    switch (error) {
    case 0: return WIN_ERROR_SUCCESS;
    case ENOENT: return WIN_ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return WIN_ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return WIN_ERROR_ACCESS_DENIED;
    case EEXIST: return WIN_ERROR_FILE_EXISTS;
    case EMFILE: case ENFILE: return WIN_ERROR_TOO_MANY_OPEN_FILES;
    case ENOMEM: return WIN_ERROR_NOT_ENOUGH_MEMORY;
    case EBADF: return WIN_ERROR_INVALID_HANDLE;
    case ENOTEMPTY: return WIN_ERROR_DIR_NOT_EMPTY;
    case EINVAL: return WIN_ERROR_INVALID_PARAMETER;
    default: return WIN_ERROR_INVALID_FUNCTION;
    }
}

// ---- TlsAlloc : emplacements dynamiques --------------------------------------
static uint8_t tls_used[TLS_SLOTS + TLS_EXPANSION];
static uint32_t tls_expansion(CPU *c, int create) {
    uint32_t teb = rt_teb(c), table = R32(teb + 0xf94);
    if (!table && create) {
        table = rt_alloc(TLS_EXPANSION * 4);
        if (!table) rt_trap(c, c->eip, "TlsExpansionSlots");
        memset(GPTR(table), 0, TLS_EXPANSION * 4);
        W32(teb + 0xf94, table);
    }
    return table;
}
static void k_TlsAlloc(CPU *c) {
    for (uint32_t i = 0; i < TLS_SLOTS + TLS_EXPANSION; ++i)
        if (!tls_used[i]) {
            tls_used[i] = 1;
            // Valeur nulle dans tous les threads (TEB déjà nuls, extensions remises à zéro).
            pthread_mutex_lock(&teb_lock);
            for (TebEntry *e = tebs; e; e = e->next) {
                if (i < TLS_SLOTS) W32(e->teb + 0xe10 + 4 * i, 0);
                else if (R32(e->teb + 0xf94)) W32(R32(e->teb + 0xf94) + 4 * (i - TLS_SLOTS), 0);
            }
            pthread_mutex_unlock(&teb_lock);
            RET(i);
        }
    win_set_error(c, WIN_ERROR_NO_MORE_ITEMS);
    RET(0xffffffffu);   // TLS_OUT_OF_INDEXES
}
static void k_TlsFree(CPU *c) {
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS + TLS_EXPANSION || !tls_used[i]) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    tls_used[i] = 0;
    RET(1);
}
static void k_TlsGetValue(CPU *c) {
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS + TLS_EXPANSION) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    win_set_error(c, WIN_ERROR_SUCCESS);   // comme Windows : l'appelant distingue 0 d'une erreur
    if (i < TLS_SLOTS) RET(R32(rt_teb(c) + 0xe10 + 4 * i));
    uint32_t table = tls_expansion(c, 0);
    RET(table ? R32(table + 4 * (i - TLS_SLOTS)) : 0);
}
static void k_TlsSetValue(CPU *c) {
    uint32_t i = ARG(0), value = ARG(1);
    if (i >= TLS_SLOTS + TLS_EXPANSION) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    if (i < TLS_SLOTS) W32(rt_teb(c) + 0xe10 + 4 * i, value);
    else W32(tls_expansion(c, 1) + 4 * (i - TLS_SLOTS), value);
    RET(1);
}
static void k_GetLastError(CPU *c) { RET(win_get_error(c)); }
static void k_SetLastError(CPU *c) { win_set_error(c, ARG(0)); RET(0); }

// ---- TLS statique (répertoire TLS d'un module PE : tier0) -------------------
// Indice de module : ordre d'enregistrement. Le tableau d'un thread a une entrée
// par module à TLS ; chaque bloc est une copie du modèle [start, end) + zero_fill.
typedef struct { uint32_t start, end, index_address, zero_fill; } StaticTls;
static StaticTls static_tls[8];
static unsigned static_tls_count;
static uint32_t allocate_block(const StaticTls *t) {
    uint32_t data = t->end - t->start, size = data + t->zero_fill;
    uint32_t block = rt_alloc(size ? (size + 15) & ~15u : 16);
    if (!block) return 0;
    memcpy(GPTR(block), GPTR(t->start), data);
    memset(GPTR(block + data), 0, size - data);
    return block;
}
void win_static_tls_register(CPU *c, uint32_t start, uint32_t end, uint32_t index_address, uint32_t zero_fill) {
    if (static_tls_count == 8) rt_trap(c, c->eip, "too many PE modules with static TLS");
    StaticTls *t = &static_tls[static_tls_count];
    *t = (StaticTls){start, end, index_address, zero_fill};
    W32(index_address, static_tls_count);
    ++static_tls_count;
    // Threads déjà créés : leur tableau reçoit le bloc du module (ici : le seul fil principal en pratique).
    pthread_mutex_lock(&teb_lock);
    for (TebEntry *e = tebs; e; e = e->next) {
        uint32_t array = R32(e->teb + 0x2c);
        if (!array) { array = rt_alloc(8 * 4); memset(GPTR(array), 0, 32); W32(e->teb + 0x2c, array); }
        W32(array + 4 * (static_tls_count - 1), allocate_block(t));
    }
    pthread_mutex_unlock(&teb_lock);
}
void win_thread_tls_setup(CPU *c) {
    uint32_t teb = rt_teb(c);
    if (R32(teb + 0x2c)) return;
    uint32_t array = rt_alloc(8 * 4);
    if (!array) rt_trap(c, c->eip, "static TLS array");
    memset(GPTR(array), 0, 32);
    for (unsigned i = 0; i < static_tls_count; ++i) W32(array + 4 * i, allocate_block(&static_tls[i]));
    W32(teb + 0x2c, array);
}
void win_thread_tls_release(CPU *c) {
    pthread_mutex_lock(&teb_lock);
    TebEntry **link = &tebs;
    while (*link && (*link)->tid != c->tid) link = &(*link)->next;
    TebEntry *e = *link;
    if (e) {
        uint32_t array = R32(e->teb + 0x2c);
        if (array) { for (unsigned i = 0; i < static_tls_count; ++i) if (R32(array + 4 * i)) rt_free(R32(array + 4 * i)); rt_free(array); }
        if (R32(e->teb + 0xf94)) rt_free(R32(e->teb + 0xf94));
        *link = e->next;
        // Le TEB lui-même reste : d'autres threads peuvent encore lire son identifiant.
        free(e);
    }
    pthread_mutex_unlock(&teb_lock);
}

// ---- Appel __stdcall --------------------------------------------------------
uint32_t rt_invoke_stdcall(CPU *c, uint32_t address, const uint32_t *args, size_t count) {
    CPU *outer = rt_fault_cpu;
    rt_fault_cpu = c;
    uint32_t original = c->esp;
    c->esp -= (c->esp - (uint32_t)count * 4) & 15;
    uint32_t expected = c->esp;
    for (size_t i = count; i; --i) { c->esp -= 4; W32(c->esp, args[i - 1]); }
    rt_call(c, address, RT_RETURN_SENTINEL);
    if (c->esp != expected) {
        char why[96];
        snprintf(why, sizeof(why), "stdcall stack imbalance (%d bytes)", (int)(c->esp - expected));
        rt_trap(c, address, why);
    }
    c->esp = original;
    rt_fault_cpu = outer;
    return c->eax;
}

// thiscall MSVC : this dans ECX, l'appelé dépile ses arguments.
uint32_t rt_invoke_thiscall(CPU *c, uint32_t address, uint32_t self, const uint32_t *args, size_t count) {
    c->ecx = self;
    return rt_invoke_stdcall(c, address, args, count);
}

// ---- Chaînes UTF-16 ---------------------------------------------------------
size_t win_wide_len(uint32_t address) {
    size_t n = 0;
    if (!address) return 0;
    while (R16(address + 2 * n)) ++n;
    return n;
}
static size_t put_utf8(uint32_t code, char *out, size_t at, size_t size) {
    char buffer[4]; size_t n;
    if (code < 0x80) { buffer[0] = (char)code; n = 1; }
    else if (code < 0x800) { buffer[0] = (char)(0xc0 | code >> 6); buffer[1] = (char)(0x80 | (code & 0x3f)); n = 2; }
    else if (code < 0x10000) { buffer[0] = (char)(0xe0 | code >> 12); buffer[1] = (char)(0x80 | ((code >> 6) & 0x3f));
                               buffer[2] = (char)(0x80 | (code & 0x3f)); n = 3; }
    else { buffer[0] = (char)(0xf0 | code >> 18); buffer[1] = (char)(0x80 | ((code >> 12) & 0x3f));
           buffer[2] = (char)(0x80 | ((code >> 6) & 0x3f)); buffer[3] = (char)(0x80 | (code & 0x3f)); n = 4; }
    if (at + n >= size) return 0;
    memcpy(out + at, buffer, n);
    return n;
}
size_t win_wide_n_to_utf8(uint32_t address, size_t count, char *out, size_t size) {
    size_t at = 0;
    if (!size) return 0;
    for (size_t i = 0; address && i < count; ++i) {
        uint32_t code = R16(address + 2 * i);
        if (code >= 0xd800 && code < 0xdc00 && i + 1 < count) {
            uint32_t low = R16(address + 2 * (i + 1));
            if (low >= 0xdc00 && low < 0xe000) { code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00); ++i; }
        }
        size_t n = put_utf8(code, out, at, size);
        if (!n) break;
        at += n;
    }
    out[at] = 0;
    return at;
}
size_t win_wide_to_utf8(uint32_t address, char *out, size_t size) {
    return win_wide_n_to_utf8(address, win_wide_len(address), out, size);
}
size_t win_utf8_to_wide(const char *text, uint32_t address, size_t capacity) {
    size_t n = 0;
    const unsigned char *s = (const unsigned char *)text;
    while (*s && n + 1 < capacity) {
        uint32_t code = *s++;
        if (code >= 0xf0 && s[0] && s[1] && s[2]) { code = ((code & 7) << 18) | ((s[0] & 0x3fu) << 12) | ((s[1] & 0x3fu) << 6) | (s[2] & 0x3fu); s += 3; }
        else if (code >= 0xe0 && s[0] && s[1]) { code = ((code & 15) << 12) | ((s[0] & 0x3fu) << 6) | (s[1] & 0x3fu); s += 2; }
        else if (code >= 0xc0 && s[0]) { code = ((code & 31) << 6) | (s[0] & 0x3fu); s += 1; }
        if (code >= 0x10000) {
            if (n + 2 >= capacity) break;
            code -= 0x10000;
            W16(address + 2 * n++, 0xd800 + (code >> 10)); W16(address + 2 * n++, 0xdc00 + (code & 0x3ff));
        } else W16(address + 2 * n++, code);
    }
    if (capacity) W16(address + 2 * n, 0);
    return n;
}
const char *win_guest_ansi(uint32_t address) {
    if (!address) return NULL;
    return (const char *)GPTR(address);
}

static const WinApi teb_apis[] = {
    {"kernel32!TlsAlloc", k_TlsAlloc, 0}, {"kernel32!TlsFree", k_TlsFree, 1},
    {"kernel32!TlsGetValue", k_TlsGetValue, 1}, {"kernel32!TlsSetValue", k_TlsSetValue, 2},
    {"kernel32!GetLastError", k_GetLastError, 0}, {"kernel32!SetLastError", k_SetLastError, 1},
};
WIN_TABLE(teb_apis)
