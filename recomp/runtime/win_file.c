// Fichiers et chemins Windows : C:\Portal\... -> dossier du jeu (casse ignorée,
// '\' -> '/'), le reste de C:\ -> <user>/drive_c. Les modules préparés existent
// virtuellement dans bin\ et portal\bin\ (le jeu les cherche avant LoadLibrary ;
// sur l'iPhone ces dossiers ne sont pas copiés). Poignées de fichiers, recherche
// (FindFirstFile), attributs, dossiers, projections de fichiers, consoles.
#include "win32.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

static char game_dir[1024], user_dir[1024], current_dir[1024] = WIN_ROOT, images_dir[1024];
static pthread_mutex_t path_lock = PTHREAD_MUTEX_INITIALIZER;
const char *win_game_dir(void) { return game_dir; }
const char *win_user_dir(void) { return user_dir; }
const char *win_current_directory(void) { return current_dir; }
void win_paths_set_images(const char *images) { if (images && !realpath(images, images_dir)) snprintf(images_dir, sizeof(images_dir), "%s", images); }
void win_paths_init(const char *game, const char *user) {
    if (!realpath(game, game_dir)) snprintf(game_dir, sizeof(game_dir), "%s", game);
    snprintf(user_dir, sizeof(user_dir), "%s", user && *user ? user : game_dir);
    mkdir(user_dir, 0755);
}

// ---- FILETIME ---------------------------------------------------------------
#define FILETIME_UNIX_EPOCH 116444736000000000ull
uint64_t win_filetime_from_unix(int64_t seconds, int64_t nanoseconds) {
    return FILETIME_UNIX_EPOCH + (uint64_t)seconds * 10000000ull + (uint64_t)(nanoseconds / 100);
}
uint64_t win_filetime_now(void) {
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    return win_filetime_from_unix(t.tv_sec, t.tv_nsec);
}

