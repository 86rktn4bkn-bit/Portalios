// Objets noyau Windows et synchronisation : poignées, événements, mutex,
// sémaphores, threads (CreateThread...), WaitFor*, sections critiques, Sleep,
// Interlocked*, listes SList, files de minuteries.
//
// Toute l'attente passe par un verrou et une condition uniques (win_objects_lock,
// win_objects_cond) : simple et sans interblocage avec la porte invitée, que l'on
// relâche (rt_guest_suspend) avant de prendre le verrou d'objets pour attendre.
#include "win32.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

pthread_mutex_t win_objects_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t win_objects_cond = PTHREAD_COND_INITIALIZER;
void win_objects_changed(void) { pthread_cond_broadcast(&win_objects_cond); }

#define MAX_OBJECTS 16384u
#define HANDLE_BASE 0x1000u
static WinObject *objects[MAX_OBJECTS];
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t win_object_new(int type, WinObject **out) {
    WinObject *o = calloc(1, sizeof(*o));
    if (!o) return 0;
    o->type = type; o->refs = 1; o->fd = -1; o->mapping_fd = -1;
    pthread_mutex_lock(&table_lock);
    for (uint32_t i = 0; i < MAX_OBJECTS; ++i)
        if (!objects[i]) {
            objects[i] = o;
            pthread_mutex_unlock(&table_lock);
            if (out) *out = o;
            return HANDLE_BASE + 4 * i;
        }
    pthread_mutex_unlock(&table_lock);
    free(o);
    return 0;
}
static WinObject *lookup(uint32_t handle) {
    if (handle < HANDLE_BASE || (handle - HANDLE_BASE) % 4 || (handle - HANDLE_BASE) / 4 >= MAX_OBJECTS) return NULL;
    return objects[(handle - HANDLE_BASE) / 4];
}
WinObject *win_object(uint32_t handle, int type) {
    pthread_mutex_lock(&table_lock);
    WinObject *o = lookup(handle);
    pthread_mutex_unlock(&table_lock);
    return o && (type == WIN_OBJ_FREE || o->type == type) ? o : NULL;
}
void win_object_destroy(WinObject *o);   // win_file.c : libère ressources fichier/recherche/projection
void win_object_close(uint32_t handle) {
    pthread_mutex_lock(&table_lock);
    WinObject *o = lookup(handle);
    if (o) objects[(handle - HANDLE_BASE) / 4] = NULL;
    pthread_mutex_unlock(&table_lock);
    if (o && --o->refs <= 0) win_object_destroy(o);
}
static uint32_t duplicate(WinObject *o) {
    pthread_mutex_lock(&table_lock);
    for (uint32_t i = 0; i < MAX_OBJECTS; ++i)
        if (!objects[i]) { objects[i] = o; ++o->refs; pthread_mutex_unlock(&table_lock); return HANDLE_BASE + 4 * i; }
    pthread_mutex_unlock(&table_lock);
    return 0;
}

// ---- Threads ----------------------------------------------------------------
typedef struct WinThread {
    CPU cpu;
    pthread_t native;
    uint32_t entry, parameter, stack, stack_size, exit_code, id, handle_object;
    int started, finished, suspended;
    jmp_buf exit_jump;
} WinThread;
static _Thread_local WinThread *current_thread;
static uint32_t next_tid = 0x10000;   // indices de CPU distincts de ceux de threads.c

