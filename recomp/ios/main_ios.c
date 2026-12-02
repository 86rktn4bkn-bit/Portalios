// Point d'entrée iOS : SDL2 (libSDL2main) démarre UIKit puis appelle ce main
// sur le thread principal. Il prépare l'environnement et appelle le main du
// runtime (src/main.c, compilé avec -Dmain=p2_main).
//
// Arguments : ceux du lancement (simctl launch … -- arguments), sinon le
// fichier launch.args du paquet (un argument par ligne, # pour commenter),
// complété par Documents/launch.args s'il existe.
// --user-dir, --images, --game-dir et --linux-root manquants : dossiers
// <jeu>-userdata (portal2-userdata, hl2-userdata), prep, game et linux de
// Documents (s'ils existent). Le jeu vient de l'Info.plist (runtime/ios/game_ios.c).
#include <SDL_main.h>
#include <SDL_messagebox.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <limits.h>
#include <strings.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "game_ios.h"
#include "metal_ios.h"
#include "scene_ios.h"
#include "settings.h"

int p2_main(int argc, char **argv);

static char *arguments[256];
static int count;
static void push(const char *value) { if (count < 255) arguments[count++] = strdup(value); }

static void read_launch_file(const char *bundle) {
    char path[PATH_MAX], line[PATH_MAX];
    snprintf(path, sizeof(path), "%s/launch.args", bundle);
    FILE *file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && line[0] != '#') push(line);
    }
    fclose(file);
}

// Données du jeu copiées dans Documents (game, prep, linux : ~11,5 Go) :
// exclues de la sauvegarde iCloud/iTunes, qui les recopierait à chaque
// sauvegarde du téléphone alors qu'elles viennent du Mac. Les sauvegardes du
// joueur (<jeu>-userdata) restent sauvegardées. Attribut posé sur le dossier
// (il vaut pour son contenu), seulement s'il manque : coût d'un stat par dossier.
// Portalios : les données copiées par iTunes ou l'app Apple-Geräte peuvent être
// rangées un niveau plus bas (Documents/Portal/portal, Documents/game/portal...)
// ou avec une autre casse. Cherche un dossier qui contient <mod>/gameinfo.txt
// (Documents puis ses sous-dossiers, deux niveaux) ; 1 si trouvé, dans out.
static int has_mod(const char *dir, const char *mod) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d))) {
        if (strcasecmp(e->d_name, mod)) continue;
        char sub[PATH_MAX]; struct stat st;
        snprintf(sub, sizeof(sub), "%s/%s", dir, e->d_name);
        DIR *m = opendir(sub);
        struct dirent *f;
        while (m && !found && (f = readdir(m))) {
            char info[PATH_MAX];
            snprintf(info, sizeof(info), "%s/%s", sub, f->d_name);
            found = !strcasecmp(f->d_name, "gameinfo.txt") && !stat(info, &st) && S_ISREG(st.st_mode);
        }
        if (m) closedir(m);
    }
    closedir(d);
    return found;
}
static int find_game_dir(const char *documents, const char *mod, char *out, size_t size, int depth) {
    if (has_mod(documents, mod)) { snprintf(out, size, "%s", documents); return 1; }
    if (!depth) return 0;
    DIR *d = opendir(documents);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char sub[PATH_MAX]; struct stat st;
        snprintf(sub, sizeof(sub), "%s/%s", documents, e->d_name);
        if (!stat(sub, &st) && S_ISDIR(st.st_mode)) found = find_game_dir(sub, mod, out, size, depth - 1);
    }
    closedir(d);
    return found;
}
// Pour le journal quand rien n'est trouvé : ce qu'il y a vraiment dans Documents.
static void list_documents(const char *documents) {
    DIR *d = opendir(documents);
    if (!d) { fprintf(stderr, "[ios] Documents illisible\n"); return; }
    struct dirent *e;
    fprintf(stderr, "[ios] contenu de Documents :\n");
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char sub[PATH_MAX]; struct stat st;
        snprintf(sub, sizeof(sub), "%s/%s", documents, e->d_name);
        if (stat(sub, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            int n = 0; DIR *s2 = opendir(sub); struct dirent *f;
            while (s2 && (f = readdir(s2))) n += f->d_name[0] != '.';
            if (s2) closedir(s2);
            fprintf(stderr, "[ios]   %s/ (%d entrées)\n", e->d_name, n);
        } else {
            fprintf(stderr, "[ios]   %s (%lld octets)\n", e->d_name, (long long)st.st_size);
        }
    }
    closedir(d);
}