// ---- Chemins ----------------------------------------------------------------
void win_full_path(const char *path, char *out, size_t size) {
    char work[2048], result[2048];
    const char *p = path;
    if (!strncmp(p, "\\\\?\\", 4) || !strncmp(p, "//?/", 4)) p += 4;
    size_t n = 0;
    if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':' && p[2] != '\\' && p[2] != '/') {
        // « C:x » : relatif au répertoire courant de ce lecteur (« C:. » = répertoire courant).
        pthread_mutex_lock(&path_lock);
        if ((current_dir[0] | 32) == (p[0] | 32)) n = (size_t)snprintf(work, sizeof(work), "%s\\%s", current_dir, p + 2);
        else n = (size_t)snprintf(work, sizeof(work), "%c:\\%s", p[0] & ~32, p + 2);
        pthread_mutex_unlock(&path_lock);
    } else if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':') {
        n = (size_t)snprintf(work, sizeof(work), "%c:\\%s", p[0] & ~32, p + 2);
    } else if (p[0] == '\\' || p[0] == '/') {
        n = (size_t)snprintf(work, sizeof(work), "C:%s", p);
    } else {
        pthread_mutex_lock(&path_lock);
        n = (size_t)snprintf(work, sizeof(work), "%s\\%s", current_dir, p);
        pthread_mutex_unlock(&path_lock);
    }
    (void)n;
    for (char *q = work; *q; ++q) if (*q == '/') *q = '\\';
    // Composants : « . » ignoré, « .. » remonte, séparateurs multiples fusionnés.
    char *parts[256]; int count = 0;
    char *save = NULL, *token = strtok_r(work + 3, "\\", &save);
    while (token && count < 256) {
        if (!strcmp(token, ".")) {}
        else if (!strcmp(token, "..")) { if (count) --count; }
        else parts[count++] = token;
        token = strtok_r(NULL, "\\", &save);
    }
    size_t at = (size_t)snprintf(result, sizeof(result), "%c:", work[0]);
    for (int i = 0; i < count && at < sizeof(result); ++i) at += (size_t)snprintf(result + at, sizeof(result) - at, "\\%s", parts[i]);
    // Comme Windows : une barre finale est gardée (« C:\\a\\ » reste un dossier), « \\. » non.
    size_t length = strlen(path);
    int trailing = length && (path[length - 1] == '\\' || path[length - 1] == '/');
    if (!count || (trailing && at + 1 < sizeof(result))) snprintf(result + at, sizeof(result) - at, "\\");
    snprintf(out, size, "%s", result);
}
// Composant `name` de `dir` sans tenir compte de la casse ; 0 si trouvé (corrigé dans out).
static int find_casefold(const char *dir, const char *name, char *out, size_t size) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) if (!strcasecmp(e->d_name, name)) { snprintf(out, size, "%s", e->d_name); found = 0; break; }
    closedir(d);
    return found;
}
static void resolve_case(const char *root, const char *rest, char *out, size_t size) {
    // rest : composants séparés par '/', relatifs à root (qui existe).
    char built[2048];
    snprintf(built, sizeof(built), "%s", root);
    char copy[2048]; snprintf(copy, sizeof(copy), "%s", rest);
    char *save = NULL;
    int missing = 0;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        char candidate[2048], fixed[512];
        snprintf(candidate, sizeof(candidate), "%s/%s", built, part);
        struct stat st;
        if (!missing && stat(candidate, &st) && !find_casefold(built, part, fixed, sizeof(fixed)))
            snprintf(candidate, sizeof(candidate), "%s/%s", built, fixed);
        else if (!missing && stat(candidate, &st)) missing = 1;   // la suite n'existe pas : gardée telle quelle
        snprintf(built, sizeof(built), "%s", candidate);
    }
    snprintf(out, size, "%s", built);
}
// Polices de l'hôte : avec -freetype, vguimatsurface prend le fichier que
// fontconfig choisit (FC_FILE : /usr/share/fonts/..., sur iOS
// /System/Library/Fonts/... ou une police du jeu dans Documents) et le relit par
// ses propres API Windows, après l'avoir mis en minuscules avec des « \ »
// (« \system\library\fonts\core\... »). runtime/fonts.c note chaque chemin
// rendu ; un chemin hors du dossier du jeu qui en est un (casse ignorée) désigne
// ce fichier de l'hôte. Sans note : dossier du jeu, ou dossier de polices existant
// (casse corrigée ; sur iOS, le bac à sable peut refuser de lister /var/mobile).
static char *remembered_files[256];
static int remembered_count;
void win_remember_host_file(const char *path) {
    pthread_mutex_lock(&path_lock);
    int known = 0;
    for (int i = 0; i < remembered_count && !known; ++i) known = !strcmp(remembered_files[i], path);
    if (!known && remembered_count < 256) remembered_files[remembered_count++] = strdup(path);
    pthread_mutex_unlock(&path_lock);
}
static int host_font_file(const char *rest, char *out, size_t size) {
    char posix[2048];
    snprintf(posix, sizeof(posix), "%s", rest);
    for (char *q = posix; *q; ++q) if (*q == '\\') *q = '/';
    if (posix[0] != '/') return 0;
    int found_note = 0;
    pthread_mutex_lock(&path_lock);
    for (int i = 0; i < remembered_count && !found_note; ++i)
        if (!strcasecmp(remembered_files[i], posix)) { snprintf(out, size, "%s", remembered_files[i]); found_note = 1; }
    pthread_mutex_unlock(&path_lock);
    if (found_note) return 1;
    char found[2048];
    size_t game_len = strlen(game_dir);
    struct stat st;
    if (game_len > 1 && !strncasecmp(posix, game_dir, game_len) && posix[game_len] == '/')
        resolve_case(game_dir, posix + game_len + 1, found, sizeof(found));
    else if (strcasestr(posix, "fonts/")) resolve_case("", posix + 1, found, sizeof(found));
    else return 0;
    if (stat(found, &st) || !S_ISREG(st.st_mode)) return 0;
    snprintf(out, size, "%s", found);
    return 1;
}
int win_host_path(const char *windows_path, char *out, size_t size) {
    char full[2048];
    win_full_path(windows_path, full, sizeof(full));
    static int trace = -1;
    if (trace < 0) { const char *t = getenv("P2_WIN_TRACE_PATHS"); trace = t && *t ? 1 : 0; }
    if (trace && strcasestr(windows_path, getenv("P2_WIN_TRACE_PATHS"))) fprintf(stderr, "[win] path %s -> %s\n", windows_path, full);
    const char *root = WIN_ROOT;
    size_t root_len = strlen(root);
    char rest[2048];
    const char *base;
    if (!strncasecmp(full, root, root_len) && (full[root_len] == '\\' || !full[root_len])) {
        base = game_dir;
        snprintf(rest, sizeof(rest), "%s", full + root_len);
    } else if ((full[0] | 32) == 'c' && host_font_file(full + 2, out, size)) {
        return 0;
    } else {
        static char drive[1100];
        snprintf(drive, sizeof(drive), "%s/drive_%c", user_dir, full[0] | 32);
        mkdir(drive, 0755);
        base = drive;
        snprintf(rest, sizeof(rest), "%s", full + 2);
    }
    for (char *q = rest; *q; ++q) if (*q == '\\') *q = '/';
    char *trimmed = rest;
    while (*trimmed == '/') ++trimmed;
    if (!*trimmed) { snprintf(out, size, "%s", base); return 0; }
    char exact[2048];
    snprintf(exact, sizeof(exact), "%s/%s", base, trimmed);
    struct stat st;
    if (!stat(exact, &st)) { snprintf(out, size, "%s", exact); return 0; }
    resolve_case(base, trimmed, out, size);
    // bin/dxsupport.cfg... : absents du dossier du jeu (iOS : seuls portal, hl2 et
    // platform sont copiés), pris dans <prep>/bin (tools/gameprep.py, bin_data).
    if (base == game_dir && images_dir[0] && !strncasecmp(trimmed, "bin/", 4) && !strchr(trimmed + 4, '/')
        && stat(out, &st)) {
        char prepared[2048];
        snprintf(prepared, sizeof(prepared), "%s/bin", images_dir);
        char found[2048];
        resolve_case(prepared, trimmed + 4, found, sizeof(found));
        if (!stat(found, &st)) snprintf(out, size, "%s", found);
    }
    return 0;
}
void win_path_invalidate(void) {}
int win_set_current_directory(const char *windows_path) {
    char full[1024], host[2048];
    win_full_path(windows_path, full, sizeof(full));
    win_host_path(full, host, sizeof(host));
    struct stat st;
    if (stat(host, &st) || !S_ISDIR(st.st_mode)) return -1;
    pthread_mutex_lock(&path_lock);
    snprintf(current_dir, sizeof(current_dir), "%s", full);
    size_t n = strlen(current_dir);
    if (n > 3 && current_dir[n - 1] == '\\') current_dir[n - 1] = 0;
    pthread_mutex_unlock(&path_lock);
    fprintf(stderr, "[win] current directory: %s\n", current_dir);
    return 0;
}

// Modules préparés : C:\Portal\bin\X et C:\Portal\portal\bin\X (fichiers), et ces
// deux dossiers, existent même absents du disque.
static int module_in_dir(const char *name, int game_bin) {
    static const char *const game_modules[] = {"client.dll", "server.dll", "gamepadui.dll", NULL};
    for (size_t i = 0; i < rt_module_count; ++i) {
        if (strcasecmp(rt_modules[i].name, name)) continue;
        int is_game = 0;
        for (int k = 0; game_modules[k]; ++k) is_game |= !strcasecmp(name, game_modules[k]);
        return is_game == game_bin;
    }
    return 0;
}
static int virtual_dir(const char *host) {
    char a[1100], b[1100];
    snprintf(a, sizeof(a), "%s/bin", game_dir); snprintf(b, sizeof(b), "%s/portal/bin", game_dir);
    return !strcasecmp(host, a) || !strcasecmp(host, b);
}
int win_module_virtual_file(const char *host) {
    const char *slash = strrchr(host, '/');
    if (!slash) return 0;
    char dir[2048]; snprintf(dir, sizeof(dir), "%.*s", (int)(slash - host), host);
    char a[1100], b[1100];
    snprintf(a, sizeof(a), "%s/bin", game_dir); snprintf(b, sizeof(b), "%s/portal/bin", game_dir);
    if (!strcasecmp(dir, a)) return module_in_dir(slash + 1, 0);
    if (!strcasecmp(dir, b)) return module_in_dir(slash + 1, 1);
    return 0;
}