static int signaled(WinObject *o, uint32_t me) {
    switch (o->type) {
    case WIN_OBJ_EVENT: case WIN_OBJ_TIMER: return o->signaled;
    case WIN_OBJ_MUTEX: return !o->owner || o->owner == me;
    case WIN_OBJ_SEMAPHORE: return o->count > 0;
    case WIN_OBJ_THREAD: return o->thread && o->thread->finished;
    case WIN_OBJ_PROCESS: return 0;
    default: return 1;   // fichiers, consoles : toujours signalés
    }
}
static void acquire_object(WinObject *o, uint32_t me) {
    if (o->type == WIN_OBJ_EVENT && !o->manual_reset) o->signaled = 0;
    else if (o->type == WIN_OBJ_MUTEX) { o->owner = me; ++o->recursion; }
    else if (o->type == WIN_OBJ_SEMAPHORE) --o->count;
}
// Attente générique : renvoie WAIT_OBJECT_0 + i, WAIT_TIMEOUT ou WAIT_FAILED.
static uint32_t wait_objects(CPU *c, const uint32_t *handles, uint32_t count, int all, uint32_t milliseconds) {
    WinObject *list[64];
    if (!count || count > 64) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); return WIN_WAIT_FAILED; }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t h = handles[i];
        if (h == WIN_CURRENT_THREAD || h == WIN_CURRENT_PROCESS) { static WinObject never = {.type = WIN_OBJ_PROCESS}; list[i] = &never; continue; }
        list[i] = win_object(h, WIN_OBJ_FREE);
        if (!list[i]) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); return WIN_WAIT_FAILED; }
    }
    uint32_t me = win_thread_id(c);
    struct timespec deadline;
    if (milliseconds != WIN_INFINITE) {
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += milliseconds / 1000; deadline.tv_nsec += (long)(milliseconds % 1000) * 1000000;
        if (deadline.tv_nsec >= 1000000000) { ++deadline.tv_sec; deadline.tv_nsec -= 1000000000; }
    }
    unsigned saved = rt_guest_suspend();
    pthread_mutex_lock(&win_objects_lock);
    uint32_t result = WIN_WAIT_TIMEOUT;
    for (;;) {
        if (all) {
            uint32_t ready = 0;
            for (uint32_t i = 0; i < count; ++i) ready += signaled(list[i], me) != 0;
            if (ready == count) { for (uint32_t i = 0; i < count; ++i) acquire_object(list[i], me); result = WIN_WAIT_OBJECT_0; break; }
        } else {
            uint32_t i = 0;
            while (i < count && !signaled(list[i], me)) ++i;
            if (i < count) { acquire_object(list[i], me); result = WIN_WAIT_OBJECT_0 + i; break; }
        }
        if (!milliseconds) break;
        int error = milliseconds == WIN_INFINITE ? pthread_cond_wait(&win_objects_cond, &win_objects_lock)
                                                 : pthread_cond_timedwait(&win_objects_cond, &win_objects_lock, &deadline);
        if (error == ETIMEDOUT) {
            // Dernier essai à l'échéance, comme Windows.
            uint32_t ready = 0, first = count;
            for (uint32_t i = 0; i < count; ++i) if (signaled(list[i], me)) { ++ready; if (first == count) first = i; }
            if (all && ready == count) { for (uint32_t i = 0; i < count; ++i) acquire_object(list[i], me); result = WIN_WAIT_OBJECT_0; }
            else if (!all && first < count) { acquire_object(list[first], me); result = WIN_WAIT_OBJECT_0 + first; }
            break;
        }
    }
    pthread_mutex_unlock(&win_objects_lock);
    rt_guest_resume(saved);
    return result;
}
static void k_WaitForSingleObject(CPU *c) { uint32_t h = ARG(0); RET(wait_objects(c, &h, 1, 0, ARG(1))); }
static void k_WaitForSingleObjectEx(CPU *c) { uint32_t h = ARG(0); RET(wait_objects(c, &h, 1, 0, ARG(1))); }
static void k_WaitForMultipleObjects(CPU *c) {
    uint32_t count = ARG(0), handles[64];
    if (count > 64) RET(WIN_WAIT_FAILED);
    for (uint32_t i = 0; i < count; ++i) handles[i] = R32(ARG(1) + 4 * i);
    RET(wait_objects(c, handles, count, ARG(2) != 0, ARG(3)));
}
int win_messages_pending(void);   // win_window.c
// Objets et file de messages (runtime/win_window.c) : tranches de 4 ms ; un
// message en attente rend WAIT_OBJECT_0 + count comme Windows (QS_* non filtrés).
static void k_MsgWaitForMultipleObjects(CPU *c) {
    uint32_t count = ARG(0), handles[64], all = ARG(2) != 0, ms = ARG(3);
    if (count > 64) RET(WIN_WAIT_FAILED);
    for (uint32_t i = 0; i < count; ++i) handles[i] = R32(ARG(1) + 4 * i);
    struct timespec start; clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        if (win_messages_pending()) RET(WIN_WAIT_OBJECT_0 + count);
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t spent = (uint64_t)(now.tv_sec - start.tv_sec) * 1000 + (uint64_t)((now.tv_nsec - start.tv_nsec) / 1000000);
        uint32_t left = ms == WIN_INFINITE ? 4 : spent >= ms ? 0 : (uint32_t)(ms - spent);
        uint32_t slice = left < 4 ? left : 4;
        if (count) {
            uint32_t r = wait_objects(c, handles, count, all, slice);
            if (r != WIN_WAIT_TIMEOUT) RET(r);
        } else if (slice) {
            unsigned saved = rt_guest_suspend(); usleep(slice * 1000u); rt_guest_resume(saved);
        }
        if (ms != WIN_INFINITE && spent >= ms) RET(WIN_WAIT_TIMEOUT);
    }
}
static void k_SignalObjectAndWait(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_FREE);
    if (o) {
        pthread_mutex_lock(&win_objects_lock);
        if (o->type == WIN_OBJ_EVENT) o->signaled = 1;
        else if (o->type == WIN_OBJ_SEMAPHORE && o->count < o->maximum) ++o->count;
        else if (o->type == WIN_OBJ_MUTEX && o->recursion && !--o->recursion) o->owner = 0;
        win_objects_changed();
        pthread_mutex_unlock(&win_objects_lock);
    }
    uint32_t h = ARG(1);
    RET(wait_objects(c, &h, 1, 0, ARG(2)));
}

