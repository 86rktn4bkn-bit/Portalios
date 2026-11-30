// Couche Windows (Portalios) : ce dont les DLL Windows de Portal ont besoin pour
// tourner sur la runtime (kernel32, user32, gdi32, winmm, Winsock...). Les modules
// PE sont préparés par tools/winprep.py ; leurs imports système arrivent ici sous
// le nom « dll!fonction » (kernel32!CreateFileA).
//
// Chaque fichier win_*.c déclare une table WinApi (nom, fonction, nombre de mots
// retirés de la pile) enregistrée par WIN_TABLE. Les fonctions WINAPI sont
// __stdcall : l'appelé retire ses arguments ; win_shim (win_loader.c) s'en charge
// après l'appel en remontant l'adresse de retour. WIN_CDECL : l'appelant nettoie.
#pragma once
#include "rt.h"
#include "modules.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void (*WinFn)(CPU *c);
typedef struct { const char *name; WinFn fn; int8_t args; } WinApi;
#define WIN_CDECL (-1)
typedef struct WinTable { const WinApi *apis; size_t count; struct WinTable *next; } WinTable;
void win_register_table(WinTable *table);
#define WIN_TABLE(array) \
    static WinTable win_table_##array = {array, sizeof(array) / sizeof(*array), NULL}; \
    __attribute__((constructor)) static void win_register_##array(void) { win_register_table(&win_table_##array); }
const WinApi *win_find_api(const char *name);   // « kernel32!GetTickCount »

#define ARG(i) rt_arg32(c, (i))
#define RET(v) do { c->eax = (uint32_t)(v); return; } while (0)

// Constantes Win32 utiles.
#define WIN_TRUE 1u
#define WIN_FALSE 0u
#define WIN_INVALID_HANDLE 0xffffffffu
#define WIN_CURRENT_PROCESS 0xffffffffu
#define WIN_CURRENT_THREAD 0xfffffffeu
#define WIN_INFINITE 0xffffffffu
#define WIN_WAIT_OBJECT_0 0u
#define WIN_WAIT_ABANDONED 0x80u
#define WIN_WAIT_TIMEOUT 0x102u
#define WIN_WAIT_FAILED 0xffffffffu
enum {
    WIN_ERROR_SUCCESS = 0, WIN_ERROR_INVALID_FUNCTION = 1, WIN_ERROR_FILE_NOT_FOUND = 2, WIN_ERROR_PATH_NOT_FOUND = 3,
    WIN_ERROR_TOO_MANY_OPEN_FILES = 4, WIN_ERROR_ACCESS_DENIED = 5, WIN_ERROR_INVALID_HANDLE = 6,
    WIN_ERROR_NOT_ENOUGH_MEMORY = 8, WIN_ERROR_OUTOFMEMORY = 14, WIN_ERROR_NO_MORE_FILES = 18,
    WIN_ERROR_NOT_SUPPORTED = 50, WIN_ERROR_FILE_EXISTS = 80, WIN_ERROR_INVALID_PARAMETER = 87,
    WIN_ERROR_BROKEN_PIPE = 109, WIN_ERROR_CALL_NOT_IMPLEMENTED = 120, WIN_ERROR_INSUFFICIENT_BUFFER = 122,
    WIN_ERROR_MOD_NOT_FOUND = 126, WIN_ERROR_PROC_NOT_FOUND = 127, WIN_ERROR_DIR_NOT_EMPTY = 145,
    WIN_ERROR_ALREADY_EXISTS = 183, WIN_ERROR_ENVVAR_NOT_FOUND = 203, WIN_ERROR_MORE_DATA = 234,
    WIN_ERROR_NO_MORE_ITEMS = 259, WIN_ERROR_IO_PENDING = 997, WIN_ERROR_NOT_FOUND = 1168,
    WIN_ERROR_HANDLE_EOF = 38,
};

// TEB du thread courant (runtime/win_teb.c) et dernière erreur (TEB+0x34).
uint32_t rt_teb(CPU *c);
void win_set_error(CPU *c, uint32_t code);
uint32_t win_get_error(CPU *c);
uint32_t win_error_from_errno(int error);
uint32_t win_peb(void);
// Bloc TLS statique d'un module (tier0) pour le thread de `c` ; et le tableau.
void win_thread_tls_setup(CPU *c);
void win_thread_tls_release(CPU *c);
// TEB : pile [limit, base) du thread.
void win_teb_set_stack(CPU *c, uint32_t base, uint32_t limit);
uint32_t win_thread_id(CPU *c);   // identifiant Windows du thread (TEB ClientId)