// ---- Attributs ---------------------------------------------------------------
#define FA_READONLY 0x1u
#define FA_HIDDEN 0x2u
#define FA_DIRECTORY 0x10u
#define FA_ARCHIVE 0x20u
#define FA_NORMAL 0x80u
#define INVALID_ATTRIBUTES 0xffffffffu
typedef struct { int exists, virtual_module; struct stat st; } Info;
static Info host_info(const char *host) {
    Info i = {0};
    if (!stat(host, &i.st)) { i.exists = 1; return i; }
    if (virtual_dir(host)) { i.exists = 1; i.st.st_mode = S_IFDIR | 0755; return i; }
    if (win_module_virtual_file(host)) { i.exists = 1; i.virtual_module = 1; i.st.st_mode = S_IFREG | 0644; i.st.st_size = 0x100000; }
    return i;
}
static uint32_t attributes(const Info *i, const char *name) {
    uint32_t a = S_ISDIR(i->st.st_mode) ? FA_DIRECTORY : FA_ARCHIVE;
    if (name && name[0] == '.' && strcmp(name, ".") && strcmp(name, "..")) a |= FA_HIDDEN;
    return a;
}
static void put_filetime(uint32_t address, uint64_t value) { W32(address, (uint32_t)value); W32(address + 4, (uint32_t)(value >> 32)); }
static uint64_t mtime(const struct stat *st) {
#ifdef __APPLE__
    return win_filetime_from_unix(st->st_mtimespec.tv_sec, st->st_mtimespec.tv_nsec);
#else
    return win_filetime_from_unix(st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
#endif
}
static int path_from_args(CPU *c, uint32_t address, int wide, char *windows, size_t wsize, char *host, size_t hsize) {
    if (!address) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); return -1; }
    if (wide) win_wide_to_utf8(address, windows, wsize);
    else snprintf(windows, wsize, "%s", (const char *)GPTR(address));
    return win_host_path(windows, host, hsize);
}
static void get_attributes(CPU *c, int wide) {
    char windows[1024], host[2048];
    if (path_from_args(c, ARG(0), wide, windows, sizeof(windows), host, sizeof(host))) RET(INVALID_ATTRIBUTES);
    Info i = host_info(host);
    if (!i.exists) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(INVALID_ATTRIBUTES); }
    const char *slash = strrchr(host, '/');
    RET(attributes(&i, slash ? slash + 1 : host));
}
static void k_GetFileAttributesA(CPU *c) { get_attributes(c, 0); }
static void k_GetFileAttributesW(CPU *c) { get_attributes(c, 1); }
static void k_GetFileAttributesExW(CPU *c) {
    char windows[1024], host[2048];
    if (path_from_args(c, ARG(0), 1, windows, sizeof(windows), host, sizeof(host))) RET(0);
    Info i = host_info(host);
    if (!i.exists) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(0); }
    uint32_t out = ARG(2);
    W32(out, attributes(&i, NULL));
    uint64_t t = mtime(&i.st);
    put_filetime(out + 4, t); put_filetime(out + 12, t); put_filetime(out + 20, t);
    W32(out + 28, (uint32_t)((uint64_t)i.st.st_size >> 32)); W32(out + 32, (uint32_t)i.st.st_size);
    RET(1);
}
static void k_SetFileAttributesW(CPU *c) { RET(1); }