static uint32_t create_event(CPU *c, int manual, int initial) {
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_EVENT, &o);
    if (!h) { win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); return 0; }
    o->manual_reset = manual; o->signaled = initial;
    win_set_error(c, WIN_ERROR_SUCCESS);
    return h;
}
// Noms : ignorés (aucun objet partagé entre processus) ; un événement nommé est neuf.
static void k_CreateEventA(CPU *c) { RET(create_event(c, ARG(1) != 0, ARG(2) != 0)); }
static void k_CreateEventW(CPU *c) { RET(create_event(c, ARG(1) != 0, ARG(2) != 0)); }
static void set_event(CPU *c, uint32_t handle, int state) {
    WinObject *o = win_object(handle, WIN_OBJ_EVENT);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); c->eax = 0; return; }
    pthread_mutex_lock(&win_objects_lock);
    o->signaled = state;
    if (state) win_objects_changed();
    pthread_mutex_unlock(&win_objects_lock);
    c->eax = 1;
}
static void k_SetEvent(CPU *c) { set_event(c, ARG(0), 1); }
static void k_ResetEvent(CPU *c) { set_event(c, ARG(0), 0); }
static void k_CreateMutexA(CPU *c) {
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_MUTEX, &o);
    if (!h) RET(0);
    if (ARG(1)) { o->owner = win_thread_id(c); o->recursion = 1; }
    win_set_error(c, WIN_ERROR_SUCCESS);
    RET(h);
}
static void k_ReleaseMutex(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_MUTEX);
    uint32_t me = win_thread_id(c);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    pthread_mutex_lock(&win_objects_lock);
    int ok = o->owner == me && o->recursion;
    if (ok && !--o->recursion) { o->owner = 0; win_objects_changed(); }
    pthread_mutex_unlock(&win_objects_lock);
    if (!ok) win_set_error(c, 288);   // ERROR_NOT_OWNER
    RET(ok);
}
static uint32_t create_semaphore(CPU *c, int32_t initial, int32_t maximum) {
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_SEMAPHORE, &o);
    if (!h) return 0;
    o->count = initial; o->maximum = maximum;
    win_set_error(c, WIN_ERROR_SUCCESS);
    return h;
}
static void k_CreateSemaphoreA(CPU *c) { RET(create_semaphore(c, (int32_t)ARG(1), (int32_t)ARG(2))); }
static void k_CreateSemaphoreW(CPU *c) { RET(create_semaphore(c, (int32_t)ARG(1), (int32_t)ARG(2))); }
static void k_ReleaseSemaphore(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_SEMAPHORE);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    pthread_mutex_lock(&win_objects_lock);
    int32_t previous = o->count, add = (int32_t)ARG(1);
    int ok = add > 0 && previous + add <= o->maximum;
    if (ok) { o->count += add; win_objects_changed(); }
    pthread_mutex_unlock(&win_objects_lock);
    if (ARG(2)) W32(ARG(2), (uint32_t)previous);
    if (!ok) win_set_error(c, 298);   // ERROR_TOO_MANY_POSTS
    RET(ok);
}
static void k_CloseHandle(CPU *c) {
    uint32_t h = ARG(0);
    if (h == WIN_CURRENT_PROCESS || h == WIN_CURRENT_THREAD) RET(1);
    if (!win_object(h, WIN_OBJ_FREE)) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    win_object_close(h);
    RET(1);
}
static void k_DuplicateHandle(CPU *c) {
    uint32_t source = ARG(1), out = ARG(3), options = ARG(6), handle = 0;
    if (source == WIN_CURRENT_THREAD && current_thread) source = current_thread->handle_object;
    WinObject *o = win_object(source, WIN_OBJ_FREE);
    if (o) handle = duplicate(o);
    else if (source == WIN_CURRENT_THREAD || source == WIN_CURRENT_PROCESS) handle = source;   // fil principal
    if (!handle) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    if (options & 1) win_object_close(source);   // DUPLICATE_CLOSE_SOURCE
    if (out) W32(out, handle);
    RET(1);
}

