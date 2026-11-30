// kernel32 (suite) : mémoire virtuelle et tas, temps, informations système,
// environnement, version, pages de code et locale, divers du processus.
#include "win32.h"
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

uint32_t rt_heap_usable_size(uint32_t ptr);
uint32_t rt_realloc(uint32_t ptr, uint32_t size);

// ---- Mémoire virtuelle -------------------------------------------------------
// Réservations de 64 Kio alignées (granularité Windows) ; la validation n'est
// qu'un mprotect dans la réservation. Liste hôte pour VirtualQuery/VirtualFree.
typedef struct Region { uint32_t base, size; struct Region *next; } Region;
static Region *regions;
static pthread_mutex_t region_lock = PTHREAD_MUTEX_INITIALIZER;
#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_DECOMMIT 0x4000u
#define MEM_RELEASE 0x8000u
#define MEM_FREE 0x10000u
#define MEM_PRIVATE 0x20000u
#define MEM_IMAGE 0x1000000u
static int linux_protection(uint32_t protect) {
    switch (protect & 0xff) {
    case 0x01: return 0;           // PAGE_NOACCESS
    case 0x02: case 0x20: return 1;   // READONLY, EXECUTE_READ
    default: return 3;             // READWRITE, WRITECOPY, EXECUTE_READWRITE...
    }
}
static Region *region_of(uint32_t address) {
    for (Region *r = regions; r; r = r->next) if (address >= r->base && address - r->base < r->size) return r;
    return NULL;
}
static uint32_t reserve(CPU *c, uint32_t size, int protection) {
    uint32_t total = size + 0x10000;
    uint32_t raw = rt_mmap(c, 0, total, protection, 0x22, -1, 0);
    if (raw == UINT32_MAX) return 0;
    uint32_t base = (raw + 0xffff) & ~0xffffu;
    if (base > raw) rt_munmap(raw, base - raw);
    if (raw + total > base + size) rt_munmap(base + size, raw + total - (base + size));
    Region *r = malloc(sizeof(*r));
    r->base = base; r->size = size; r->next = regions; regions = r;
    return base;
}
static void k_VirtualAlloc(CPU *c) {
    uint32_t address = ARG(0), size = ARG(1), type = ARG(2), protect = ARG(3);
    if (!size) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    int prot = linux_protection(protect);
    pthread_mutex_lock(&region_lock);
    uint32_t result = 0;
    if (!address) {
        uint32_t rounded = (size + 0xfff) & ~0xfffu;
        result = reserve(c, rounded, type & MEM_COMMIT ? prot : 0);
    } else {
        Region *r = region_of(address);
        uint32_t start = address & ~0xfffu, end = (address + size + 0xfff) & ~0xfffu;
        if (r && end <= r->base + r->size) {
            if (type & MEM_COMMIT) rt_mprotect(start, end - start, prot);
            result = type & MEM_COMMIT ? start : (address & ~0xffffu);
        } else if (!r) {
            uint32_t base = address & ~0xffffu, length = ((address + size + 0xffff) & ~0xffffu) - base;
            uint32_t got = rt_mmap(c, base, length, type & MEM_COMMIT ? prot : 0, 0x22 | 0x100000, -1, 0);
            if (got != UINT32_MAX) {
                Region *n = malloc(sizeof(*n)); n->base = got; n->size = length; n->next = regions; regions = n;
                result = type & MEM_COMMIT ? start : got;
            }
        }
    }
    pthread_mutex_unlock(&region_lock);
    if (!result) win_set_error(c, address ? 487 : WIN_ERROR_NOT_ENOUGH_MEMORY);   // ERROR_INVALID_ADDRESS
    RET(result);
}
static void k_VirtualFree(CPU *c) {
    uint32_t address = ARG(0), size = ARG(1), type = ARG(2);
    pthread_mutex_lock(&region_lock);
    Region **link = &regions;
    while (*link && (*link)->base != address && !(type & MEM_DECOMMIT && address >= (*link)->base && address - (*link)->base < (*link)->size))
        link = &(*link)->next;
    Region *r = *link;
    int ok = r != NULL;
    if (r && (type & MEM_RELEASE)) { rt_munmap(r->base, r->size); *link = r->next; free(r); }
    else if (r && (type & MEM_DECOMMIT)) {
        uint32_t start = address & ~0xfffu, end = size ? (address + size + 0xfff) & ~0xfffu : r->base + r->size;
        rt_madvise(start, end - start, 4);   // MADV_DONTNEED : pages remises à zéro
        rt_mprotect(start, end - start, 0);
    }
    pthread_mutex_unlock(&region_lock);
    if (!ok) win_set_error(c, 487);
    RET(ok);
}
static void k_VirtualProtect(CPU *c) {
    uint32_t address = ARG(0), size = ARG(1), old = ARG(3);
    // Les modules préparés gardent leurs droits (leur code ne s'exécute pas depuis la mémoire invitée).
    if (!win_module_by_address(address)) rt_mprotect(address & ~0xfffu, ((address + size + 0xfff) & ~0xfffu) - (address & ~0xfffu), linux_protection(ARG(2)));
    if (old) W32(old, 0x04);
    RET(1);
}
static void k_VirtualQuery(CPU *c) {
    uint32_t address = ARG(0), out = ARG(1), length = ARG(2);
    if (length < 28) { win_set_error(c, 24); RET(0); }   // ERROR_BAD_LENGTH
    uint32_t page = address & ~0xfffu, base = page, region_size = 0x1000, state = MEM_FREE, protect = 0x01, type = 0, allocation = 0;
    const GuestModule *m = win_module_by_address(address);
    pthread_mutex_lock(&region_lock);
    Region *r = region_of(address);
    if (m) { allocation = m->base; state = MEM_COMMIT; protect = 0x04; type = MEM_IMAGE; region_size = 0x1000; }
    else if (r) { allocation = r->base; state = MEM_COMMIT; protect = 0x04; type = MEM_PRIVATE; region_size = r->base + r->size - page; }
    else if (address >= 0x70000000u && address < 0x70800000u) { allocation = 0x70000000u; state = MEM_COMMIT; protect = 0x04; type = MEM_PRIVATE; region_size = 0x70800000u - page; }
    else if (address >= 0x80000000u && address < 0xdf000000u) { allocation = page; state = MEM_COMMIT; protect = 0x04; type = MEM_PRIVATE; }
    pthread_mutex_unlock(&region_lock);
    W32(out, base); W32(out + 4, allocation); W32(out + 8, protect); W32(out + 12, region_size);
    W32(out + 16, state); W32(out + 20, state == MEM_FREE ? 0x01 : protect); W32(out + 24, type);
    RET(28);
}