// ---- Poignées de fichiers -----------------------------------------------------
typedef struct WinFind { char **names; size_t count, at; char dir[2048]; } WinFind;
static uint32_t std_handles[3];
uint32_t win_std_handle(int which) {
    if (!std_handles[which]) {
        WinObject *o;
        std_handles[which] = win_object_new(WIN_OBJ_CONSOLE, &o);
        o->fd = which == 0 ? 0 : which == 1 ? 1 : 2;
        o->console = 1;
        ++o->refs;   // jamais détruite
    }
    return std_handles[which];
}
void win_object_destroy(WinObject *o) {
    if (o->fd > 2 && !o->console) close(o->fd);
    if (o->mapping_fd > 2) close(o->mapping_fd);
    if (o->find) {
        WinFind *f = (WinFind *)o->find;
        for (size_t i = 0; i < f->count; ++i) free(f->names[i]);
        free(f->names); free(f);
    }
    free(o->path);
    free(o);
}
static WinObject *file_object(uint32_t handle) {
    WinObject *o = win_object(handle, WIN_OBJ_FREE);
    return o && (o->type == WIN_OBJ_FILE || o->type == WIN_OBJ_CONSOLE) ? o : NULL;
}
static void create_file(CPU *c, int wide) {
    char windows[1024], host[2048];
    uint32_t access = ARG(1), disposition = ARG(4), flags = ARG(5);
    if (path_from_args(c, ARG(0), wide, windows, sizeof(windows), host, sizeof(host))) RET(WIN_INVALID_HANDLE);
    if (!strcasecmp(windows, "CONOUT$") || !strcasecmp(windows, "CON")) RET(win_std_handle(1));
    if (!strcasecmp(windows, "CONIN$")) RET(win_std_handle(0));
    if (!strncmp(windows, "\\\\.\\", 4)) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(WIN_INVALID_HANDLE); }
    int write = (access & 0x40000000u) || (access & 0x10000000u) || (access & 2);
    int read = (access & 0x80000000u) || (access & 0x10000000u) || (access & 1) || !write;
    int mode = read && write ? O_RDWR : write ? O_WRONLY : O_RDONLY;
    struct stat st;
    int exists = !stat(host, &st);
    if (!exists && win_module_virtual_file(host)) {
        // Module préparé absent du disque : fichier vide (son code est déjà traduit).
        WinObject *o; uint32_t h = win_object_new(WIN_OBJ_FILE, &o);
        o->fd = open("/dev/null", O_RDONLY); o->path = strdup(host);
        RET(h);
    }
    if (exists && S_ISDIR(st.st_mode)) {
        if (!(flags & 0x02000000u)) { win_set_error(c, WIN_ERROR_ACCESS_DENIED); RET(WIN_INVALID_HANDLE); }   // FILE_FLAG_BACKUP_SEMANTICS
        WinObject *o; uint32_t h = win_object_new(WIN_OBJ_FILE, &o);
        o->fd = open(host, O_RDONLY | O_DIRECTORY); o->path = strdup(host);
        RET(h);
    }
    int oflags = mode;
    switch (disposition) {
    case 1: if (exists) { win_set_error(c, WIN_ERROR_FILE_EXISTS); RET(WIN_INVALID_HANDLE); } oflags |= O_CREAT | O_EXCL; break;   // CREATE_NEW
    case 2: oflags |= O_CREAT | O_TRUNC; break;          // CREATE_ALWAYS
    case 3: if (!exists) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(WIN_INVALID_HANDLE); } break;   // OPEN_EXISTING
    case 4: oflags |= O_CREAT; break;                    // OPEN_ALWAYS
    case 5: if (!exists) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(WIN_INVALID_HANDLE); } oflags |= O_TRUNC; break;
    default: win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(WIN_INVALID_HANDLE);
    }
    if ((oflags & O_ACCMODE) == O_RDONLY && (oflags & (O_CREAT | O_TRUNC))) oflags = (oflags & ~O_ACCMODE) | O_RDWR;
    int fd = open(host, oflags, 0644);
    if (fd < 0) {
        int error = errno;
        win_set_error(c, error == ENOENT ? WIN_ERROR_PATH_NOT_FOUND : win_error_from_errno(error));
        RET(WIN_INVALID_HANDLE);
    }
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_FILE, &o);
    if (!h) { close(fd); win_set_error(c, WIN_ERROR_TOO_MANY_OPEN_FILES); RET(WIN_INVALID_HANDLE); }
    o->fd = fd; o->path = strdup(host);
    win_set_error(c, exists && (disposition == 2 || disposition == 4) ? WIN_ERROR_ALREADY_EXISTS : WIN_ERROR_SUCCESS);
    RET(h);
}
static void k_CreateFileA(CPU *c) { create_file(c, 0); }
static void k_CreateFileW(CPU *c) { create_file(c, 1); }
static void complete_overlapped(uint32_t overlapped, uint32_t bytes) {
    W32(overlapped, 0); W32(overlapped + 4, bytes);   // Internal (STATUS_SUCCESS), InternalHigh
    uint32_t event = R32(overlapped + 16);
    WinObject *o = event ? win_object(event, WIN_OBJ_EVENT) : NULL;
    if (o) { pthread_mutex_lock(&win_objects_lock); o->signaled = 1; win_objects_changed(); pthread_mutex_unlock(&win_objects_lock); }
}
static void k_ReadFile(CPU *c) {
    WinObject *o = file_object(ARG(0));
    uint32_t buffer = ARG(1), size = ARG(2), out = ARG(3), overlapped = ARG(4);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    if (out) W32(out, 0);
    if (o->console && o->fd == 0) RET(1);   // pas d'entrée console
    void *host = size ? rt_write_span(c, buffer, size) : NULL;
    ssize_t n;
    if (overlapped) {
        off_t at = (off_t)R32(overlapped + 8) | ((off_t)R32(overlapped + 12) << 32);
        n = RT_BLOCKING(pread(o->fd, host, size, at));
    } else n = RT_BLOCKING(read(o->fd, host, size));
    if (n < 0) { win_set_error(c, win_error_from_errno(errno)); RET(0); }
    if (out) W32(out, (uint32_t)n);
    if (overlapped) {
        complete_overlapped(overlapped, (uint32_t)n);
        if (!n && size) { win_set_error(c, WIN_ERROR_HANDLE_EOF); RET(0); }
    }
    RET(1);
}
static void k_WriteFile(CPU *c) {
    WinObject *o = file_object(ARG(0));
    uint32_t buffer = ARG(1), size = ARG(2), out = ARG(3), overlapped = ARG(4);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    const void *host = size ? rt_span(c, buffer, size) : NULL;
    ssize_t n;
    if (o->console) n = write(o->fd == 1 ? 2 : o->fd, host, size);   // stdout de jeu -> journal
    else if (overlapped) {
        off_t at = (off_t)R32(overlapped + 8) | ((off_t)R32(overlapped + 12) << 32);
        n = RT_BLOCKING(pwrite(o->fd, host, size, at));
    } else n = RT_BLOCKING(write(o->fd, host, size));
    if (n < 0) { win_set_error(c, win_error_from_errno(errno)); RET(0); }
    if (out) W32(out, (uint32_t)n);
    if (overlapped) complete_overlapped(overlapped, (uint32_t)n);
    RET(1);
}
static void k_GetOverlappedResult(CPU *c) {
    uint32_t overlapped = ARG(1);
    if (ARG(2)) W32(ARG(2), R32(overlapped + 4));
    RET(1);
}
static int seek(CPU *c, WinObject *o, int64_t distance, uint32_t method, int64_t *result) {
    int whence = method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : method == 2 ? SEEK_END : -1;
    if (whence < 0) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); return -1; }
    off_t at = lseek(o->fd, (off_t)distance, whence);
    if (at < 0) { win_set_error(c, errno == EINVAL ? 131 : win_error_from_errno(errno)); return -1; }   // ERROR_NEGATIVE_SEEK
    *result = at;
    return 0;
}
static void k_SetFilePointer(CPU *c) {
    WinObject *o = file_object(ARG(0));
    uint32_t high_address = ARG(2);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0xffffffffu); }
    int64_t distance = high_address ? (int64_t)(((uint64_t)R32(high_address) << 32) | ARG(1)) : (int64_t)(int32_t)ARG(1), result;
    if (seek(c, o, distance, ARG(3), &result)) RET(0xffffffffu);
    if (high_address) W32(high_address, (uint32_t)((uint64_t)result >> 32));
    win_set_error(c, WIN_ERROR_SUCCESS);
    RET((uint32_t)result);
}
static void k_SetFilePointerEx(CPU *c) {
    WinObject *o = file_object(ARG(0));
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    int64_t distance = (int64_t)(((uint64_t)ARG(2) << 32) | ARG(1)), result;
    if (seek(c, o, distance, ARG(4), &result)) RET(0);
    if (ARG(3)) { W32(ARG(3), (uint32_t)result); W32(ARG(3) + 4, (uint32_t)((uint64_t)result >> 32)); }
    RET(1);
}
static int file_stat(WinObject *o, struct stat *st) { return fstat(o->fd, st); }
static void k_GetFileSize(CPU *c) {
    WinObject *o = file_object(ARG(0)); struct stat st;
    if (!o || file_stat(o, &st)) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0xffffffffu); }
    if (ARG(1)) W32(ARG(1), (uint32_t)((uint64_t)st.st_size >> 32));
    win_set_error(c, WIN_ERROR_SUCCESS);
    RET((uint32_t)st.st_size);
}
static void k_GetFileSizeEx(CPU *c) {
    WinObject *o = file_object(ARG(0)); struct stat st;
    if (!o || file_stat(o, &st)) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    W32(ARG(1), (uint32_t)st.st_size); W32(ARG(1) + 4, (uint32_t)((uint64_t)st.st_size >> 32));
    RET(1);
}
static void k_GetFileType(CPU *c) {
    WinObject *o = file_object(ARG(0));
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    RET(o->console ? 2 : 1);   // FILE_TYPE_CHAR / FILE_TYPE_DISK
}
static void k_GetFileInformationByHandle(CPU *c) {
    WinObject *o = file_object(ARG(0)); struct stat st;
    if (!o || file_stat(o, &st)) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    uint32_t out = ARG(1);
    W32(out, S_ISDIR(st.st_mode) ? FA_DIRECTORY : FA_ARCHIVE);
    uint64_t t = mtime(&st);
    put_filetime(out + 4, t); put_filetime(out + 12, t); put_filetime(out + 20, t);
    W32(out + 28, (uint32_t)st.st_dev);
    W32(out + 32, (uint32_t)((uint64_t)st.st_size >> 32)); W32(out + 36, (uint32_t)st.st_size);
    W32(out + 40, (uint32_t)st.st_nlink);
    W32(out + 44, (uint32_t)((uint64_t)st.st_ino >> 32)); W32(out + 48, (uint32_t)st.st_ino);
    RET(1);
}
static void k_FlushFileBuffers(CPU *c) { RET(file_object(ARG(0)) != NULL); }
static void k_SetEndOfFile(CPU *c) {
    WinObject *o = file_object(ARG(0));
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    off_t at = lseek(o->fd, 0, SEEK_CUR);
    RET(at >= 0 && !ftruncate(o->fd, at));
}
static void k_SetFileTime(CPU *c) { RET(1); }
static void k_GetStdHandle(CPU *c) {
    int32_t which = (int32_t)ARG(0);
    RET(which == -10 ? win_std_handle(0) : which == -11 ? win_std_handle(1) : which == -12 ? win_std_handle(2) : WIN_INVALID_HANDLE);
}
static void k_SetStdHandle(CPU *c) { RET(1); }