static void exclude_from_backup(const char *documents) {
    static const char *const folders[] = {"game", "prep", "linux"};
    char done[64] = "", already[64] = "";
    for (size_t i = 0; i < sizeof(folders) / sizeof(*folders); ++i) {
        char path[PATH_MAX]; struct stat st;
        snprintf(path, sizeof(path), "%s/%s", documents, folders[i]);
        if (stat(path, &st) || !S_ISDIR(st.st_mode)) continue;
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), true);
        if (!url) continue;
        CFTypeRef value = NULL;
        int excluded = CFURLCopyResourcePropertyForKey(url, kCFURLIsExcludedFromBackupKey, &value, NULL) && value &&
                       CFBooleanGetValue((CFBooleanRef)value);
        if (value) CFRelease(value);
        char *list = excluded ? already : done;
        CFErrorRef error = NULL;
        if (!excluded && !CFURLSetResourcePropertyForKey(url, kCFURLIsExcludedFromBackupKey, kCFBooleanTrue, &error)) {
            fprintf(stderr, "[ios] sauvegarde iCloud : %s non exclu\n", folders[i]);
            list = NULL;
        }
        if (error) CFRelease(error);
        CFRelease(url);
        if (list) snprintf(list + strlen(list), sizeof(done) - strlen(list), "%s%s", list[0] ? ", " : "", folders[i]);
    }
    if (done[0] || already[0])
        fprintf(stderr, "[ios] sauvegarde iCloud : exclus %s%s%s%s, %s gardé\n", done,
                done[0] && already[0] ? " ; " : "", already[0] ? "déjà exclus " : "", already, rt_ios_current_game()->userdata);
}