static void *thread_main(void *opaque) {
    WinThread *t = opaque;
    current_thread = t;
    // Créé suspendu : attendre ResumeThread (hors de la porte invitée).
    pthread_mutex_lock(&win_objects_lock);
    while (t->suspended) pthread_cond_wait(&win_objects_cond, &win_objects_lock);
    pthread_mutex_unlock(&win_objects_lock);
    rt_guest_enter();
    CPU *c = &t->cpu;
    win_thread_tls_setup(c);
    if (!setjmp(t->exit_jump)) {
        win_thread_attach_all(c, 2);   // DLL_THREAD_ATTACH
        uint32_t args[] = {t->parameter};
        t->exit_code = rt_invoke_stdcall(c, t->entry, args, 1);
    }
    win_thread_attach_all(c, 3);   // DLL_THREAD_DETACH
    win_thread_tls_release(c);
    pthread_mutex_lock(&win_objects_lock);
    t->finished = 1;
    win_objects_changed();
    pthread_mutex_unlock(&win_objects_lock);
    current_thread = NULL;
    rt_guest_leave();
    return NULL;
}
static void k_CreateThread(CPU *c) {
    uint32_t stack = ARG(1), entry = ARG(2), parameter = ARG(3), flags = ARG(4), id_out = ARG(5);
    WinThread *t = calloc(1, sizeof(*t));
    WinObject *o;
    uint32_t handle = t ? win_object_new(WIN_OBJ_THREAD, &o) : 0;
    if (!handle) { free(t); win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }
    o->thread = t;
    ++o->refs;   // le thread garde son objet jusqu'à la fin (poignée fermée tôt par le jeu)
    rt_cpu_reset(&t->cpu);
    t->cpu.tid = __atomic_fetch_add(&next_tid, 1, __ATOMIC_RELAXED);
    t->cpu.fcw = c->fcw; t->cpu.mxcsr = c->mxcsr;
    t->entry = entry; t->parameter = parameter; t->handle_object = handle;
    t->stack_size = stack ? (stack + 0xffff) & ~0xffffu : 0x100000u;
    if (t->stack_size < 0x40000) t->stack_size = 0x40000;
    t->stack = rt_mmap(c, 0, t->stack_size, 3, 0x22, -1, 0);
    if (t->stack == UINT32_MAX) { win_object_close(handle); win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }
    t->cpu.esp = t->stack + t->stack_size - 16;
    t->suspended = (flags & 4) != 0;   // CREATE_SUSPENDED
    // TEB et identifiant créés ici (sous la porte) : connus avant le démarrage.
    rt_teb(&t->cpu);
    t->id = win_thread_id(&t->cpu);
    win_teb_set_stack(&t->cpu, t->stack + t->stack_size, t->stack);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);
    int error = pthread_create(&t->native, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (error) { rt_munmap(t->stack, t->stack_size); win_object_close(handle); win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }
    pthread_detach(t->native);
    if (id_out) W32(id_out, t->id);
    RET(handle);
}
static void k_ExitThread(CPU *c) {
    if (!current_thread) {   // fil principal : fin du processus
        win_exit_process(c, ARG(0));
    }
    current_thread->exit_code = ARG(0);
    longjmp(current_thread->exit_jump, 1);
}
static void k_FreeLibraryAndExitThread(CPU *c) {
    W32(c->esp + 4, ARG(1));   // ExitThread(code)
    k_ExitThread(c);
}
static void k_TerminateThread(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_THREAD);
    fprintf(stderr, "[win] TerminateThread ignored (thread keeps running)\n");
    RET(o != NULL);
}
static void k_GetExitCodeThread(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_THREAD);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    if (ARG(1)) W32(ARG(1), o->thread->finished ? o->thread->exit_code : 259);   // STILL_ACTIVE
    RET(1);
}
static void k_ResumeThread(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_THREAD);
    if (!o) RET(0xffffffffu);
    pthread_mutex_lock(&win_objects_lock);
    uint32_t previous = (uint32_t)o->thread->suspended;
    o->thread->suspended = 0;
    win_objects_changed();
    pthread_mutex_unlock(&win_objects_lock);
    RET(previous);
}
static void k_SuspendThread(CPU *c) { (void)c; fprintf(stderr, "[win] SuspendThread ignored\n"); RET(0); }
static void k_GetCurrentThread(CPU *c) { RET(WIN_CURRENT_THREAD); }
static void k_GetCurrentThreadId(CPU *c) { RET(win_thread_id(c)); }
static void k_GetCurrentProcess(CPU *c) { RET(WIN_CURRENT_PROCESS); }
static void k_GetCurrentProcessId(CPU *c) { RET(0x1000); }
static void k_OpenThread(CPU *c) {
    // Rarement utile (profilage, vidage) : refusé.
    win_set_error(c, WIN_ERROR_ACCESS_DENIED); RET(0);
}
static void k_SetThreadPriority(CPU *c) { RET(1); }
static void k_GetThreadPriority(CPU *c) { RET(0); }
static void k_SetThreadPriorityBoost(CPU *c) { RET(1); }
static void k_SetPriorityClass(CPU *c) { RET(1); }
static void k_SetThreadAffinityMask(CPU *c) { RET(1); }
static void k_GetProcessAffinityMask(CPU *c) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t mask = n >= 32 ? 0xffffffffu : (1u << n) - 1;
    if (ARG(1)) W32(ARG(1), mask);
    if (ARG(2)) W32(ARG(2), mask);
    RET(1);
}
static void k_SetThreadContext(CPU *c) { win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(0); }
static void k_Sleep(CPU *c) {
    uint32_t ms = ARG(0);
    unsigned saved = rt_guest_suspend();
    if (ms) { struct timespec d = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&d, NULL); }
    else sched_yield();
    rt_guest_resume(saved);
    RET(0);
}
static void k_SwitchToThread(CPU *c) { unsigned s = rt_guest_suspend(); sched_yield(); rt_guest_resume(s); RET(1); }