// ---- Recherche --------------------------------------------------------------
static int wildcard(const char *pattern, const char *name) {
    if (!strcmp(pattern, "*") || !strcmp(pattern, "*.*")) return 1;
    for (;;) {
        if (!*pattern) return !*name;
        if (*pattern == '*') {
            while (*pattern == '*') ++pattern;
            if (!*pattern) return 1;
            for (const char *n = name; *n; ++n) if (wildcard(pattern, n)) return 1;
            // « *. » à la fin correspond aussi à un nom sans extension.
            return !strcmp(pattern, ".") && !strchr(name, '.');
        }
        if (!*name) return !strcmp(pattern, ".*") || !strcmp(pattern, ".");
        if (*pattern != '?' && (*pattern | 32) != (*name | 32) && *pattern != *name) return 0;
        ++pattern; ++name;
    }
}
static void add_name(WinFind *f, const char *name) {
    for (size_t i = 0; i < f->count; ++i) if (!strcasecmp(f->names[i], name)) return;
    char **grown = realloc(f->names, (f->count + 1) * sizeof(*grown));
    if (!grown) return;
    f->names = grown; f->names[f->count++] = strdup(name);
}
static int fill_find_data(WinFind *f, uint32_t out, int wide) {
    while (f->at < f->count) {
        const char *name = f->names[f->at++];
        char path[4096]; snprintf(path, sizeof(path), "%s/%s", f->dir, name);
        Info i = host_info(path);
        if (!i.exists && strcmp(name, ".") && strcmp(name, "..")) continue;
        if (!i.exists) { i.exists = 1; i.st.st_mode = S_IFDIR; }
        memset(GPTR(out), 0, wide ? 592 : 320);
        W32(out, attributes(&i, name));
        uint64_t t = mtime(&i.st);
        put_filetime(out + 4, t); put_filetime(out + 12, t); put_filetime(out + 20, t);
        W32(out + 28, (uint32_t)((uint64_t)i.st.st_size >> 32)); W32(out + 32, (uint32_t)i.st.st_size);
        if (wide) win_utf8_to_wide(name, out + 44, 260);
        else snprintf((char *)GPTR(out + 44), 260, "%s", name);
        return 1;
    }
    return 0;
}
static void find_first(CPU *c, uint32_t pattern_address, uint32_t out, int wide) {
    char windows[1024], full[1024], host[2048];
    if (!pattern_address) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(WIN_INVALID_HANDLE); }
    if (wide) win_wide_to_utf8(pattern_address, windows, sizeof(windows));
    else snprintf(windows, sizeof(windows), "%s", (const char *)GPTR(pattern_address));
    win_full_path(windows, full, sizeof(full));
    char *slash = strrchr(full, '\\');
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s", slash ? slash + 1 : full);
    if (slash) *slash = 0;
    if (strlen(full) == 2) strcat(full, "\\");
    win_host_path(full, host, sizeof(host));
    WinFind *f = calloc(1, sizeof(*f));
    snprintf(f->dir, sizeof(f->dir), "%s", host);
    int has_wildcard = strpbrk(pattern, "*?") != NULL;
    if (!has_wildcard) {
        char path[4096]; snprintf(path, sizeof(path), "%s/%s", host, pattern);
        char fixed[4096]; win_host_path(windows, fixed, sizeof(fixed));
        const char *name = strrchr(fixed, '/');
        if (host_info(fixed).exists) add_name(f, name ? name + 1 : pattern);
    } else {
        DIR *d = opendir(host);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) if (wildcard(pattern, e->d_name)) add_name(f, e->d_name);
            closedir(d);
        }
        // Modules préparés de bin\ et portal\bin\ (absents du disque sur l'iPhone).
        char a[1100], b[1100];
        snprintf(a, sizeof(a), "%s/bin", game_dir); snprintf(b, sizeof(b), "%s/portal/bin", game_dir);
        int game_bin = !strcasecmp(host, b);
        if (game_bin || !strcasecmp(host, a))
            for (size_t i = 0; i < rt_module_count; ++i)
                if (module_in_dir(rt_modules[i].name, game_bin) && wildcard(pattern, rt_modules[i].name)) add_name(f, rt_modules[i].name);
    }
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_FIND, &o);
    o->find = (struct WinFind *)f;
    if (!fill_find_data(f, out, wide)) { win_object_close(h); win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(WIN_INVALID_HANDLE); }
    RET(h);
}
static void k_FindFirstFileA(CPU *c) { find_first(c, ARG(0), ARG(1), 0); }
static void k_FindFirstFileExW(CPU *c) { find_first(c, ARG(0), ARG(2), 1); }   // niveau d'info et filtres ignorés
static void k_FindNextFileA(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_FIND);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    if (!fill_find_data((WinFind *)o->find, ARG(1), 0)) { win_set_error(c, WIN_ERROR_NO_MORE_FILES); RET(0); }
    RET(1);
}
static void k_FindNextFileW(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_FIND);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    if (!fill_find_data((WinFind *)o->find, ARG(1), 1)) { win_set_error(c, WIN_ERROR_NO_MORE_FILES); RET(0); }
    RET(1);
}
static void k_FindClose(CPU *c) {
    if (!win_object(ARG(0), WIN_OBJ_FIND)) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    win_object_close(ARG(0));
    RET(1);
}