int main(int argc, char **argv) {
    // Réglages de l'app Réglages d'iOS : avant tout le reste (P2Log pose P2_LOG_FILE).
    char settings[1024];
    int applied = rt_ios_settings_load(settings, sizeof(settings));
    // Build Windows (portal1win), encore en essai : journal toujours écrit, pour
    // diagnostiquer un écran noir sans passer par les Réglages.
    if (rt_ios_current_game()->windows && !getenv("P2_LOG_FILE")) setenv("P2_LOG_FILE", "Documents/game.log", 1);
    // Journal fiable : la console de simctl perd la fin quand le processus meurt.
    const char *log = getenv("P2_LOG_FILE");   // relatif : au conteneur de l'app (HOME)
    char log_path[PATH_MAX];
    if (log && *log && *log != '/' && getenv("HOME")) {
        snprintf(log_path, sizeof(log_path), "%s/%s", getenv("HOME"), log);
        log = log_path;
    }
    if (log && *log && freopen(log, "w", stderr)) {
        dup2(fileno(stderr), fileno(stdout));
        setvbuf(stderr, NULL, _IONBF, 0);
    }
    // La scène (runtime/ios/scene_ios.m) avant que SDL ne lise l'écran : sur le grand
    // écran de l'iPhone Duo, c'est elle qui donne sa vraie taille.
    rt_ios_scene_wait(5);
    // Le moteur garde ouvertes ses archives VPK (172 pour Portal 2) : la limite
    // de 256 descripteurs d'une app iOS ne suffit pas (ReadFile échoue alors).
    struct rlimit files;
    if (!getrlimit(RLIMIT_NOFILE, &files)) {
        rlim_t wanted = files.rlim_max == RLIM_INFINITY || files.rlim_max > 10240 ? 10240 : files.rlim_max;
        if (files.rlim_cur < wanted) { files.rlim_cur = wanted; setrlimit(RLIMIT_NOFILE, &files); }
        getrlimit(RLIMIT_NOFILE, &files);
        fprintf(stderr, "[ios] descripteurs de fichiers : %llu\n", (unsigned long long)files.rlim_cur);
    }
    fprintf(stderr, "[ios] réglages : %s\n", applied ? settings : "aucun modifié");
    const rt_ios_game *game = rt_ios_current_game();
    fprintf(stderr, "[ios] jeu : %s (mod %s, %s)\n", game->name, game->mod, game->userdata);
    // Tapes au dos coupées par défaut dans HL2 (game_ios.c) ; P2_BACKTAP=1 les rend.
    if (!game->back_taps) setenv("P2_BACKTAP", "0", 0);
    // Rendu Metal (P2_RENDERER=d3d9, Réglages > Rendu) : vérifié avant que
    // src/main.c initialise libd3d9metal ; OpenGL sinon.
    rt_ios_metal_prepare();
    char exe[PATH_MAX], bundle[PATH_MAX];
    uint32_t size = sizeof(exe);
    if (_NSGetExecutablePath(exe, &size)) return 2;
    snprintf(bundle, sizeof(bundle), "%s", exe);
    char *slash = strrchr(bundle, '/');
    if (slash) *slash = 0;
    // Stub Steam du build iOS (runtime/ios/steam_stub.c) : lié dans l'exécutable.
    setenv("P2_STEAM_API_DYLIB", exe, 0);
    setenv("SteamAppId", game->app_id, 0);
    setenv("SteamGameId", game->app_id, 0);
    push(argc > 0 ? argv[0] : game->name);
    if (argc > 1) for (int i = 1; i < argc; ++i) push(argv[i]);
    else {
        read_launch_file(bundle);
        // Documents/launch.args (facultatif) : arguments du jeu ajoutés, par
        // exemple « +map sp_a2_laser_intro » pour démarrer dans une salle.
        if (getenv("HOME")) {
            char documents[PATH_MAX];
            snprintf(documents, sizeof(documents), "%s/Documents", getenv("HOME"));
            read_launch_file(documents);
        }
    }
    // Options du runtime absentes : dossiers de Documents (sur appareil, les
    // données du jeu y sont copiées ; voir tools/ios_device.sh). Elles
    // précèdent « -- » : insérées en tête.
    if (getenv("HOME")) {
        char documents[PATH_MAX];
        snprintf(documents, sizeof(documents), "%s/Documents", getenv("HOME"));
        mkdir(documents, 0755);
        static const struct { const char *option, *folder; int create; } defaults[] = {
            {"--user-dir", NULL, 1}, {"--images", "prep", 0},
            {"--game-dir", "game", 0}, {"--linux-root", "linux", 0}};
        for (size_t d = 0; d < sizeof(defaults) / sizeof(*defaults) && count + 2 < 256; ++d) {
            int present = 0;
            for (int i = 1; i < count; ++i) present |= !strcmp(arguments[i], defaults[d].option);
            char path[PATH_MAX]; struct stat st;
            snprintf(path, sizeof(path), "%s/%s", documents, defaults[d].folder ? defaults[d].folder : game->userdata);
            if (present) continue;
            if (defaults[d].create) mkdir(path, 0755);
            else if (stat(path, &st) || !S_ISDIR(st.st_mode)) {
                // Portalios: prep and linux can ship inside the app bundle (IPA built
                // on CI, installed with Sideloadly); the game data can sit straight in
                // Documents (portal/, hl2/, platform/) instead of Documents/game.
                if (!strcmp(defaults[d].folder, "game") && find_game_dir(documents, game->mod, path, sizeof(path), 2))
                    ;
                else
                    snprintf(path, sizeof(path), "%s/%s", bundle, defaults[d].folder);
                if (stat(path, &st) || !S_ISDIR(st.st_mode)) {
                    if (!strcmp(defaults[d].folder, "game")) {
                        fprintf(stderr, "[ios] données du jeu absentes : aucun %s/gameinfo.txt sous %s\n", game->mod, documents);
                        list_documents(documents);
                        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Game data missing",
                            "Copy the folders portal, hl2 and platform from your PC copy of the game "
                            "into this app's Documents (Apple Devices app on Windows > Files > Portal), "
                            "either directly or inside a folder named game. Then start the app again.", NULL);
                        return 3;
                    }
                    continue;
                }
                fprintf(stderr, "[ios] %s : %s\n", defaults[d].option, path);
            }
            memmove(arguments + 3, arguments + 1, (size_t)(count - 1) * sizeof(*arguments));
            arguments[1] = strdup(defaults[d].option); arguments[2] = strdup(path);
            count += 2;
        }
        exclude_from_backup(documents);
    }
    // Échelle de rendu choisie (Réglages ou P2_IOS_RENDER_SCALE) : la
    // résolution du jeu suit, sinon video.txt garderait l'ancienne. HL2 : toujours
    // (sinon il démarre en 640×480, étiré sur l'écran).
    if ((getenv("P2_IOS_RENDER_SCALE") || strcmp(game->name, "portal2")) && count + 4 < 256) {
        int present = 0;
        for (int i = 1; i < count; ++i) present |= !strcmp(arguments[i], "-w") || !strcmp(arguments[i], "-width");
        int w = 0, h = 0;
        if (!present) rt_ios_render_size(&w, &h);
        if (w > 0 && h > 0) {
            char value[16];
            push("-w"); snprintf(value, sizeof(value), "%d", w); push(value);
            push("-h"); snprintf(value, sizeof(value), "%d", h); push(value);
            fprintf(stderr, "[ios] résolution %dx%d (échelle %s)\n", w, h,
                    getenv("P2_IOS_RENDER_SCALE") ? getenv("P2_IOS_RENDER_SCALE") : "par défaut");
        }
    }
    // Portalios, build Windows : éclairage HDR coupé par défaut (Réglages > Rendu >
    // HDR lighting, P2_HDR=1 le remet). Sur l'iPhone SE 2020, les surfaces éclairées
    // par lightmaps sortaient presque blanches en HDR (modèles normaux).
    if (rt_ios_current_game()->windows && count + 2 < 256) {
        int present = 0;
        for (int i = 1; i < count; ++i) present |= !strcmp(arguments[i], "+mat_hdr_level");
        const char *hdr = getenv("P2_HDR");
        if (!present) {
            push("+mat_hdr_level"); push(hdr && !strcmp(hdr, "1") ? "2" : "0");
            fprintf(stderr, "[ios] éclairage : +mat_hdr_level %s\n", hdr && !strcmp(hdr, "1") ? "2 (HDR)" : "0 (sans HDR)");
        }
    }
    // Portalios : sans textures BC (A13), le moteur décompresse DXT en RGBA sur le
    // CPU (4 à 8 fois plus de mémoire) ; un niveau de mip en moins sauf choix contraire.
    if (getenv("P2_IOS_NO_BC") && count + 2 < 256) {
        int present = 0;
        for (int i = 1; i < count; ++i) present |= !strcmp(arguments[i], "+mat_picmip");
        if (!present) { push("+mat_picmip"); push("1"); fprintf(stderr, "[ios] pas de textures BC : +mat_picmip 1\n"); }
    }
    arguments[count] = NULL;
    fprintf(stderr, "[ios] %d arguments, Steam : stub iOS (%s)\n", count, exe);
    return p2_main(count, arguments);
}