// ---- Tas ------------------------------------------------------------------------
#define PROCESS_HEAP 0x00ff0000u
static void k_GetProcessHeap(CPU *c) { RET(PROCESS_HEAP); }
static void k_HeapCreate(CPU *c) { static uint32_t next = 0x00f00000u; next -= 0x10000; RET(next); }
static void k_HeapDestroy(CPU *c) { RET(1); }
static uint32_t heap_alloc(uint32_t flags, uint32_t size) {
    uint32_t p = rt_alloc(size ? size : 1);
    if (p && (flags & 8)) memset(GPTR(p), 0, size ? size : 1);   // HEAP_ZERO_MEMORY
    return p;
}
static void k_HeapAlloc(CPU *c) {
    uint32_t p = heap_alloc(ARG(1), ARG(2));
    if (!p) win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY);
    RET(p);
}
static void k_HeapFree(CPU *c) { if (ARG(2)) rt_free(ARG(2)); RET(1); }
static void k_HeapReAlloc(CPU *c) {
    uint32_t flags = ARG(1), p = ARG(2), size = ARG(3);
    uint32_t old = p ? rt_heap_usable_size(p) : 0;
    if ((flags & 0x10) && size > old) { win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }   // IN_PLACE_ONLY
    uint32_t q = rt_realloc(p, size ? size : 1);
    if (q && (flags & 8) && size > old) memset(GPTR(q + old), 0, size - old);
    if (!q) win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY);
    RET(q);
}
static void k_HeapSize(CPU *c) { RET(ARG(2) ? rt_heap_usable_size(ARG(2)) : 0xffffffffu); }
static void k_HeapValidate(CPU *c) { RET(1); }
static void k_HeapWalk(CPU *c) { win_set_error(c, WIN_ERROR_NO_MORE_ITEMS); RET(0); }
static void k_HeapSetInformation(CPU *c) { RET(1); }
static void k_GlobalAlloc(CPU *c) { RET(heap_alloc(ARG(0) & 0x40 ? 8 : 0, ARG(1))); }   // GMEM_ZEROINIT
static void k_GlobalFree(CPU *c) { if (ARG(0)) rt_free(ARG(0)); RET(0); }
static void k_GlobalLock(CPU *c) { RET(ARG(0)); }
static void k_GlobalUnlock(CPU *c) { RET(1); }
static void k_GlobalSize(CPU *c) { RET(ARG(0) ? rt_heap_usable_size(ARG(0)) : 0); }
static void k_LocalFree(CPU *c) { if (ARG(0)) rt_free(ARG(0)); RET(0); }
static uint64_t physical_memory(void) {
    long pages = sysconf(_SC_PHYS_PAGES);
    uint64_t total = pages > 0 ? (uint64_t)pages * 4096u : 2ull << 30;
    return total > (2ull << 30) ? (2ull << 30) : total;   // espace 32 bits : 2 Gio annoncés au plus
}
static void k_GlobalMemoryStatus(CPU *c) {
    uint32_t out = ARG(0), total = (uint32_t)physical_memory();
    W32(out, 32); W32(out + 4, 30); W32(out + 8, total); W32(out + 12, total / 4 * 3);
    W32(out + 16, total); W32(out + 20, total / 4 * 3); W32(out + 24, 0x7ffe0000u); W32(out + 28, 0x60000000u);
    RET(0);
}
static void k_GlobalMemoryStatusEx(CPU *c) {
    uint32_t out = ARG(0);
    uint64_t total = physical_memory(), values[] = {total, total / 4 * 3, total, total / 4 * 3, 0x7ffe0000u, 0x60000000u, 0};
    W32(out + 4, 30);
    for (int i = 0; i < 7; ++i) { W32(out + 8 + 8 * i, (uint32_t)values[i]); W32(out + 12 + 8 * i, (uint32_t)(values[i] >> 32)); }
    RET(1);
}