// ---- Dossiers, suppression, copie ---------------------------------------------
static void create_directory(CPU *c, int wide) {
    char windows[1024], host[2048];
    if (path_from_args(c, ARG(0), wide, windows, sizeof(windows), host, sizeof(host))) RET(0);
    if (mkdir(host, 0755)) { win_set_error(c, errno == EEXIST ? WIN_ERROR_ALREADY_EXISTS : win_error_from_errno(errno)); RET(0); }
    RET(1);
}
static void k_CreateDirectoryA(CPU *c) { create_directory(c, 0); }
static void k_CreateDirectoryW(CPU *c) { create_directory(c, 1); }
static void delete_file(CPU *c, int wide) {
    char windows[1024], host[2048];
    if (path_from_args(c, ARG(0), wide, windows, sizeof(windows), host, sizeof(host))) RET(0);
    if (unlink(host)) { win_set_error(c, win_error_from_errno(errno)); RET(0); }
    RET(1);
}
static void k_DeleteFileA(CPU *c) { delete_file(c, 0); }
static void k_DeleteFileW(CPU *c) { delete_file(c, 1); }
static void k_MoveFileExW(CPU *c) {
    char w1[1024], w2[1024], h1[2048], h2[2048];
    if (path_from_args(c, ARG(0), 1, w1, sizeof(w1), h1, sizeof(h1)) || path_from_args(c, ARG(1), 1, w2, sizeof(w2), h2, sizeof(h2))) RET(0);
    if (!(ARG(2) & 1) && !access(h2, F_OK)) { win_set_error(c, WIN_ERROR_ALREADY_EXISTS); RET(0); }   // MOVEFILE_REPLACE_EXISTING
    if (rename(h1, h2)) { win_set_error(c, win_error_from_errno(errno)); RET(0); }
    RET(1);
}
static void k_CopyFileA(CPU *c) {
    char w1[1024], w2[1024], h1[2048], h2[2048];
    if (path_from_args(c, ARG(0), 0, w1, sizeof(w1), h1, sizeof(h1)) || path_from_args(c, ARG(1), 0, w2, sizeof(w2), h2, sizeof(h2))) RET(0);
    if (ARG(2) && !access(h2, F_OK)) { win_set_error(c, WIN_ERROR_FILE_EXISTS); RET(0); }
    int in = open(h1, O_RDONLY), out = in >= 0 ? open(h2, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
    char buffer[65536]; ssize_t n; int ok = in >= 0 && out >= 0;
    while (ok && (n = read(in, buffer, sizeof(buffer))) > 0) ok = write(out, buffer, (size_t)n) == n;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (!ok) win_set_error(c, WIN_ERROR_ACCESS_DENIED);
    RET(ok);
}
static void full_path(CPU *c, int wide) {
    char windows[1024], full[1024];
    uint32_t size = ARG(1), buffer = ARG(2), part = ARG(3);
    if (!ARG(0)) { win_set_error(c, WIN_ERROR_INVALID_PARAMETER); RET(0); }
    if (wide) win_wide_to_utf8(ARG(0), windows, sizeof(windows));
    else snprintf(windows, sizeof(windows), "%s", (const char *)GPTR(ARG(0)));
    win_full_path(windows, full, sizeof(full));
    if (getenv("P2_WIN_TRACE_PATHS")) fprintf(stderr, "[win] GetFullPathName(%s) -> %s\n", windows, full);
    size_t n = strlen(full);
    if (n + 1 > size) RET(n + 1);
    const char *last = strrchr(full, '\\');
    if (wide) win_utf8_to_wide(full, buffer, size);
    else memcpy(GPTR(buffer), full, n + 1);
    if (part) W32(part, last && last[1] ? buffer + (uint32_t)(last + 1 - full) * (wide ? 2 : 1) : 0);
    RET(n);
}
static void k_GetFullPathNameA(CPU *c) { full_path(c, 0); }
static void k_GetFullPathNameW(CPU *c) { full_path(c, 1); }
static void copy_path_a(CPU *c) {   // GetLongPathNameA / GetShortPathNameA : chemin inchangé
    const char *in = (const char *)GPTR(ARG(0));
    uint32_t out = ARG(1), size = ARG(2);
    size_t n = strlen(in);
    if (n + 1 > size) RET(n + 1);
    memmove(GPTR(out), in, n + 1);
    RET(n);
}
static void k_GetLongPathNameA(CPU *c) { copy_path_a(c); }
static void k_GetShortPathNameA(CPU *c) { copy_path_a(c); }
static void k_GetCurrentDirectoryA(CPU *c) {
    uint32_t size = ARG(0), out = ARG(1);
    size_t n = strlen(current_dir);
    if (n + 1 > size) RET(n + 1);
    memcpy(GPTR(out), current_dir, n + 1);
    RET(n);
}
static void k_GetCurrentDirectoryW(CPU *c) {
    uint32_t size = ARG(0), out = ARG(1);
    size_t n = strlen(current_dir);
    if (n + 1 > size) RET(n + 1);
    RET(win_utf8_to_wide(current_dir, out, size));
}
static void k_SetCurrentDirectoryA(CPU *c) {
    if (!ARG(0) || win_set_current_directory((const char *)GPTR(ARG(0)))) { win_set_error(c, WIN_ERROR_PATH_NOT_FOUND); RET(0); }
    RET(1);
}
static void fixed_path(CPU *c, const char *value, uint32_t out, uint32_t size) {
    size_t n = strlen(value);
    if (n + 1 > size) RET(n + 1);
    memcpy(GPTR(out), value, n + 1);
    RET(n);
}
static void k_GetTempPathA(CPU *c) {
    char host[2048]; win_host_path(WIN_ROOT "\\temp", host, sizeof(host)); mkdir(host, 0755);
    fixed_path(c, WIN_ROOT "\\temp\\", ARG(1), ARG(0));
}
static void k_GetWindowsDirectoryA(CPU *c) { fixed_path(c, "C:\\Windows", ARG(0), ARG(1)); }
static void k_GetSystemDirectoryA(CPU *c) { fixed_path(c, "C:\\Windows\\System32", ARG(0), ARG(1)); }
static void k_GetDiskFreeSpaceA(CPU *c) {
    struct statvfs v; uint32_t free_clusters = 0x100000, total = 0x200000;
    if (!statvfs(game_dir, &v)) { uint64_t f = (uint64_t)v.f_bavail * v.f_frsize / 4096; free_clusters = f > 0xffffffffu ? 0xffffffffu : (uint32_t)f; }
    if (ARG(1)) W32(ARG(1), 8); if (ARG(2)) W32(ARG(2), 512);
    if (ARG(3)) W32(ARG(3), free_clusters); if (ARG(4)) W32(ARG(4), total > free_clusters ? total : free_clusters);
    RET(1);
}
static void k_GetDiskFreeSpaceExA(CPU *c) {
    struct statvfs v; uint64_t free_bytes = 16ull << 30, total = 64ull << 30;
    if (!statvfs(game_dir, &v)) { free_bytes = (uint64_t)v.f_bavail * v.f_frsize; total = (uint64_t)v.f_blocks * v.f_frsize; }
    for (int i = 1; i <= 3; ++i) if (ARG(i)) { uint64_t value = i == 2 ? total : free_bytes; W32(ARG(i), (uint32_t)value); W32(ARG(i) + 4, (uint32_t)(value >> 32)); }
    RET(1);
}
static void k_GetDriveTypeW(CPU *c) { RET(3); }   // DRIVE_FIXED
static void k_GetLogicalDriveStringsA(CPU *c) {
    if (ARG(0) < 5) RET(5);
    memcpy(GPTR(ARG(1)), "C:\\\0\0", 5);
    RET(4);
}

// ---- Projections de fichiers ----------------------------------------------------
typedef struct View { uint32_t address, size; struct View *next; } View;
static View *views;
static void k_CreateFileMappingA(CPU *c) {
    uint32_t file = ARG(0), size = ARG(4);
    WinObject *source = file != WIN_INVALID_HANDLE ? file_object(file) : NULL;
    if (file != WIN_INVALID_HANDLE && !source) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    WinObject *o; uint32_t h = win_object_new(WIN_OBJ_MAPPING, &o);
    if (!h) RET(0);
    o->mapping_fd = source ? dup(source->fd) : -1;
    if (source && !size) { struct stat st; if (!fstat(source->fd, &st)) size = (uint32_t)st.st_size; }
    o->mapping_size = size;
    win_set_error(c, WIN_ERROR_SUCCESS);
    RET(h);
}
static void k_OpenFileMappingW(CPU *c) { win_set_error(c, WIN_ERROR_FILE_NOT_FOUND); RET(0); }
static void k_MapViewOfFile(CPU *c) {
    WinObject *o = win_object(ARG(0), WIN_OBJ_MAPPING);
    if (!o) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
    uint64_t offset = ((uint64_t)ARG(2) << 32) | ARG(3);
    uint32_t size = ARG(4) ? ARG(4) : (uint32_t)(o->mapping_size - offset);
    // Copie privée (le jeu lit ses fichiers projetés ; aucune écriture n'est renvoyée).
    uint32_t address = rt_mmap(c, 0, size ? size : 1, 3, 0x22, -1, 0);
    if (address == UINT32_MAX) { win_set_error(c, WIN_ERROR_NOT_ENOUGH_MEMORY); RET(0); }
    if (o->mapping_fd >= 0 && size) { ssize_t n = pread(o->mapping_fd, GPTR(address), size, (off_t)offset); (void)n; }
    View *v = malloc(sizeof(*v));
    v->address = address; v->size = size ? size : 1; v->next = views; views = v;
    RET(address);
}
static void k_UnmapViewOfFile(CPU *c) {
    View **link = &views;
    while (*link && (*link)->address != ARG(0)) link = &(*link)->next;
    if (!*link) RET(0);
    View *v = *link; *link = v->next;
    rt_munmap(v->address, v->size);
    free(v);
    RET(1);
}
static void k_CreatePipe(CPU *c) { win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(0); }
static void k_PeekNamedPipe(CPU *c) { win_set_error(c, WIN_ERROR_BROKEN_PIPE); RET(0); }
static void k_DeviceIoControl(CPU *c) { win_set_error(c, WIN_ERROR_NOT_SUPPORTED); RET(0); }

// ---- Console -----------------------------------------------------------------
static void k_GetConsoleMode(CPU *c) { win_set_error(c, WIN_ERROR_INVALID_HANDLE); RET(0); }
static void k_GetConsoleCP(CPU *c) { RET(1252); }
static void k_AllocConsole(CPU *c) { RET(0); }
static void k_SetConsoleCtrlHandler(CPU *c) { RET(1); }
static void k_WriteConsoleA(CPU *c) {
    ssize_t n = write(2, GPTR(ARG(1)), ARG(2)); (void)n;
    if (ARG(3)) W32(ARG(3), ARG(2));
    RET(1);
}
static void k_WriteConsoleW(CPU *c) {
    char text[4096]; win_wide_n_to_utf8(ARG(1), ARG(2), text, sizeof(text));
    ssize_t n = write(2, text, strlen(text)); (void)n;
    if (ARG(3)) W32(ARG(3), ARG(2));
    RET(1);
}
static void k_ReadConsoleInputA(CPU *c) { if (ARG(3)) W32(ARG(3), 0); RET(0); }
static void k_ReadConsoleW(CPU *c) { if (ARG(3)) W32(ARG(3), 0); RET(0); }
static void k_GetNumberOfConsoleInputEvents(CPU *c) { if (ARG(1)) W32(ARG(1), 0); RET(0); }

static const WinApi file_apis[] = {
    {"kernel32!CreateFileA", k_CreateFileA, 7}, {"kernel32!CreateFileW", k_CreateFileW, 7},
    {"kernel32!ReadFile", k_ReadFile, 5}, {"kernel32!WriteFile", k_WriteFile, 5},
    {"kernel32!GetOverlappedResult", k_GetOverlappedResult, 4},
    {"kernel32!SetFilePointer", k_SetFilePointer, 4}, {"kernel32!SetFilePointerEx", k_SetFilePointerEx, 5},
    {"kernel32!GetFileSize", k_GetFileSize, 2}, {"kernel32!GetFileSizeEx", k_GetFileSizeEx, 2},
    {"kernel32!GetFileType", k_GetFileType, 1}, {"kernel32!GetFileInformationByHandle", k_GetFileInformationByHandle, 2},
    {"kernel32!FlushFileBuffers", k_FlushFileBuffers, 1}, {"kernel32!SetEndOfFile", k_SetEndOfFile, 1},
    {"kernel32!SetFileTime", k_SetFileTime, 4},
    {"kernel32!GetStdHandle", k_GetStdHandle, 1}, {"kernel32!SetStdHandle", k_SetStdHandle, 2},
    {"kernel32!GetFileAttributesA", k_GetFileAttributesA, 1}, {"kernel32!GetFileAttributesW", k_GetFileAttributesW, 1},
    {"kernel32!GetFileAttributesExW", k_GetFileAttributesExW, 3}, {"kernel32!SetFileAttributesW", k_SetFileAttributesW, 2},
    {"kernel32!FindFirstFileA", k_FindFirstFileA, 2}, {"kernel32!FindFirstFileExW", k_FindFirstFileExW, 6},
    {"kernel32!FindNextFileA", k_FindNextFileA, 2}, {"kernel32!FindNextFileW", k_FindNextFileW, 2},
    {"kernel32!FindClose", k_FindClose, 1},
    {"kernel32!CreateDirectoryA", k_CreateDirectoryA, 2}, {"kernel32!CreateDirectoryW", k_CreateDirectoryW, 2},
    {"kernel32!DeleteFileA", k_DeleteFileA, 1}, {"kernel32!DeleteFileW", k_DeleteFileW, 1},
    {"kernel32!MoveFileExW", k_MoveFileExW, 3}, {"kernel32!CopyFileA", k_CopyFileA, 3},
    {"kernel32!GetFullPathNameA", k_GetFullPathNameA, 4}, {"kernel32!GetFullPathNameW", k_GetFullPathNameW, 4},
    {"kernel32!GetLongPathNameA", k_GetLongPathNameA, 3}, {"kernel32!GetShortPathNameA", k_GetShortPathNameA, 3},
    {"kernel32!GetCurrentDirectoryA", k_GetCurrentDirectoryA, 2}, {"kernel32!GetCurrentDirectoryW", k_GetCurrentDirectoryW, 2},
    {"kernel32!SetCurrentDirectoryA", k_SetCurrentDirectoryA, 1},
    {"kernel32!GetTempPathA", k_GetTempPathA, 2}, {"kernel32!GetWindowsDirectoryA", k_GetWindowsDirectoryA, 2},
    {"kernel32!GetSystemDirectoryA", k_GetSystemDirectoryA, 2},
    {"kernel32!GetDiskFreeSpaceA", k_GetDiskFreeSpaceA, 5}, {"kernel32!GetDiskFreeSpaceExA", k_GetDiskFreeSpaceExA, 4},
    {"kernel32!GetDriveTypeW", k_GetDriveTypeW, 1}, {"kernel32!GetLogicalDriveStringsA", k_GetLogicalDriveStringsA, 2},
    {"kernel32!CreateFileMappingA", k_CreateFileMappingA, 6}, {"kernel32!OpenFileMappingW", k_OpenFileMappingW, 3},
    {"kernel32!MapViewOfFile", k_MapViewOfFile, 5}, {"kernel32!UnmapViewOfFile", k_UnmapViewOfFile, 1},
    {"kernel32!CreatePipe", k_CreatePipe, 4}, {"kernel32!PeekNamedPipe", k_PeekNamedPipe, 6},
    {"kernel32!DeviceIoControl", k_DeviceIoControl, 8},
    {"kernel32!GetConsoleMode", k_GetConsoleMode, 2}, {"kernel32!GetConsoleCP", k_GetConsoleCP, 0},
    {"kernel32!GetConsoleOutputCP", k_GetConsoleCP, 0}, {"kernel32!AllocConsole", k_AllocConsole, 0},
    {"kernel32!SetConsoleCtrlHandler", k_SetConsoleCtrlHandler, 2},
    {"kernel32!WriteConsoleA", k_WriteConsoleA, 5}, {"kernel32!WriteConsoleW", k_WriteConsoleW, 5},
    {"kernel32!ReadConsoleInputA", k_ReadConsoleInputA, 4}, {"kernel32!ReadConsoleW", k_ReadConsoleW, 5},
    {"kernel32!GetNumberOfConsoleInputEvents", k_GetNumberOfConsoleInputEvents, 2},
};
WIN_TABLE(file_apis)