// ---- Sections critiques -----------------------------------------------------
// Structure invitée (24 octets) : DebugInfo, LockCount, RecursionCount,
// OwningThread, LockSemaphore, SpinCount. Le verrou réel est hôte, retrouvé par
// l'adresse ; RecursionCount et OwningThread restent à jour pour le code invité.
typedef struct Section { uint32_t address; pthread_mutex_t mutex; struct Section *next; } Section;
#define SECTION_BUCKETS 1024u
static Section *sections[SECTION_BUCKETS];
static pthread_mutex_t section_lock = PTHREAD_MUTEX_INITIALIZER;
static Section *section(uint32_t address, int create) {
    unsigned b = (address >> 3) % SECTION_BUCKETS;
    pthread_mutex_lock(&section_lock);
    Section *s = sections[b];
    while (s && s->address != address) s = s->next;
    if (!s && create) {
        s = calloc(1, sizeof(*s));
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&s->mutex, &attr);
        pthread_mutexattr_destroy(&attr);
        s->address = address; s->next = sections[b]; sections[b] = s;
    }
    pthread_mutex_unlock(&section_lock);
    return s;
}
static void init_section(CPU *c, uint32_t address, uint32_t spin) {
    memset(rt_write_span(c, address, 24), 0, 24);
    W32(address + 4, 0xffffffffu);   // LockCount = -1 : libre
    W32(address + 20, spin);
    section(address, 1);
}
static void k_InitializeCriticalSection(CPU *c) { init_section(c, ARG(0), 0); RET(0); }
static void k_InitializeCriticalSectionAndSpinCount(CPU *c) { init_section(c, ARG(0), ARG(1)); RET(1); }
static void k_InitializeCriticalSectionEx(CPU *c) { init_section(c, ARG(0), ARG(1)); RET(1); }
static void k_DeleteCriticalSection(CPU *c) {
    uint32_t address = ARG(0);
    unsigned b = (address >> 3) % SECTION_BUCKETS;
    pthread_mutex_lock(&section_lock);
    Section **link = &sections[b];
    while (*link && (*link)->address != address) link = &(*link)->next;
    Section *s = *link;
    if (s) *link = s->next;
    pthread_mutex_unlock(&section_lock);
    if (s) { pthread_mutex_destroy(&s->mutex); free(s); }
    RET(0);
}
static void k_EnterCriticalSection(CPU *c) {
    uint32_t address = ARG(0);
    Section *s = section(address, 1);   // structure jamais initialisée (zéros) : tolérée
    if (pthread_mutex_trylock(&s->mutex)) {
        unsigned saved = rt_guest_suspend();
        pthread_mutex_lock(&s->mutex);
        rt_guest_resume(saved);
    }
    W32(address + 8, R32(address + 8) + 1);
    W32(address + 12, win_thread_id(c));
    W32(address + 4, R32(address + 4) + 1);
    RET(0);
}
static void k_TryEnterCriticalSection(CPU *c) {
    uint32_t address = ARG(0);
    Section *s = section(address, 1);
    if (pthread_mutex_trylock(&s->mutex)) RET(0);
    W32(address + 8, R32(address + 8) + 1); W32(address + 12, win_thread_id(c)); W32(address + 4, R32(address + 4) + 1);
    RET(1);
}
static void k_LeaveCriticalSection(CPU *c) {
    uint32_t address = ARG(0);
    Section *s = section(address, 0);
    if (!s) RET(0);
    uint32_t depth = R32(address + 8);
    if (depth) { W32(address + 8, depth - 1); if (depth == 1) W32(address + 12, 0); }
    W32(address + 4, R32(address + 4) - 1);
    pthread_mutex_unlock(&s->mutex);
    RET(0);
}