// ---- Temps ----------------------------------------------------------------------
static uint64_t monotonic_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void k_GetTickCount(CPU *c) { RET((uint32_t)(monotonic_ns() / 1000000ull)); }
static void k_QueryPerformanceCounter(CPU *c) {
    uint64_t ticks = monotonic_ns() / 100u;   // 10 MHz
    W32(ARG(0), (uint32_t)ticks); W32(ARG(0) + 4, (uint32_t)(ticks >> 32));
    RET(1);
}
static void k_QueryPerformanceFrequency(CPU *c) { W32(ARG(0), 10000000u); W32(ARG(0) + 4, 0); RET(1); }
static void put_filetime(uint32_t address, uint64_t value) { W32(address, (uint32_t)value); W32(address + 4, (uint32_t)(value >> 32)); }
static uint64_t get_filetime(uint32_t address) { return R32(address) | ((uint64_t)R32(address + 4) << 32); }
static void k_GetSystemTimeAsFileTime(CPU *c) { put_filetime(ARG(0), win_filetime_now()); RET(0); }
static void write_systemtime(uint32_t out, const struct tm *t, unsigned milliseconds) {
    W16(out, (uint32_t)t->tm_year + 1900); W16(out + 2, (uint32_t)t->tm_mon + 1); W16(out + 4, (uint32_t)t->tm_wday);
    W16(out + 6, (uint32_t)t->tm_mday); W16(out + 8, (uint32_t)t->tm_hour); W16(out + 10, (uint32_t)t->tm_min);
    W16(out + 12, (uint32_t)t->tm_sec); W16(out + 14, milliseconds);
}
static void systemtime_from_filetime(uint64_t value, uint32_t out) {
    int64_t unix_100ns = (int64_t)value - 116444736000000000ll;
    time_t seconds = (time_t)(unix_100ns / 10000000); struct tm t;
    gmtime_r(&seconds, &t);
    write_systemtime(out, &t, (unsigned)((unix_100ns % 10000000) / 10000));
}
static uint64_t filetime_from_systemtime(uint32_t in) {
    struct tm t = {0};
    t.tm_year = (int)R16(in) - 1900; t.tm_mon = (int)R16(in + 2) - 1; t.tm_mday = R16(in + 6);
    t.tm_hour = R16(in + 8); t.tm_min = R16(in + 10); t.tm_sec = R16(in + 12);
    return win_filetime_from_unix(timegm(&t), (int64_t)R16(in + 14) * 1000000);
}
static void k_GetSystemTime(CPU *c) { systemtime_from_filetime(win_filetime_now(), ARG(0)); RET(0); }
static void k_GetLocalTime(CPU *c) {
    struct timespec now; clock_gettime(CLOCK_REALTIME, &now);
    struct tm t; localtime_r(&now.tv_sec, &t);
    write_systemtime(ARG(0), &t, (unsigned)(now.tv_nsec / 1000000));
    RET(0);
}
static void k_FileTimeToSystemTime(CPU *c) { systemtime_from_filetime(get_filetime(ARG(0)), ARG(1)); RET(1); }
static void k_SystemTimeToFileTime(CPU *c) { put_filetime(ARG(1), filetime_from_systemtime(ARG(0))); RET(1); }
static int64_t local_offset_100ns(void) { time_t now = time(NULL); struct tm t; localtime_r(&now, &t); return (int64_t)t.tm_gmtoff * 10000000; }
static void k_FileTimeToLocalFileTime(CPU *c) { put_filetime(ARG(1), get_filetime(ARG(0)) + (uint64_t)local_offset_100ns()); RET(1); }
static void k_SystemTimeToTzSpecificLocalTime(CPU *c) {
    systemtime_from_filetime(filetime_from_systemtime(ARG(1)) + (uint64_t)local_offset_100ns(), ARG(2));
    RET(1);
}
static void k_GetTimeZoneInformation(CPU *c) {
    memset(GPTR(ARG(0)), 0, 172);
    W32(ARG(0), (uint32_t)(int32_t)(-local_offset_100ns() / 600000000));
    RET(0);   // TIME_ZONE_ID_UNKNOWN
}
static void k_FileTimeToDosDateTime(CPU *c) {
    uint64_t value = get_filetime(ARG(0));
    time_t seconds = (time_t)(((int64_t)value - 116444736000000000ll) / 10000000); struct tm t; gmtime_r(&seconds, &t);
    W16(ARG(1), (uint32_t)(((t.tm_year - 80) << 9) | ((t.tm_mon + 1) << 5) | t.tm_mday));
    W16(ARG(2), (uint32_t)((t.tm_hour << 11) | (t.tm_min << 5) | (t.tm_sec / 2)));
    RET(1);
}
static void k_DosDateTimeToFileTime(CPU *c) {
    uint32_t date = ARG(0) & 0xffff, clock = ARG(1) & 0xffff;
    struct tm t = {0};
    t.tm_year = (int)(date >> 9) + 80; t.tm_mon = (int)((date >> 5) & 15) - 1; t.tm_mday = (int)(date & 31);
    t.tm_hour = (int)(clock >> 11); t.tm_min = (int)((clock >> 5) & 63); t.tm_sec = (int)((clock & 31) * 2);
    put_filetime(ARG(2), win_filetime_from_unix(timegm(&t), 0));
    RET(1);
}
static void k_GetProcessTimes(CPU *c) {
    for (int i = 1; i <= 4; ++i) if (ARG(i)) put_filetime(ARG(i), i == 1 ? win_filetime_now() : 0);
    RET(1);
}

// ---- Système ----------------------------------------------------------------------
static uint32_t processors(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n < 1 ? 1 : n > 32 ? 32 : (uint32_t)n; }
static void k_GetSystemInfo(CPU *c) {
    uint32_t out = ARG(0), n = processors();
    memset(GPTR(out), 0, 36);
    W16(out, 0); W32(out + 4, 4096); W32(out + 8, 0x10000); W32(out + 12, 0x7ffeffff);
    W32(out + 16, n >= 32 ? 0xffffffffu : (1u << n) - 1); W32(out + 20, n); W32(out + 24, 586); W32(out + 28, 0x10000);
    W16(out + 32, 6); W16(out + 34, 0x3a09);
    RET(0);
}
static void k_GetLogicalProcessorInformation(CPU *c) {
    uint32_t buffer = ARG(0), length_address = ARG(1), n = processors(), needed = (n + 1) * 24;
    if (!length_address || R32(length_address) < needed) {
        if (length_address) W32(length_address, needed);
        win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0);
    }
    memset(GPTR(buffer), 0, needed);
    for (uint32_t i = 0; i < n; ++i) { W32(buffer + 24 * i, 1u << i); W32(buffer + 24 * i + 4, 0); }   // RelationProcessorCore
    W32(buffer + 24 * n, n >= 32 ? 0xffffffffu : (1u << n) - 1); W32(buffer + 24 * n + 4, 3);       // RelationProcessorPackage
    W32(length_address, needed);
    RET(1);
}
static void k_GetNumaHighestNodeNumber(CPU *c) { W32(ARG(0), 0); RET(1); }
static void k_IsProcessorFeaturePresent(CPU *c) {
    switch (ARG(0)) {
    case 2: case 3: case 6: case 8: case 9: case 10: case 13: case 17: case 23: RET(1);
    default: RET(0);
    }
}
static void version_info(CPU *c, int wide) {
    uint32_t out = ARG(0), size = R32(out);
    uint32_t csd = 20, extra = wide ? 20 + 256 : 20 + 128;
    memset(GPTR(out + 4), 0, (size > 4 ? size : 4) - 4);
    W32(out + 4, 6); W32(out + 8, 2); W32(out + 12, 9200); W32(out + 16, 2);   // 6.2.9200 : sans manifeste, comme Windows 8+
    (void)csd;
    if (size >= extra + 8) { W8(out + extra + 6, 1); }   // wProductType VER_NT_WORKSTATION
    RET(1);
}
static void k_GetVersionExA(CPU *c) { version_info(c, 0); }
static void k_GetVersionExW(CPU *c) { version_info(c, 1); }
static void k_VerSetConditionMask(CPU *c) { c->edx = ARG(1); RET(ARG(0)); }
static void k_VerifyVersionInfoW(CPU *c) { RET(1); }
static void k_GetComputerNameA(CPU *c) {
    const char *name = "IPHONE";
    uint32_t size = R32(ARG(1));
    if (size < strlen(name) + 1) { W32(ARG(1), (uint32_t)strlen(name) + 1); win_set_error(c, 111); RET(0); }   // ERROR_BUFFER_OVERFLOW
    strcpy((char *)GPTR(ARG(0)), name); W32(ARG(1), (uint32_t)strlen(name));
    RET(1);
}