// Appel invité __stdcall (DllMain, ThreadProc, rappels) : l'appelé dépile.
uint32_t rt_invoke_stdcall(CPU *c, uint32_t address, const uint32_t *args, size_t count);

// Chaînes : ANSI invitée (code page 1252 traitée en Latin-1, UTF-8 si demandé),
// UTF-16 invitée. Les fonctions renvoient la longueur écrite (sans le NUL).
size_t win_wide_len(uint32_t address);
size_t win_wide_to_utf8(uint32_t address, char *out, size_t size);         // -1 caractère : tout
size_t win_wide_n_to_utf8(uint32_t address, size_t count, char *out, size_t size);
size_t win_utf8_to_wide(const char *text, uint32_t address, size_t capacity);  // capacité en caractères
const char *win_guest_ansi(uint32_t address);   // NULL si address == 0

// Chemins Windows -> hôte. Racine factice « C:\Portal » = dossier du jeu.
void win_paths_init(const char *game_dir, const char *user_dir);
void win_paths_set_images(const char *images_dir);   // <prep>/bin : fichiers bin_data
const char *win_game_dir(void);
const char *win_user_dir(void);
// Chemin Windows (ANSI/UTF-8) -> chemin hôte réel (casse corrigée composant par
// composant si le chemin exact n'existe pas). Renvoie 0, ou -1 (hors racine).
int win_host_path(const char *windows_path, char *out, size_t size);
// Chemin Windows absolu normalisé (racine C:\Portal, répertoire courant appliqué).
void win_full_path(const char *windows_path, char *out, size_t size);
int win_module_virtual_file(const char *host_path);   // bin/X.dll préparé mais absent du disque
void win_path_invalidate(void);   // après création/suppression (cache de casse)
const char *win_current_directory(void);
int win_set_current_directory(const char *windows_path);
#define WIN_ROOT "C:\\Portal"

// Objets noyau : poignées 0x1000 + 4*i (multiples de 4 comme Windows).
enum { WIN_OBJ_FREE = 0, WIN_OBJ_FILE, WIN_OBJ_FIND, WIN_OBJ_EVENT, WIN_OBJ_MUTEX, WIN_OBJ_SEMAPHORE,
       WIN_OBJ_THREAD, WIN_OBJ_PROCESS, WIN_OBJ_MAPPING, WIN_OBJ_TIMERQUEUE, WIN_OBJ_TIMER, WIN_OBJ_WAIT,
       WIN_OBJ_CONSOLE, WIN_OBJ_HEAP, WIN_OBJ_OTHER };
typedef struct WinObject WinObject;
struct WinObject {
    int type, refs;
    // Synchronisation (sous win_objects_lock) :
    int signaled, manual_reset;        // événement
    uint32_t owner, recursion;         // mutex (identifiant de thread Windows)
    int32_t count, maximum;            // sémaphore
    // Fichier / console / recherche :
    int fd, append, console;
    char *path;
    struct WinFind *find;
    // Thread :
    struct WinThread *thread;
    // Projection de fichier :
    uint32_t mapping_size; int mapping_fd;
    void *extra;
};
WinObject *win_object(uint32_t handle, int type);   // NULL si poignée invalide ou d'un autre type
uint32_t win_object_new(int type, WinObject **out);
void win_object_close(uint32_t handle);
extern pthread_mutex_t win_objects_lock;
extern pthread_cond_t win_objects_cond;
void win_objects_changed(void);   // win_objects_lock tenu : réveille les attentes

// Fichiers (win_file.c) pour les sorties standard.
uint32_t win_std_handle(int which);   // 0 entrée, 1 sortie, 2 erreur

// Boucle d'entrée Windows (src/main.c) : charge launcher.dll et appelle LauncherMain.
int rt_win_main(CPU *c, const char *program, int argc, char **argv);
int win_program_is_pe(const char *program);
// Modules PE (win_loader.c).
const GuestModule *win_module_by_handle(uint32_t handle);
const GuestModule *win_module_by_address(uint32_t address);
uint32_t win_load_library(CPU *c, const char *path);   // HMODULE ou 0
void win_thread_attach_all(CPU *c, int reason);        // DLL_THREAD_ATTACH / DETACH
uint32_t win_exe_base(void);
uint32_t win_command_line_a(void);
uint32_t win_command_line_w(void);
int win_has_api(const char *dll, const char *function);
void win_exit_process(CPU *c, uint32_t code) __attribute__((noreturn));

// Temps Windows : FILETIME (100 ns depuis 1601) depuis un temps Unix.
uint64_t win_filetime_from_unix(int64_t seconds, int64_t nanoseconds);
uint64_t win_filetime_now(void);

static inline void win_write_wide_char(uint32_t address, uint16_t value) { W16(address, value); }