// ---- Interlocked (la porte invitée sérialise tout le code invité) ------------
static void k_InterlockedIncrement(CPU *c) { uint32_t a = ARG(0), v = R32(a) + 1; W32(a, v); RET(v); }
static void k_InterlockedDecrement(CPU *c) { uint32_t a = ARG(0), v = R32(a) - 1; W32(a, v); RET(v); }
static void k_InterlockedExchangeAdd(CPU *c) { uint32_t a = ARG(0), v = R32(a); W32(a, v + ARG(1)); RET(v); }
static void k_InterlockedExchange(CPU *c) { uint32_t a = ARG(0), v = R32(a); W32(a, ARG(1)); RET(v); }
static void k_InterlockedCompareExchange(CPU *c) { uint32_t a = ARG(0), v = R32(a); if (v == ARG(2)) W32(a, ARG(1)); RET(v); }
// SLIST_HEADER x86 : Next (4), Depth (2), Sequence (2).
static void k_InitializeSListHead(CPU *c) { W32(ARG(0), 0); W32(ARG(0) + 4, 0); RET(0); }
static void k_InterlockedPushEntrySList(CPU *c) {
    uint32_t head = ARG(0), entry = ARG(1), first = R32(head);
    W32(entry, first); W32(head, entry);
    W16(head + 4, R16(head + 4) + 1); W16(head + 6, R16(head + 6) + 1);
    RET(first);
}
static void k_InterlockedPopEntrySList(CPU *c) {
    uint32_t head = ARG(0), first = R32(head);
    if (first) { W32(head, R32(first)); W16(head + 4, R16(head + 4) - 1); W16(head + 6, R16(head + 6) + 1); }
    RET(first);
}
static void k_InterlockedFlushSList(CPU *c) { uint32_t head = ARG(0), first = R32(head); W32(head, 0); W16(head + 4, 0); RET(first); }
static void k_QueryDepthSList(CPU *c) { RET(R16(ARG(0) + 4)); }