// ---- Environnement ------------------------------------------------------------------
static uint32_t environment_a, environment_w;
static const char environment_block[] = "SystemRoot=C:\\Windows\0windir=C:\\Windows\0PATH=C:\\Windows\\System32\0\0";
static void k_GetEnvironmentStrings(CPU *c) {
    if (!environment_a) { environment_a = rt_alloc(sizeof(environment_block)); memcpy(GPTR(environment_a), environment_block, sizeof(environment_block)); }
    RET(environment_a);
}
static void k_GetEnvironmentStringsW(CPU *c) {
    if (!environment_w) {
        environment_w = rt_alloc(sizeof(environment_block) * 2);
        for (size_t i = 0; i < sizeof(environment_block); ++i) W16(environment_w + 2 * (uint32_t)i, (uint8_t)environment_block[i]);
    }
    RET(environment_w);
}
static void k_FreeEnvironmentStrings(CPU *c) { RET(1); }
static void k_GetEnvironmentVariableA(CPU *c) {
    const char *name = (const char *)GPTR(ARG(0)), *value = getenv(name);
    uint32_t out = ARG(1), size = ARG(2);
    if (!value) { win_set_error(c, WIN_ERROR_ENVVAR_NOT_FOUND); RET(0); }
    size_t n = strlen(value);
    if (n + 1 > size) RET(n + 1);
    memcpy(GPTR(out), value, n + 1);
    RET(n);
}
static void k_SetEnvironmentVariableA(CPU *c) {
    const char *name = (const char *)GPTR(ARG(0));
    if (ARG(1)) setenv(name, (const char *)GPTR(ARG(1)), 1); else unsetenv(name);
    RET(1);
}
static void k_SetEnvironmentVariableW(CPU *c) {
    char name[256], value[4096];
    win_wide_to_utf8(ARG(0), name, sizeof(name));
    if (ARG(1)) { win_wide_to_utf8(ARG(1), value, sizeof(value)); setenv(name, value, 1); } else unsetenv(name);
    RET(1);
}
static void k_GetStartupInfoA(CPU *c) { memset(GPTR(ARG(0)), 0, 68); W32(ARG(0), 68); RET(0); }
static void k_SetHandleCount(CPU *c) { RET(ARG(0)); }

// ---- Débogage, exceptions, divers --------------------------------------------------
static void k_IsDebuggerPresent(CPU *c) { RET(0); }
static void k_OutputDebugStringA(CPU *c) { if (ARG(0)) fprintf(stderr, "[debug] %s", (const char *)GPTR(ARG(0))); RET(0); }
static void k_OutputDebugStringW(CPU *c) { char text[2048]; win_wide_to_utf8(ARG(0), text, sizeof(text)); fprintf(stderr, "[debug] %s", text); RET(0); }
static void k_SetUnhandledExceptionFilter(CPU *c) { RET(0); }
static void k_UnhandledExceptionFilter(CPU *c) { RET(1); }
static void k_SetErrorMode(CPU *c) { RET(0); }
static void k_RaiseException(CPU *c) {
    uint32_t code = ARG(0), count = ARG(2), args = ARG(3);
    if (code == 0x406d1388u && count >= 2 && args && R32(args) == 0x1000) {   // MS_VC_EXCEPTION : nom de thread
        uint32_t name = R32(args + 4);
        fprintf(stderr, "[win] thread name: %s\n", name ? (const char *)GPTR(name) : "?");
        RET(0);
    }
    char why[128];
    snprintf(why, sizeof(why), code == 0xe06d7363u ? "C++ exception thrown (code %#x): SEH not implemented"
                                                   : "RaiseException(%#x): SEH not implemented", code);
    rt_trap(c, R32(c->esp), why);
}
static void k_RtlUnwind(CPU *c) { rt_trap(c, R32(c->esp), "RtlUnwind: SEH not implemented"); }
static void k_FormatMessageA(CPU *c) {
    uint32_t flags = ARG(0), id = ARG(2), buffer = ARG(4), size = ARG(5);
    char text[128];
    int n = snprintf(text, sizeof(text), "Windows error %u.\r\n", id);
    if (flags & 0x100) {   // FORMAT_MESSAGE_ALLOCATE_BUFFER
        uint32_t p = rt_alloc((uint32_t)n + 1);
        memcpy(GPTR(p), text, (size_t)n + 1); W32(buffer, p);
    } else {
        if ((uint32_t)n + 1 > size) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
        memcpy(GPTR(buffer), text, (size_t)n + 1);
    }
    RET((uint32_t)n);
}
static void k_CreateToolhelp32Snapshot(CPU *c) { win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(WIN_INVALID_HANDLE); }
static void k_ToolhelpNone(CPU *c) { win_set_error(c, WIN_ERROR_NO_MORE_FILES); RET(0); }
static void k_CreateProcessA(CPU *c) {
    fprintf(stderr, "[win] CreateProcessA(%s, %s): not supported\n", ARG(0) ? (const char *)GPTR(ARG(0)) : "-", ARG(1) ? (const char *)GPTR(ARG(1)) : "-");
    win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(0);
}
static void k_OpenProcess(CPU *c) { win_set_error(c, WIN_ERROR_ACCESS_DENIED); RET(0); }
static void k_TerminateProcess(CPU *c) {
    if (ARG(0) == WIN_CURRENT_PROCESS) win_exit_process(c, ARG(1));
    RET(0);
}
static void k_GetExitCodeProcess(CPU *c) { if (ARG(1)) W32(ARG(1), 259); RET(1); }
static void k_CreateActCtxA(CPU *c) { win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(WIN_INVALID_HANDLE); }
static void k_ActivateActCtx(CPU *c) { if (ARG(1)) W32(ARG(1), 1); RET(1); }
static void k_DeactivateActCtx(CPU *c) { RET(1); }
static void k_GetProfileStringA(CPU *c) {
    const char *fallback = ARG(2) ? (const char *)GPTR(ARG(2)) : "";
    uint32_t size = ARG(4);
    if (!size) RET(0);
    snprintf((char *)GPTR(ARG(3)), size, "%s", fallback);
    RET(strlen((const char *)GPTR(ARG(3))));
}