// ---- Minuteries (files de minuteries, attentes enregistrées) ------------------
// Un fil hôte par minuterie appelle le rappel invité (WAITORTIMERCALLBACK,
// __stdcall (PVOID, BOOLEAN)) depuis un CPU étranger.
typedef struct Timer {
    uint32_t callback, parameter, due, period, handle;
    int cancelled;
    pthread_t native;
    struct Timer *next;
} Timer;
static void *timer_main(void *opaque) {
    Timer *t = opaque;
    uint32_t delay = t->due;
    for (;;) {
        if (delay) { struct timespec d = {delay / 1000, (long)(delay % 1000) * 1000000}; nanosleep(&d, NULL); }
        if (__atomic_load_n(&t->cancelled, __ATOMIC_ACQUIRE)) break;
        CPU *c = rt_foreign_thread_attach();
        rt_guest_enter();
        rt_teb(c);
        uint32_t args[] = {t->parameter, 1};
        rt_invoke_stdcall(c, t->callback, args, 2);
        rt_guest_leave();
        if (!t->period) break;
        delay = t->period;
    }
    return NULL;
}
static void k_CreateTimerQueue(CPU *c) { RET(win_object_new(WIN_OBJ_TIMERQUEUE, NULL)); }
static void k_CreateTimerQueueTimer(CPU *c) {
    uint32_t out = ARG(0);
    Timer *t = calloc(1, sizeof(*t));
    WinObject *o;
    uint32_t handle = t ? win_object_new(WIN_OBJ_TIMER, &o) : 0;
    if (!handle) { free(t); win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }
    o->extra = t;
    t->callback = ARG(2); t->parameter = ARG(3); t->due = ARG(4); t->period = ARG(5); t->handle = handle;
    if (pthread_create(&t->native, NULL, timer_main, t)) { win_object_close(handle); RET(0); }
    pthread_detach(t->native);
    if (out) W32(out, handle);
    RET(1);
}
static void k_ChangeTimerQueueTimer(CPU *c) {
    WinObject *o = win_object(ARG(1), WIN_OBJ_TIMER);
    if (!o) RET(0);
    Timer *t = o->extra;
    t->period = ARG(3);
    RET(1);
}
static void k_DeleteTimerQueueTimer(CPU *c) {
    WinObject *o = win_object(ARG(1), WIN_OBJ_TIMER);
    if (o) __atomic_store_n(&((Timer *)o->extra)->cancelled, 1, __ATOMIC_RELEASE);   // le fil se termine seul
    RET(1);
}
static void k_RegisterWaitForSingleObject(CPU *c) {
    fprintf(stderr, "[win] RegisterWaitForSingleObject: unsupported\n");
    win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(0);
}
static void k_UnregisterWait(CPU *c) { RET(1); }
static void k_UnregisterWaitEx(CPU *c) { RET(1); }