// ---- Pages de code (ANSI = 1252 traité en Latin-1 ; UTF-8 sur demande) ---------------
static const uint16_t cp1252_high[32] = {
    0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f,
    0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178};
static int utf8_page(uint32_t page) { return page == 65001; }
static void k_GetACP(CPU *c) { RET(1252); }
static void k_GetOEMCP(CPU *c) { RET(437); }
static void k_IsValidCodePage(CPU *c) { uint32_t p = ARG(0); RET(p == 1252 || p == 437 || p == 65001 || p == 20127 || p == 28591); }
static void k_GetCPInfo(CPU *c) {
    uint32_t out = ARG(1);
    memset(GPTR(out), 0, 20);
    W32(out, utf8_page(ARG(0)) ? 4 : 1); W8(out + 4, '?');
    RET(1);
}
static void k_MultiByteToWideChar(CPU *c) {
    uint32_t page = ARG(0), source = ARG(2), out = ARG(4), capacity = ARG(5);
    int32_t length = (int32_t)ARG(3);
    if (!source) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    size_t n = length < 0 ? strlen((const char *)GPTR(source)) + 1 : (size_t)length;
    const uint8_t *s = GPTR(source);
    uint32_t written = 0;
    for (size_t i = 0; i < n;) {
        uint32_t code = s[i++];
        if (utf8_page(page) && code >= 0x80) {
            int extra = code >= 0xf0 ? 3 : code >= 0xe0 ? 2 : code >= 0xc0 ? 1 : 0;
            code &= extra == 3 ? 7 : extra == 2 ? 15 : 31;
            for (int k = 0; k < extra && i < n; ++k) code = (code << 6) | (s[i++] & 0x3fu);
        } else if (!utf8_page(page) && page != 28591 && code >= 0x80 && code < 0xa0) code = cp1252_high[code - 0x80];
        uint32_t units = code >= 0x10000 ? 2 : 1;
        if (capacity) {
            if (written + units > capacity) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
            if (units == 2) { code -= 0x10000; W16(out + 2 * written, 0xd800 + (code >> 10)); W16(out + 2 * written + 2, 0xdc00 + (code & 0x3ff)); }
            else W16(out + 2 * written, code);
        }
        written += units;
    }
    RET(written);
}
static void k_WideCharToMultiByte(CPU *c) {
    uint32_t page = ARG(0), source = ARG(2), out = ARG(4), capacity = ARG(5), used_default = ARG(7);
    int32_t length = (int32_t)ARG(3);
    if (!source) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    size_t n = length < 0 ? win_wide_len(source) + 1 : (size_t)length;
    uint8_t fallback = ARG(6) ? R8(ARG(6)) : '?';
    uint32_t written = 0; int defaulted = 0;
    for (size_t i = 0; i < n; ++i) {
        uint32_t code = R16(source + 2 * (uint32_t)i);
        if (code >= 0xd800 && code < 0xdc00 && i + 1 < n) { uint32_t low = R16(source + 2 * (uint32_t)(i + 1)); code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00); ++i; }
        uint8_t bytes[4]; uint32_t count = 1;
        if (utf8_page(page)) {
            if (code < 0x80) bytes[0] = (uint8_t)code;
            else if (code < 0x800) { bytes[0] = (uint8_t)(0xc0 | code >> 6); bytes[1] = (uint8_t)(0x80 | (code & 0x3f)); count = 2; }
            else if (code < 0x10000) { bytes[0] = (uint8_t)(0xe0 | code >> 12); bytes[1] = (uint8_t)(0x80 | ((code >> 6) & 0x3f)); bytes[2] = (uint8_t)(0x80 | (code & 0x3f)); count = 3; }
            else { bytes[0] = (uint8_t)(0xf0 | code >> 18); bytes[1] = (uint8_t)(0x80 | ((code >> 12) & 0x3f)); bytes[2] = (uint8_t)(0x80 | ((code >> 6) & 0x3f)); bytes[3] = (uint8_t)(0x80 | (code & 0x3f)); count = 4; }
        } else if (code < 0x100 && !(code >= 0x80 && code < 0xa0 && page != 28591)) bytes[0] = (uint8_t)code;
        else {
            int found = -1;
            for (int k = 0; k < 32 && page != 28591; ++k) if (cp1252_high[k] == code) found = k;
            if (found >= 0) bytes[0] = (uint8_t)(0x80 + found); else { bytes[0] = fallback; defaulted = 1; }
        }
        if (capacity) {
            if (written + count > capacity) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
            memcpy(GPTR(out + written), bytes, count);
        }
        written += count;
    }
    if (used_default) W32(used_default, (uint32_t)defaulted);
    RET(written);
}
// Classes de caractères CT_CTYPE1 pour un point de code (Latin-1 suffisant ici).
static uint16_t ctype1(uint32_t ch) {
    uint16_t t = 0x200;   // C1_DEFINED
    if (ch < 0x100) {
        if (isupper((int)ch) || (ch >= 0xc0 && ch <= 0xde && ch != 0xd7)) t |= 0x1 | 0x100;
        if (islower((int)ch) || (ch >= 0xdf && ch != 0xf7)) t |= 0x2 | 0x100;
        if (isdigit((int)ch)) t |= 0x4;
        if (isspace((int)ch)) t |= 0x8;
        if (ispunct((int)ch)) t |= 0x10;
        if (iscntrl((int)ch)) t |= 0x20;
        if (ch == ' ' || ch == '\t') t |= 0x40;
        if (isxdigit((int)ch)) t |= 0x80;
    } else t |= 0x100;
    return t;
}
static void k_GetStringTypeW(CPU *c) {
    uint32_t type = ARG(0), source = ARG(1), out = ARG(3);
    int32_t length = (int32_t)ARG(2);
    size_t n = length < 0 ? win_wide_len(source) + 1 : (size_t)length;
    for (size_t i = 0; i < n; ++i) W16(out + 2 * (uint32_t)i, type == 1 ? ctype1(R16(source + 2 * (uint32_t)i)) : 0);
    RET(1);
}
static void k_GetStringTypeA(CPU *c) {
    uint32_t type = ARG(1), source = ARG(2), out = ARG(4);
    int32_t length = (int32_t)ARG(3);
    size_t n = length < 0 ? strlen((const char *)GPTR(source)) + 1 : (size_t)length;
    for (size_t i = 0; i < n; ++i) W16(out + 2 * (uint32_t)i, type == 1 ? ctype1(R8(source + (uint32_t)i)) : 0);
    RET(1);
}
static uint32_t map_case(uint32_t ch, uint32_t flags) {
    if (flags & 0x100) return ch < 0x80 ? (uint32_t)tolower((int)ch) : (ch >= 0xc0 && ch <= 0xde && ch != 0xd7) ? ch + 32 : ch;
    if (flags & 0x200) return ch < 0x80 ? (uint32_t)toupper((int)ch) : (ch >= 0xe0 && ch <= 0xfe && ch != 0xf7) ? ch - 32 : ch;
    return ch;
}
static void k_LCMapStringW(CPU *c) {
    uint32_t flags = ARG(1), source = ARG(2), out = ARG(4), capacity = ARG(5);
    int32_t length = (int32_t)ARG(3);
    size_t n = length < 0 ? win_wide_len(source) + 1 : (size_t)length;
    if (flags & 0x400) {   // LCMAP_SORTKEY : octets, majuscules
        if (capacity && capacity < n + 1) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
        for (size_t i = 0; capacity && i < n; ++i) W8(out + (uint32_t)i, map_case(R16(source + 2 * (uint32_t)i), 0x200) & 0xff);
        if (capacity) W8(out + (uint32_t)n, 0);
        RET(n + 1);
    }
    if (capacity && capacity < n) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
    for (size_t i = 0; capacity && i < n; ++i) W16(out + 2 * (uint32_t)i, map_case(R16(source + 2 * (uint32_t)i), flags));
    RET(n);
}
static void k_LCMapStringA(CPU *c) {
    uint32_t flags = ARG(1), source = ARG(2), out = ARG(4), capacity = ARG(5);
    int32_t length = (int32_t)ARG(3);
    size_t n = length < 0 ? strlen((const char *)GPTR(source)) + 1 : (size_t)length;
    size_t total = flags & 0x400 ? n + 1 : n;
    if (capacity && capacity < total) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
    for (size_t i = 0; capacity && i < n; ++i) W8(out + (uint32_t)i, map_case(R8(source + (uint32_t)i), flags & 0x400 ? 0x200 : flags));
    if (capacity && (flags & 0x400)) W8(out + (uint32_t)n, 0);
    RET(total);
}
static int compare(uint32_t a, int32_t na, uint32_t b, int32_t nb, int wide, uint32_t flags) {
    size_t la = na < 0 ? (wide ? win_wide_len(a) : strlen((const char *)GPTR(a))) : (size_t)na;
    size_t lb = nb < 0 ? (wide ? win_wide_len(b) : strlen((const char *)GPTR(b))) : (size_t)nb;
    for (size_t i = 0; i < la && i < lb; ++i) {
        uint32_t x = wide ? R16(a + 2 * (uint32_t)i) : R8(a + (uint32_t)i), y = wide ? R16(b + 2 * (uint32_t)i) : R8(b + (uint32_t)i);
        if (flags & 1) { x = map_case(x, 0x100); y = map_case(y, 0x100); }   // NORM_IGNORECASE
        if (x != y) return x < y ? 1 : 3;
    }
    return la == lb ? 2 : la < lb ? 1 : 3;
}
static void k_CompareStringA(CPU *c) { RET(compare(ARG(2), (int32_t)ARG(3), ARG(4), (int32_t)ARG(5), 0, ARG(1))); }
static void k_CompareStringW(CPU *c) { RET(compare(ARG(2), (int32_t)ARG(3), ARG(4), (int32_t)ARG(5), 1, ARG(1))); }
static const char *locale_value(uint32_t type) {
    static const char *const days[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
    static const char *const short_days[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                         "September", "October", "November", "December", ""};
    static const char *const short_months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec", ""};
    type &= ~0x80000000u;   // LOCALE_NOUSEROVERRIDE
    if (type >= 0x2a && type <= 0x30) return days[type - 0x2a];
    if (type >= 0x31 && type <= 0x37) return short_days[type - 0x31];
    if (type >= 0x38 && type <= 0x43) return months[type - 0x38];
    if (type >= 0x44 && type <= 0x4f) return short_months[type - 0x44];
    if (type == 0x100e || type == 0x100f) return "";   // SMONTHNAME13, SABBREVMONTHNAME13
    switch (type) {
    case 0x1: return "0409"; case 0x2: return "English (United States)"; case 0x3: return "ENU";
    case 0x5: return "1"; case 0x7: return "USA"; case 0xb: return "437"; case 0xc: return ",";
    case 0xd: return "1"; case 0xe: return "."; case 0xf: return ","; case 0x10: return "3;0"; case 0x11: return "2";
    case 0x14: return "$"; case 0x15: return "USD"; case 0x16: return "."; case 0x17: return ",";
    case 0x1d: return "/"; case 0x1e: return ":"; case 0x1f: return "M/d/yyyy"; case 0x20: return "dddd, MMMM d, yyyy";
    case 0x21: return "0"; case 0x22: return "0"; case 0x23: return "0"; case 0x24: return "0"; case 0x25: return "0";
    case 0x28: return "AM"; case 0x29: return "PM"; case 0x1001: return "English"; case 0x1002: return "United States";
    case 0x1003: return "h:mm:ss tt"; case 0x1004: return "1252"; case 0x100c: return "6"; case 0x1009: return "1";
    case 0x59: return "en"; case 0x5a: return "US"; case 0x5c: return "en-US"; case 0x1014: return "0";
    default: return NULL;
    }
}
static void get_locale_info(CPU *c, int wide) {
    uint32_t type = ARG(1), out = ARG(2), size = ARG(3);
    if (type & 0x20000000u) {   // LOCALE_RETURN_NUMBER
        const char *v = locale_value(type & ~0x20000000u);
        if (!v) { win_set_error(c, 1004); RET(0); }
        if (size >= (wide ? 2u : 4u)) { if (wide) { W16(out, (uint32_t)atoi(v)); W16(out + 2, 0); } else W32(out, (uint32_t)atoi(v)); }
        RET(wide ? 2 : 4);
    }
    const char *value = locale_value(type);
    if (!value) { win_set_error(c, 1004); RET(0); }   // ERROR_INVALID_FLAGS
    size_t n = strlen(value) + 1;
    if (!size) RET(n);
    if (size < n) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
    if (wide) win_utf8_to_wide(value, out, size); else memcpy(GPTR(out), value, n);
    RET(n);
}
static void k_GetLocaleInfoA(CPU *c) { get_locale_info(c, 0); }
static void k_GetLocaleInfoW(CPU *c) { get_locale_info(c, 1); }
static void k_GetUserDefaultLCID(CPU *c) { RET(0x409); }
static void k_IsValidLocale(CPU *c) { RET(1); }
static void k_EnumSystemLocalesW(CPU *c) { RET(1); }
static void format_date(CPU *c, int time_only) {
    uint32_t st = ARG(2), out = ARG(4), size = ARG(5);
    struct tm t = {0};
    if (st) { t.tm_year = (int)R16(st) - 1900; t.tm_mon = (int)R16(st + 2) - 1; t.tm_mday = R16(st + 6); t.tm_hour = R16(st + 8); t.tm_min = R16(st + 10); t.tm_sec = R16(st + 12); }
    else { time_t now = time(NULL); localtime_r(&now, &t); }
    char text[64];
    if (time_only) strftime(text, sizeof(text), "%H:%M:%S", &t); else strftime(text, sizeof(text), "%m/%d/%Y", &t);
    size_t n = strlen(text) + 1;
    if (!size) RET(n);
    if (size < n) { win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
    win_utf8_to_wide(text, out, size);
    RET(n);
}
static void k_GetDateFormatW(CPU *c) { format_date(c, 0); }
static void k_GetTimeFormatW(CPU *c) { format_date(c, 1); }
static void k_AreFileApisANSI(CPU *c) { RET(1); }
static void k_lstrlenA(CPU *c) { RET(ARG(0) ? strlen((const char *)GPTR(ARG(0))) : 0); }
static void k_lstrcpyA(CPU *c) { strcpy((char *)GPTR(ARG(0)), (const char *)GPTR(ARG(1))); RET(ARG(0)); }
static void k_lstrcatA(CPU *c) { strcat((char *)GPTR(ARG(0)), (const char *)GPTR(ARG(1))); RET(ARG(0)); }

static const WinApi kernel_apis[] = {
    {"kernel32!VirtualAlloc", k_VirtualAlloc, 4}, {"kernel32!VirtualFree", k_VirtualFree, 3},
    {"kernel32!VirtualProtect", k_VirtualProtect, 4}, {"kernel32!VirtualQuery", k_VirtualQuery, 3},
    {"kernel32!GetProcessHeap", k_GetProcessHeap, 0}, {"kernel32!HeapCreate", k_HeapCreate, 3},
    {"kernel32!HeapDestroy", k_HeapDestroy, 1}, {"kernel32!HeapAlloc", k_HeapAlloc, 3}, {"kernel32!HeapFree", k_HeapFree, 3},
    {"kernel32!HeapReAlloc", k_HeapReAlloc, 4}, {"kernel32!HeapSize", k_HeapSize, 3}, {"kernel32!HeapValidate", k_HeapValidate, 3},
    {"kernel32!HeapWalk", k_HeapWalk, 2}, {"kernel32!HeapSetInformation", k_HeapSetInformation, 4},
    {"kernel32!GlobalAlloc", k_GlobalAlloc, 2}, {"kernel32!GlobalFree", k_GlobalFree, 1}, {"kernel32!GlobalLock", k_GlobalLock, 1},
    {"kernel32!GlobalUnlock", k_GlobalUnlock, 1}, {"kernel32!GlobalSize", k_GlobalSize, 1}, {"kernel32!LocalFree", k_LocalFree, 1},
    {"kernel32!GlobalMemoryStatus", k_GlobalMemoryStatus, 1}, {"kernel32!GlobalMemoryStatusEx", k_GlobalMemoryStatusEx, 1},
    {"kernel32!GetTickCount", k_GetTickCount, 0}, {"kernel32!QueryPerformanceCounter", k_QueryPerformanceCounter, 1},
    {"kernel32!QueryPerformanceFrequency", k_QueryPerformanceFrequency, 1},
    {"kernel32!GetSystemTimeAsFileTime", k_GetSystemTimeAsFileTime, 1}, {"kernel32!GetSystemTime", k_GetSystemTime, 1},
    {"kernel32!GetLocalTime", k_GetLocalTime, 1}, {"kernel32!FileTimeToSystemTime", k_FileTimeToSystemTime, 2},
    {"kernel32!SystemTimeToFileTime", k_SystemTimeToFileTime, 2}, {"kernel32!FileTimeToLocalFileTime", k_FileTimeToLocalFileTime, 2},
    {"kernel32!SystemTimeToTzSpecificLocalTime", k_SystemTimeToTzSpecificLocalTime, 3},
    {"kernel32!GetTimeZoneInformation", k_GetTimeZoneInformation, 1},
    {"kernel32!FileTimeToDosDateTime", k_FileTimeToDosDateTime, 3}, {"kernel32!DosDateTimeToFileTime", k_DosDateTimeToFileTime, 3},
    {"kernel32!GetProcessTimes", k_GetProcessTimes, 5}, {"kernel32!GetThreadTimes", k_GetProcessTimes, 5},
    {"kernel32!GetSystemInfo", k_GetSystemInfo, 1}, {"kernel32!GetLogicalProcessorInformation", k_GetLogicalProcessorInformation, 2},
    {"kernel32!GetNumaHighestNodeNumber", k_GetNumaHighestNodeNumber, 1},
    {"kernel32!IsProcessorFeaturePresent", k_IsProcessorFeaturePresent, 1},
    {"kernel32!GetVersionExA", k_GetVersionExA, 1}, {"kernel32!GetVersionExW", k_GetVersionExW, 1},
    {"kernel32!VerSetConditionMask", k_VerSetConditionMask, 4}, {"kernel32!VerifyVersionInfoW", k_VerifyVersionInfoW, 4},
    {"kernel32!GetComputerNameA", k_GetComputerNameA, 2},
    {"kernel32!GetEnvironmentStrings", k_GetEnvironmentStrings, 0}, {"kernel32!GetEnvironmentStringsW", k_GetEnvironmentStringsW, 0},
    {"kernel32!FreeEnvironmentStringsA", k_FreeEnvironmentStrings, 1}, {"kernel32!FreeEnvironmentStringsW", k_FreeEnvironmentStrings, 1},
    {"kernel32!GetEnvironmentVariableA", k_GetEnvironmentVariableA, 3},
    {"kernel32!SetEnvironmentVariableA", k_SetEnvironmentVariableA, 2}, {"kernel32!SetEnvironmentVariableW", k_SetEnvironmentVariableW, 2},
    {"kernel32!GetStartupInfoA", k_GetStartupInfoA, 1}, {"kernel32!GetStartupInfoW", k_GetStartupInfoA, 1},
    {"kernel32!SetHandleCount", k_SetHandleCount, 1},
    {"kernel32!IsDebuggerPresent", k_IsDebuggerPresent, 0}, {"kernel32!OutputDebugStringA", k_OutputDebugStringA, 1},
    {"kernel32!OutputDebugStringW", k_OutputDebugStringW, 1},
    {"kernel32!SetUnhandledExceptionFilter", k_SetUnhandledExceptionFilter, 1},
    {"kernel32!UnhandledExceptionFilter", k_UnhandledExceptionFilter, 1}, {"kernel32!SetErrorMode", k_SetErrorMode, 1},
    {"kernel32!RaiseException", k_RaiseException, 4}, {"kernel32!RtlUnwind", k_RtlUnwind, 4},
    {"kernel32!FormatMessageA", k_FormatMessageA, 7},
    {"kernel32!CreateToolhelp32Snapshot", k_CreateToolhelp32Snapshot, 2},
    {"kernel32!Process32First", k_ToolhelpNone, 2}, {"kernel32!Process32Next", k_ToolhelpNone, 2},
    {"kernel32!Thread32First", k_ToolhelpNone, 2}, {"kernel32!Thread32Next", k_ToolhelpNone, 2},
    {"kernel32!CreateProcessA", k_CreateProcessA, 10}, {"kernel32!OpenProcess", k_OpenProcess, 3},
    {"kernel32!TerminateProcess", k_TerminateProcess, 2}, {"kernel32!GetExitCodeProcess", k_GetExitCodeProcess, 2},
    {"kernel32!CreateActCtxA", k_CreateActCtxA, 1}, {"kernel32!ActivateActCtx", k_ActivateActCtx, 2},
    {"kernel32!DeactivateActCtx", k_DeactivateActCtx, 2}, {"kernel32!GetProfileStringA", k_GetProfileStringA, 5},
    {"kernel32!GetACP", k_GetACP, 0}, {"kernel32!GetOEMCP", k_GetOEMCP, 0}, {"kernel32!IsValidCodePage", k_IsValidCodePage, 1},
    {"kernel32!GetCPInfo", k_GetCPInfo, 2},
    {"kernel32!MultiByteToWideChar", k_MultiByteToWideChar, 6}, {"kernel32!WideCharToMultiByte", k_WideCharToMultiByte, 8},
    {"kernel32!GetStringTypeA", k_GetStringTypeA, 5}, {"kernel32!GetStringTypeW", k_GetStringTypeW, 4},
    {"kernel32!LCMapStringA", k_LCMapStringA, 6}, {"kernel32!LCMapStringW", k_LCMapStringW, 6},
    {"kernel32!CompareStringA", k_CompareStringA, 6}, {"kernel32!CompareStringW", k_CompareStringW, 6},
    {"kernel32!GetLocaleInfoA", k_GetLocaleInfoA, 4}, {"kernel32!GetLocaleInfoW", k_GetLocaleInfoW, 4},
    {"kernel32!GetUserDefaultLCID", k_GetUserDefaultLCID, 0}, {"kernel32!IsValidLocale", k_IsValidLocale, 2},
    {"kernel32!EnumSystemLocalesW", k_EnumSystemLocalesW, 2},
    {"kernel32!GetDateFormatW", k_GetDateFormatW, 6}, {"kernel32!GetTimeFormatW", k_GetTimeFormatW, 6},
    {"kernel32!AreFileApisANSI", k_AreFileApisANSI, 0},
    {"kernel32!lstrlenA", k_lstrlenA, 1}, {"kernel32!lstrcpyA", k_lstrcpyA, 2}, {"kernel32!lstrcatA", k_lstrcatA, 2},
};
WIN_TABLE(kernel_apis)