static const WinApi sync_apis[] = {
    {"kernel32!WaitForSingleObject", k_WaitForSingleObject, 2}, {"kernel32!WaitForSingleObjectEx", k_WaitForSingleObjectEx, 3},
    {"kernel32!WaitForMultipleObjects", k_WaitForMultipleObjects, 4}, {"user32!MsgWaitForMultipleObjects", k_MsgWaitForMultipleObjects, 5},
    {"kernel32!SignalObjectAndWait", k_SignalObjectAndWait, 4},
    {"kernel32!CreateEventA", k_CreateEventA, 4}, {"kernel32!CreateEventW", k_CreateEventW, 4},
    {"kernel32!SetEvent", k_SetEvent, 1}, {"kernel32!ResetEvent", k_ResetEvent, 1},
    {"kernel32!CreateMutexA", k_CreateMutexA, 3}, {"kernel32!ReleaseMutex", k_ReleaseMutex, 1},
    {"kernel32!CreateSemaphoreA", k_CreateSemaphoreA, 4}, {"kernel32!CreateSemaphoreW", k_CreateSemaphoreW, 4},
    {"kernel32!ReleaseSemaphore", k_ReleaseSemaphore, 3},
    {"kernel32!CloseHandle", k_CloseHandle, 1}, {"kernel32!DuplicateHandle", k_DuplicateHandle, 7},
    {"kernel32!CreateThread", k_CreateThread, 6}, {"kernel32!ExitThread", k_ExitThread, 1},
    {"kernel32!FreeLibraryAndExitThread", k_FreeLibraryAndExitThread, 2},
    {"kernel32!TerminateThread", k_TerminateThread, 2}, {"kernel32!GetExitCodeThread", k_GetExitCodeThread, 2},
    {"kernel32!ResumeThread", k_ResumeThread, 1}, {"kernel32!SuspendThread", k_SuspendThread, 1},
    {"kernel32!GetCurrentThread", k_GetCurrentThread, 0}, {"kernel32!GetCurrentThreadId", k_GetCurrentThreadId, 0},
    {"kernel32!GetCurrentProcess", k_GetCurrentProcess, 0}, {"kernel32!GetCurrentProcessId", k_GetCurrentProcessId, 0},
    {"kernel32!OpenThread", k_OpenThread, 3},
    {"kernel32!SetThreadPriority", k_SetThreadPriority, 2}, {"kernel32!GetThreadPriority", k_GetThreadPriority, 1},
    {"kernel32!SetThreadPriorityBoost", k_SetThreadPriorityBoost, 2}, {"kernel32!SetPriorityClass", k_SetPriorityClass, 2},
    {"kernel32!SetThreadAffinityMask", k_SetThreadAffinityMask, 2}, {"kernel32!GetProcessAffinityMask", k_GetProcessAffinityMask, 3},
    {"kernel32!SetThreadContext", k_SetThreadContext, 2},
    {"kernel32!Sleep", k_Sleep, 1}, {"kernel32!SwitchToThread", k_SwitchToThread, 0},
    {"kernel32!InitializeCriticalSection", k_InitializeCriticalSection, 1},
    {"kernel32!InitializeCriticalSectionAndSpinCount", k_InitializeCriticalSectionAndSpinCount, 2},
    {"kernel32!InitializeCriticalSectionEx", k_InitializeCriticalSectionEx, 3},
    {"kernel32!DeleteCriticalSection", k_DeleteCriticalSection, 1},
    {"kernel32!EnterCriticalSection", k_EnterCriticalSection, 1}, {"kernel32!TryEnterCriticalSection", k_TryEnterCriticalSection, 1},
    {"kernel32!LeaveCriticalSection", k_LeaveCriticalSection, 1},
    {"kernel32!InterlockedIncrement", k_InterlockedIncrement, 1}, {"kernel32!InterlockedDecrement", k_InterlockedDecrement, 1},
    {"kernel32!InterlockedExchangeAdd", k_InterlockedExchangeAdd, 2}, {"kernel32!InterlockedExchange", k_InterlockedExchange, 2},
    {"kernel32!InterlockedCompareExchange", k_InterlockedCompareExchange, 3},
    {"kernel32!InitializeSListHead", k_InitializeSListHead, 1}, {"kernel32!InterlockedPushEntrySList", k_InterlockedPushEntrySList, 2},
    {"kernel32!InterlockedPopEntrySList", k_InterlockedPopEntrySList, 1}, {"kernel32!InterlockedFlushSList", k_InterlockedFlushSList, 1},
    {"kernel32!QueryDepthSList", k_QueryDepthSList, 1},
    {"kernel32!CreateTimerQueue", k_CreateTimerQueue, 0}, {"kernel32!CreateTimerQueueTimer", k_CreateTimerQueueTimer, 7},
    {"kernel32!ChangeTimerQueueTimer", k_ChangeTimerQueueTimer, 4}, {"kernel32!DeleteTimerQueueTimer", k_DeleteTimerQueueTimer, 3},
    {"kernel32!RegisterWaitForSingleObject", k_RegisterWaitForSingleObject, 6},
    {"kernel32!UnregisterWait", k_UnregisterWait, 1}, {"kernel32!UnregisterWaitEx", k_UnregisterWaitEx, 2},
};
WIN_TABLE(sync_apis)
