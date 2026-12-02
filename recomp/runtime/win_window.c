// Fenêtres et messages Win32 (Portalios) : le build Windows de Portal crée sa
// fenêtre par user32!CreateWindowExA (shaderapivk.dll) et lit clavier et
// souris dans les messages (PeekMessage/DispatchMessage, procédure de fenêtre
// sous-classée par inputsystem.dll et engine.dll). La fenêtre de jeu est une
// vraie fenêtre SDL (vue Metal sur iOS, runtime/sdl_video.c) dont la poignée
// sert de HWND, ce que le pont Direct3D 9 attend ; les autres fenêtres (vgui2,
// fenêtres cachées) n'existent qu'ici. Les événements SDL (y compris ceux des
// commandes tactiles iOS, poussés par SDL_PushEvent) sont observés par
// SDL_AddEventWatch et deviennent des messages WM_* dans une file ; la file SDL
// reste intacte pour SDL_PollEvent d'inputsystem (manettes).
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include "win32.h"
#include "sdl_common.h"
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

uint32_t rt_sdl_create_game_window(const char *title, int w, int h);   // sdl_video.c
void rt_sdl_destroy_game_window(uint32_t handle);

enum {
    WM_CREATE = 0x01, WM_DESTROY = 0x02, WM_MOVE = 0x03, WM_SIZE = 0x05, WM_ACTIVATE = 0x06, WM_SETFOCUS = 0x07,
    WM_KILLFOCUS = 0x08, WM_CLOSE = 0x10, WM_QUIT = 0x12, WM_ERASEBKGND = 0x14, WM_SHOWWINDOW = 0x18,
    WM_ACTIVATEAPP = 0x1c, WM_SETCURSOR = 0x20, WM_NCCREATE = 0x81, WM_NCDESTROY = 0x82, WM_KEYDOWN = 0x100,
    WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP = 0x105, WM_SYSCHAR = 0x106,
    WM_TIMER = 0x113, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202, WM_RBUTTONDOWN = 0x204,
    WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207, WM_MBUTTONUP = 0x208, WM_MOUSEWHEEL = 0x20a,
    WM_XBUTTONDOWN = 0x20b, WM_XBUTTONUP = 0x20c, WM_MOUSEHWHEEL = 0x20e,
};
#define GWL_WNDPROC (-4)
#define GWL_HINSTANCE (-6)
#define GWL_HWNDPARENT (-8)
#define GWL_ID (-12)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWL_USERDATA (-21)
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define HWND_MESSAGE 0xfffffffdu
#define VIRTUAL_HWND_BASE 0x00020000u   // fenêtres sans SDL : 0x20000 + 4i
#define MAX_WINDOWS 32
#define MAX_CLASSES 32
#define QUEUE_SIZE 1024

typedef struct { char name[64]; uint32_t proc, atom, extra; } WinClass;
typedef struct {
    uint32_t hwnd, proc, style, exstyle, userdata, parent, id, instance;
    int32_t x, y, w, h;      // rectangle logique (celui que le jeu a demandé)
    int sdl, visible, used;
    uint32_t extra[16];
} Window;
typedef struct { uint32_t hwnd, message, wparam, lparam, time; int32_t x, y; } Msg;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;   // tables et file (jamais de code invité dedans)
static WinClass classes[MAX_CLASSES];
static Window windows[MAX_WINDOWS];
static Msg queue[QUEUE_SIZE];
static unsigned queue_head, queue_count;
static uint32_t game_hwnd, focus_hwnd, capture_hwnd;
static int32_t cursor_x, cursor_y;       // curseur virtuel, coordonnées écran
static uint8_t keys[256];                // touches virtuelles enfoncées (bit 0x80)
static int watching, cursor_count;
static SDL_threadID main_thread;

static uint32_t now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
static Window *window_of(uint32_t hwnd) {   // lock tenu
    for (int i = 0; i < MAX_WINDOWS; ++i) if (windows[i].used && windows[i].hwnd == hwnd) return &windows[i];
    return NULL;
}
static void post_locked(uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam) {
    if (queue_count == QUEUE_SIZE) {   // file pleine : on jette le plus vieux mouvement
        queue_head = (queue_head + 1) % QUEUE_SIZE; --queue_count;
    }
    queue[(queue_head + queue_count) % QUEUE_SIZE] = (Msg){hwnd, message, wparam, lparam, now_ms(), cursor_x, cursor_y};
    ++queue_count;
}
static void post(uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam) {
    pthread_mutex_lock(&lock); post_locked(hwnd, message, wparam, lparam); pthread_mutex_unlock(&lock);
}

// ---- traduction SDL -> Win32 --------------------------------------------------------
static uint32_t vk_of(SDL_Scancode s, SDL_Keycode k) {
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return 'A' + (s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return '1' + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12) return 0x70 + (s - SDL_SCANCODE_F1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return 0x61 + (s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_0: return '0'; case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0d;
    case SDL_SCANCODE_ESCAPE: return 0x1b; case SDL_SCANCODE_BACKSPACE: return 0x08; case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20; case SDL_SCANCODE_MINUS: return 0xbd; case SDL_SCANCODE_EQUALS: return 0xbb;
    case SDL_SCANCODE_LEFTBRACKET: return 0xdb; case SDL_SCANCODE_RIGHTBRACKET: return 0xdd; case SDL_SCANCODE_BACKSLASH: return 0xdc;
    case SDL_SCANCODE_SEMICOLON: return 0xba; case SDL_SCANCODE_APOSTROPHE: return 0xde; case SDL_SCANCODE_GRAVE: return 0xc0;
    case SDL_SCANCODE_COMMA: return 0xbc; case SDL_SCANCODE_PERIOD: return 0xbe; case SDL_SCANCODE_SLASH: return 0xbf;
    case SDL_SCANCODE_CAPSLOCK: return 0x14; case SDL_SCANCODE_PRINTSCREEN: return 0x2c; case SDL_SCANCODE_SCROLLLOCK: return 0x91;
    case SDL_SCANCODE_PAUSE: return 0x13; case SDL_SCANCODE_INSERT: return 0x2d; case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_PAGEUP: return 0x21; case SDL_SCANCODE_DELETE: return 0x2e; case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEDOWN: return 0x22; case SDL_SCANCODE_RIGHT: return 0x27; case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_DOWN: return 0x28; case SDL_SCANCODE_UP: return 0x26; case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6f; case SDL_SCANCODE_KP_MULTIPLY: return 0x6a; case SDL_SCANCODE_KP_MINUS: return 0x6d;
    case SDL_SCANCODE_KP_PLUS: return 0x6b; case SDL_SCANCODE_KP_0: return 0x60; case SDL_SCANCODE_KP_PERIOD: return 0x6e;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11; case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12; case SDL_SCANCODE_LGUI: return 0x5b; case SDL_SCANCODE_RGUI: return 0x5c;
    case SDL_SCANCODE_APPLICATION: return 0x5d;
    default: break;
    }
    return k > 0 && k < 128 && k >= 'a' && k <= 'z' ? (uint32_t)(k - 32) : 0;
}
static int extended(SDL_Scancode s) {
    switch (s) {
    case SDL_SCANCODE_RCTRL: case SDL_SCANCODE_RALT: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_INSERT:
    case SDL_SCANCODE_DELETE: case SDL_SCANCODE_HOME: case SDL_SCANCODE_END: case SDL_SCANCODE_PAGEUP:
    case SDL_SCANCODE_PAGEDOWN: case SDL_SCANCODE_LEFT: case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_UP:
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_KP_DIVIDE: case SDL_SCANCODE_RGUI: case SDL_SCANCODE_LGUI: return 1;
    default: return 0;
    }
}
// Code de balayage PC (jeu 1) approché, pour les bits 16-23 de lParam.
static uint32_t pc_scancode(uint32_t vk) {
    static const char row1[] = "QWERTYUIOP", row2[] = "ASDFGHJKL", row3[] = "ZXCVBNM";
    for (int i = 0; row1[i]; ++i) if ((int)vk == row1[i]) return 0x10 + i;
    for (int i = 0; row2[i]; ++i) if ((int)vk == row2[i]) return 0x1e + i;
    for (int i = 0; row3[i]; ++i) if ((int)vk == row3[i]) return 0x2c + i;
    if (vk >= '1' && vk <= '9') return 0x02 + (vk - '1');
    switch (vk) {
    case '0': return 0x0b; case 0x1b: return 0x01; case 0x08: return 0x0e; case 0x09: return 0x0f; case 0x0d: return 0x1c;
    case 0x11: return 0x1d; case 0x10: return 0x2a; case 0x12: return 0x38; case 0x20: return 0x39; case 0x14: return 0x3a;
    case 0xc0: return 0x29; case 0x26: return 0x48; case 0x28: return 0x50; case 0x25: return 0x4b; case 0x27: return 0x4d;
    default: return vk >= 0x70 && vk <= 0x79 ? 0x3b + (vk - 0x70) : 0;
    }
}
static uint32_t mouse_keys(void) {
    uint32_t k = 0;
    if (keys[0x01] & 0x80) k |= 0x01; if (keys[0x02] & 0x80) k |= 0x02; if (keys[0x10] & 0x80) k |= 0x04;
    if (keys[0x11] & 0x80) k |= 0x08; if (keys[0x04] & 0x80) k |= 0x10; if (keys[0x05] & 0x80) k |= 0x20;
    if (keys[0x06] & 0x80) k |= 0x40;
    return k;
}
static Window *game_locked(void) { return game_hwnd ? window_of(game_hwnd) : NULL; }
static uint32_t client_point(void) {
    Window *w = game_locked();
    int32_t x = cursor_x - (w ? w->x : 0), y = cursor_y - (w ? w->y : 0);
    return ((uint32_t)(uint16_t)x) | ((uint32_t)(uint16_t)y << 16);
}
// Facteur points SDL -> pixels logiques de la fenêtre de jeu.
static void mouse_scale(float *sx, float *sy) {
    *sx = *sy = 1;
    Window *w = game_locked();
    SDL_Window *sdl = w && w->sdl ? rt_handle_get(w->hwnd, RT_SDL_WINDOW) : NULL;
    int pw = 0, ph = 0;
    if (sdl) SDL_GetWindowSize(sdl, &pw, &ph);
    if (pw > 0 && ph > 0 && w->w > 0 && w->h > 0) { *sx = (float)w->w / pw; *sy = (float)w->h / ph; }
}
static void set_cursor(int x, int y, float sx, float sy) {   // lock tenu ; points SDL -> écran logique
    Window *w = game_locked();
    cursor_x = (int32_t)(x * sx) + (w ? w->x : 0); cursor_y = (int32_t)(y * sy) + (w ? w->y : 0);
}
static void key_message(uint32_t vk, SDL_Scancode s, int down, int repeat) {
    uint32_t message = (keys[0x12] & 0x80) && vk != 0x12 ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP);
    uint32_t lparam = 1u | (pc_scancode(vk) << 16) | ((uint32_t)extended(s) << 24) | ((uint32_t)(repeat || !down) << 30)
                      | ((uint32_t)!down << 31);
    if (vk == 0x10) keys[s == SDL_SCANCODE_RSHIFT ? 0xa1 : 0xa0] = down ? 0x80 : 0;
    if (vk == 0x11) keys[s == SDL_SCANCODE_RCTRL ? 0xa3 : 0xa2] = down ? 0x80 : 0;
    if (vk == 0x12) keys[s == SDL_SCANCODE_RALT ? 0xa5 : 0xa4] = down ? 0x80 : 0;
    keys[vk] = down ? 0x80 : 0;
    post_locked(focus_hwnd ? focus_hwnd : game_hwnd, message, vk, lparam);
}
static void post_char_utf8(const char *text) {
    // UTF-8 -> caractères ANSI 1252 (Latin-1 ici) pour une procédure de fenêtre « A ».
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        uint32_t cp = *p++;
        if (cp >= 0xc0) {
            int more = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : 1;
            cp &= 0x3f >> more;
            while (more-- && (*p & 0xc0) == 0x80) cp = (cp << 6) | (*p++ & 0x3f);
        }
        if (cp < 256) post_locked(focus_hwnd ? focus_hwnd : game_hwnd, WM_CHAR, cp, 1);
    }
}
static int watch(void *user, SDL_Event *e) {
    (void)user;
    pthread_mutex_lock(&lock);
    uint32_t hwnd = game_hwnd;
    if (!hwnd) { pthread_mutex_unlock(&lock); return 1; }
    switch (e->type) {
    case SDL_KEYDOWN: case SDL_KEYUP: {
        uint32_t vk = vk_of(e->key.keysym.scancode, e->key.keysym.sym);
        if (vk) key_message(vk, e->key.keysym.scancode, e->type == SDL_KEYDOWN, e->key.repeat);
        break;
    }
    case SDL_TEXTINPUT: post_char_utf8(e->text.text); break;
    case SDL_MOUSEMOTION: {
        // Visée (souris réelle, visée tactile de touch_controls.m : xrel/yrel seuls) :
        // le curseur avance ; toucher de menu (souris de SDL_TOUCH_MOUSEID, ou
        // position sans déplacement) : position absolue.
        float sx, sy; mouse_scale(&sx, &sy);
        if (e->motion.which == SDL_TOUCH_MOUSEID || (!e->motion.xrel && !e->motion.yrel)) set_cursor(e->motion.x, e->motion.y, sx, sy);
        else { cursor_x += (int32_t)(e->motion.xrel * sx); cursor_y += (int32_t)(e->motion.yrel * sy); }
        post_locked(capture_hwnd ? capture_hwnd : hwnd, WM_MOUSEMOVE, mouse_keys(), client_point());
        break;
    }
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        int down = e->type == SDL_MOUSEBUTTONDOWN;
        uint32_t vk = 0, message = 0, xbutton = 0;
        switch (e->button.button) {
        case SDL_BUTTON_LEFT: vk = 0x01; message = down ? WM_LBUTTONDOWN : WM_LBUTTONUP; break;
        case SDL_BUTTON_RIGHT: vk = 0x02; message = down ? WM_RBUTTONDOWN : WM_RBUTTONUP; break;
        case SDL_BUTTON_MIDDLE: vk = 0x04; message = down ? WM_MBUTTONDOWN : WM_MBUTTONUP; break;
        case SDL_BUTTON_X1: vk = 0x05; xbutton = 1; message = down ? WM_XBUTTONDOWN : WM_XBUTTONUP; break;
        case SDL_BUTTON_X2: vk = 0x06; xbutton = 2; message = down ? WM_XBUTTONDOWN : WM_XBUTTONUP; break;
        }
        if (!message) break;
        if (e->button.which == SDL_TOUCH_MOUSEID || e->button.x || e->button.y) {
            float sx, sy; mouse_scale(&sx, &sy);
            set_cursor(e->button.x, e->button.y, sx, sy);
        }
        keys[vk] = down ? 0x80 : 0;
        post_locked(capture_hwnd ? capture_hwnd : hwnd, message, mouse_keys() | (xbutton << 16), client_point());
        break;
    }
    case SDL_MOUSEWHEEL:
        if (e->wheel.y) post_locked(hwnd, WM_MOUSEWHEEL, mouse_keys() | ((uint32_t)(uint16_t)(int16_t)(e->wheel.y * 120) << 16), client_point());
        if (e->wheel.x) post_locked(hwnd, WM_MOUSEHWHEEL, mouse_keys() | ((uint32_t)(uint16_t)(int16_t)(e->wheel.x * 120) << 16), client_point());
        break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            post_locked(hwnd, WM_ACTIVATEAPP, 1, 0); post_locked(hwnd, WM_ACTIVATE, 1, 0); post_locked(hwnd, WM_SETFOCUS, 0, 0);
        } else if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            post_locked(hwnd, WM_ACTIVATE, 0, 0); post_locked(hwnd, WM_ACTIVATEAPP, 0, 0); post_locked(hwnd, WM_KILLFOCUS, 0, 0);
        }
        break;
    case SDL_QUIT: post_locked(hwnd, WM_CLOSE, 0, 0); break;
    default: break;
    }
    pthread_mutex_unlock(&lock);
    return 1;
}
static int is_main_thread(void) { return main_thread && SDL_ThreadID() == main_thread; }
// Frappe d'essai : vérifie le chemin SDL -> WM_KEYDOWN/WM_CHAR -> moteur.
static void test_type_text(const char *text, size_t length) {
    for (const char *p = text; p < text + length && *p; ++p) {
        SDL_Event e; SDL_zero(e);
        SDL_Scancode code = *p == '`' ? SDL_SCANCODE_GRAVE : *p == '|' ? SDL_SCANCODE_RETURN : *p == ' ' ? SDL_SCANCODE_SPACE
                          : (*p >= 'a' && *p <= 'z') ? (SDL_Scancode)(SDL_SCANCODE_A + (*p - 'a'))
                          : (*p >= '1' && *p <= '9') ? (SDL_Scancode)(SDL_SCANCODE_1 + (*p - '1')) : *p == '0' ? SDL_SCANCODE_0
                          : *p == '_' || *p == '-' ? SDL_SCANCODE_MINUS : SDL_SCANCODE_UNKNOWN;
        e.type = SDL_KEYDOWN; e.key.state = SDL_PRESSED; e.key.keysym.scancode = code; e.key.keysym.sym = SDL_GetKeyFromScancode(code);
        SDL_PushEvent(&e);
        if (*p != '|' && *p != '`') { SDL_Event t; SDL_zero(t); t.type = SDL_TEXTINPUT; t.text.text[0] = *p; SDL_PushEvent(&t); }
        e.type = SDL_KEYUP; e.key.state = SDL_RELEASED;
        SDL_PushEvent(&e);
    }
}
// Essai sans écran : P2_WIN_TEST_TYPE='s:texte;s:texte;...' (s = secondes depuis la
// création de la fenêtre). « ` » (console) est tapé seul, le reste une seconde plus
// tard, quand la console a le focus ; « | » = Entrée. Une étape « @dx dy » déplace la
// souris en relatif (comme la visée tactile) sur 20 images ; « !blur », « !focus » :
// focus de la fenêtre perdu, retrouvé.
static void test_typing(void) {
    static struct { uint32_t at; char text[160]; } steps[16];
    static int count = -1, current, moves_left, move_dx, move_dy;
    static size_t pos;
    static uint32_t start, resume;
    if (count < 0) {
        count = 0;
        const char *spec = getenv("P2_WIN_TEST_TYPE");
        for (const char *p = spec; p && *p && count < 16;) {
            const char *end = strchr(p, ';');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            const char *colon = memchr(p, ':', n);
            if (colon) {
                steps[count].at = (uint32_t)(atof(p) * 1000);
                snprintf(steps[count].text, sizeof(steps[count].text), "%.*s", (int)(n - (size_t)(colon + 1 - p)), colon + 1);
                ++count;
            }
            p = end ? end + 1 : p + n;
        }
    }
    if (current >= count || !game_hwnd) return;
    uint32_t now = now_ms();
    if (!start) start = resume = now;
    if (moves_left) {
        SDL_Event e; SDL_zero(e);
        e.type = SDL_MOUSEMOTION; e.motion.xrel = move_dx / 20; e.motion.yrel = move_dy / 20;
        SDL_PushEvent(&e);
        --moves_left;
        return;
    }
    if ((int32_t)(now - resume) < 0 || now - start < steps[current].at) return;
    const char *text = steps[current].text;
    if (!pos) fprintf(stderr, "[win] test step %d \"%s\"\n", current, text);
    if (text[0] == '!') {   // « !blur » / « !focus » : perte et retour du focus (comme sur l'iPhone)
        SDL_Event e; SDL_zero(e);
        e.type = SDL_WINDOWEVENT;
        e.window.event = strcmp(text + 1, "blur") ? SDL_WINDOWEVENT_FOCUS_GAINED : SDL_WINDOWEVENT_FOCUS_LOST;
        SDL_PushEvent(&e);
        ++current; pos = 0;
        return;
    }
    if (text[0] == '@') {
        move_dx = move_dy = 0;
        sscanf(text + 1, "%d %d", &move_dx, &move_dy);
        moves_left = 20; ++current; pos = 0;
        return;
    }
    if (text[pos] == '`') { test_type_text("`", 1); ++pos; resume = now + 1000; }
    else {
        const char *tick = strchr(text + pos, '`');
        size_t n = tick ? (size_t)(tick - (text + pos)) : strlen(text + pos);
        test_type_text(text + pos, n); pos += n;
    }
    if (!text[pos]) { ++current; pos = 0; }
}
#if TARGET_OS_IPHONE
void rt_ios_frame_hooks(void);   // runtime/ios/sdl_ios.m : arrière-plan, scène, état du jeu
#endif
static void pump(void) {
    if (!is_main_thread()) return;
#if TARGET_OS_IPHONE
    rt_ios_frame_hooks();
#endif
    SDL_PumpEvents();
    test_typing();
}

// Pour MsgWaitForMultipleObjects (win_sync.c) : un message attend-il ?
int win_messages_pending(void) {
    pump();
    pthread_mutex_lock(&lock);
    int pending = queue_count != 0;
    pthread_mutex_unlock(&lock);
    return pending;
}

// ---- procédures de fenêtre --------------------------------------------------------------
static uint32_t def_window_proc(uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam) {
    (void)hwnd; (void)wparam; (void)lparam;
    switch (message) {
    case WM_NCCREATE: case WM_ERASEBKGND: return 1;
    default: return 0;
    }
}
static uint32_t call_proc(CPU *c, uint32_t proc, uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam) {
    if (!proc) return def_window_proc(hwnd, message, wparam, lparam);
    uint32_t args[] = {hwnd, message, wparam, lparam};
    return rt_invoke_stdcall(c, proc, args, 4);
}
static uint32_t send_message(CPU *c, uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(hwnd);
    uint32_t proc = w ? w->proc : 0;
    int known = w != NULL;
    pthread_mutex_unlock(&lock);
    return known ? call_proc(c, proc, hwnd, message, wparam, lparam) : 0;
}

static void w_DefWindowProc(CPU *c) { RET(def_window_proc(ARG(0), ARG(1), ARG(2), ARG(3))); }
static void w_CallWindowProc(CPU *c) { RET(call_proc(c, ARG(0), ARG(1), ARG(2), ARG(3), ARG(4))); }

// WNDCLASSA : style, lpfnWndProc, cbClsExtra, cbWndExtra, hInstance, hIcon, hCursor, hbrBackground, lpszMenuName, lpszClassName.
static void class_name_of(uint32_t name, int wide, char *out, size_t size) {
    if (name < 0x10000) snprintf(out, size, "#%u", name);
    else if (wide) win_wide_to_utf8(name, out, size);
    else snprintf(out, size, "%s", win_guest_ansi(name));
}
static void class_name(uint32_t name, char *out, size_t size) { class_name_of(name, 0, out, size); }
// WNDCLASS : style, lpfnWndProc, ..., lpszClassName (+36) ; WNDCLASSEX : cbSize en tête (+4, +40).
static uint32_t register_class(uint32_t wc, int ex, int wide) {
    if (!wc) return 0;
    uint32_t base = ex ? wc + 4 : wc;
    char name[64]; class_name_of(R32(base + 36), wide, name, sizeof(name));
    pthread_mutex_lock(&lock);
    int slot = -1;
    for (int i = 0; i < MAX_CLASSES; ++i) {
        if (classes[i].atom && !strcasecmp(classes[i].name, name)) { slot = i; break; }
        if (slot < 0 && !classes[i].atom) slot = i;
    }
    uint32_t atom = 0;
    if (slot >= 0) {
        snprintf(classes[slot].name, sizeof(classes[slot].name), "%s", name);
        classes[slot].proc = R32(base + 4); classes[slot].extra = R32(base + 12);
        classes[slot].atom = atom = 0xc000u + (uint32_t)slot;
    }
    pthread_mutex_unlock(&lock);
    return atom;
}
static void w_RegisterClassA(CPU *c) { RET(register_class(ARG(0), 0, 0)); }
static void w_RegisterClassW(CPU *c) { RET(register_class(ARG(0), 0, 1)); }
static void w_RegisterClassExA(CPU *c) { RET(register_class(ARG(0), 1, 0)); }
static void w_RegisterClassExW(CPU *c) { RET(register_class(ARG(0), 1, 1)); }
static void w_UnregisterClassA(CPU *c) {
    char name[64]; class_name(ARG(0), name, sizeof(name));
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLASSES; ++i)
        if (classes[i].atom && (!strcasecmp(classes[i].name, name) || classes[i].atom == ARG(0))) classes[i].atom = 0;
    pthread_mutex_unlock(&lock);
    RET(1);
}

static void create_window(CPU *c, int wide) {
    uint32_t exstyle = ARG(0), class = ARG(1), title = ARG(2), style = ARG(3), parent = ARG(8), param = ARG(11);
    int32_t x = (int32_t)ARG(4), y = (int32_t)ARG(5), width = (int32_t)ARG(6), height = (int32_t)ARG(7);
    if (x == (int32_t)0x80000000) x = 0;
    if (y == (int32_t)0x80000000) y = 0;
    if (width == (int32_t)0x80000000 || width <= 0) width = 640;
    if (height == (int32_t)0x80000000 || height <= 0) height = 480;
    char name[64], text[128];
    class_name_of(class, wide, name, sizeof(name));
    if (!title) text[0] = 0;
    else if (wide) win_wide_to_utf8(title, text, sizeof(text));
    else snprintf(text, sizeof(text), "%s", win_guest_ansi(title));
    const GuestModule *caller = win_module_by_address(R32(c->esp));
    const char *caller_name = caller ? caller->name : "?";
    pthread_mutex_lock(&lock);
    uint32_t proc = 0;
    for (int i = 0; i < MAX_CLASSES; ++i)
        if (classes[i].atom && (!strcasecmp(classes[i].name, name) || classes[i].atom == class)) proc = classes[i].proc;
    int slot = -1;
    for (int i = 0; i < MAX_WINDOWS && slot < 0; ++i) if (!windows[i].used) slot = i;
    int want_sdl = !game_hwnd && !(style & WS_CHILD) && parent != HWND_MESSAGE && (!strcmp(caller_name, "engine.dll") || !strcmp(caller_name, "shaderapivk.dll"));
    pthread_mutex_unlock(&lock);
    if (slot < 0) RET(0);
    uint32_t hwnd = 0;
    if (want_sdl) {
        if (!main_thread) main_thread = SDL_ThreadID();
        unsigned saved = rt_guest_suspend();
        hwnd = rt_sdl_create_game_window(text[0] ? text : "Portal", width, height);
        rt_guest_resume(saved);
        if (!hwnd) fprintf(stderr, "[win] CreateWindowExA: no SDL window, the game window stays virtual\n");
    }
    int sdl = hwnd != 0;
    if (!hwnd) hwnd = VIRTUAL_HWND_BASE + 4u * (uint32_t)slot;
    pthread_mutex_lock(&lock);
    windows[slot] = (Window){.hwnd = hwnd, .proc = proc, .style = style, .exstyle = exstyle, .parent = parent,
                             .id = ARG(9), .instance = ARG(10), .x = x, .y = y, .w = width, .h = height, .sdl = sdl,
                             .visible = (style & WS_VISIBLE) != 0, .used = 1};
    if (sdl) {
        game_hwnd = focus_hwnd = hwnd;
        cursor_x = x + width / 2; cursor_y = y + height / 2;
        if (!watching) { watching = 1; SDL_AddEventWatch(watch, NULL); }
        // Fenêtre au premier plan dès sa création (le moteur dort tant qu'il n'est pas actif).
        post_locked(hwnd, WM_ACTIVATEAPP, 1, 0); post_locked(hwnd, WM_ACTIVATE, 1, 0); post_locked(hwnd, WM_SETFOCUS, 0, 0);
        post_locked(hwnd, WM_SIZE, 0, (uint32_t)(uint16_t)width | ((uint32_t)(uint16_t)height << 16));
    }
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "[win] CreateWindowEx%c(%s \"%s\", %dx%d, style %#x) from %s -> %#x%s\n", wide ? 'W' : 'A', name,
            text, width, height, style, caller_name, hwnd, sdl ? " (SDL game window)" : "");
    // WM_NCCREATE puis WM_CREATE avec un CREATESTRUCTA (48 octets) en mémoire invitée.
    uint32_t cs = rt_alloc(48);
    if (cs) {
        uint32_t fields[12] = {param, ARG(10), ARG(9), parent, (uint32_t)height, (uint32_t)width, (uint32_t)y, (uint32_t)x,
                               style, title, class, exstyle};
        for (int i = 0; i < 12; ++i) W32(cs + 4u * i, fields[i]);
        if (!send_message(c, hwnd, WM_NCCREATE, 0, cs)) fprintf(stderr, "[win] CreateWindowExA: WM_NCCREATE refused (ignored)\n");
        send_message(c, hwnd, WM_CREATE, 0, cs);
        rt_free(cs);
    }
    RET(hwnd);
}
static void w_CreateWindowExA(CPU *c) { create_window(c, 0); }
static void w_CreateWindowExW(CPU *c) { create_window(c, 1); }
static void w_DestroyWindow(CPU *c) {
    uint32_t hwnd = ARG(0);
    send_message(c, hwnd, WM_DESTROY, 0, 0);
    send_message(c, hwnd, WM_NCDESTROY, 0, 0);
    pthread_mutex_lock(&lock);
    Window *w = window_of(hwnd);
    int sdl = w && w->sdl;
    if (w) w->used = 0;
    if (hwnd == game_hwnd) game_hwnd = 0;
    if (hwnd == focus_hwnd) focus_hwnd = game_hwnd;
    pthread_mutex_unlock(&lock);
    if (sdl) { unsigned saved = rt_guest_suspend(); rt_sdl_destroy_game_window(hwnd); rt_guest_resume(saved); }
    RET(w ? 1 : 0);
}

static uint32_t *long_slot(Window *w, int32_t index) {
    switch (index) {
    case GWL_WNDPROC: return &w->proc; case GWL_STYLE: return &w->style; case GWL_EXSTYLE: return &w->exstyle;
    case GWL_USERDATA: return &w->userdata; case GWL_ID: return &w->id; case GWL_HINSTANCE: return &w->instance;
    case GWL_HWNDPARENT: return &w->parent;
    default: return index >= 0 && index / 4 < 16 ? &w->extra[index / 4] : NULL;
    }
}
static void w_GetWindowLong(CPU *c) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(ARG(0));
    uint32_t *slot = w ? long_slot(w, (int32_t)ARG(1)) : NULL;
    uint32_t value = slot ? *slot : 0;
    pthread_mutex_unlock(&lock);
    if (!w) win_set_error(c, 1400);   // ERROR_INVALID_WINDOW_HANDLE
    RET(value);
}
static void w_SetWindowLong(CPU *c) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(ARG(0));
    uint32_t *slot = w ? long_slot(w, (int32_t)ARG(1)) : NULL;
    uint32_t old = slot ? *slot : 0;
    if (slot) *slot = ARG(2);
    pthread_mutex_unlock(&lock);
    if (!w) win_set_error(c, 1400);
    RET(old);
}

static void write_rect(CPU *c, uint32_t rect, int32_t l, int32_t t, int32_t r, int32_t b) {
    if (!rect) return;
    rt_write_span(c, rect, 16);
    W32(rect, (uint32_t)l); W32(rect + 4, (uint32_t)t); W32(rect + 8, (uint32_t)r); W32(rect + 12, (uint32_t)b);
}
static void w_GetClientRect(CPU *c) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(ARG(0));
    int32_t width = w ? w->w : 1920, height = w ? w->h : 1080;
    pthread_mutex_unlock(&lock);
    write_rect(c, ARG(1), 0, 0, width, height);
    RET(1);
}
static void w_GetWindowRect(CPU *c) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(ARG(0));
    int32_t x = w ? w->x : 0, y = w ? w->y : 0, width = w ? w->w : 1920, height = w ? w->h : 1080;
    pthread_mutex_unlock(&lock);
    write_rect(c, ARG(1), x, y, x + width, y + height);
    RET(1);
}
static void move(CPU *c, uint32_t hwnd, int32_t x, int32_t y, int32_t width, int32_t height, int resize, int reposition) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(hwnd);
    if (w) {
        if (reposition) { w->x = x; w->y = y; }
        if (resize && width > 0 && height > 0) { w->w = width; w->h = height; }
    }
    uint32_t size = w ? ((uint32_t)(uint16_t)w->w | ((uint32_t)(uint16_t)w->h << 16)) : 0;
    pthread_mutex_unlock(&lock);
    if (w && resize) send_message(c, hwnd, WM_SIZE, 0, size);
}
static void w_SetWindowPos(CPU *c) {
    uint32_t flags = ARG(6);
    move(c, ARG(0), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4), (int32_t)ARG(5), !(flags & 1), !(flags & 2));
    RET(1);
}
static void w_MoveWindow(CPU *c) { move(c, ARG(0), (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4), 1, 1); RET(1); }
static void w_ShowWindow(CPU *c) {
    pthread_mutex_lock(&lock);
    Window *w = window_of(ARG(0));
    int was = w && w->visible;
    if (w) w->visible = ARG(1) != 0;
    pthread_mutex_unlock(&lock);
    RET(was);
}
static void w_IsWindow(CPU *c) { pthread_mutex_lock(&lock); int ok = window_of(ARG(0)) != NULL; pthread_mutex_unlock(&lock); RET(ok); }
static void w_IsWindowVisible(CPU *c) { pthread_mutex_lock(&lock); Window *w = window_of(ARG(0)); int v = w && w->visible; pthread_mutex_unlock(&lock); RET(v); }
static void w_GetParent(CPU *c) { pthread_mutex_lock(&lock); Window *w = window_of(ARG(0)); uint32_t p = w ? w->parent : 0; pthread_mutex_unlock(&lock); RET(p == HWND_MESSAGE ? 0 : p); }
static void w_game(CPU *c) { pthread_mutex_lock(&lock); uint32_t h = game_hwnd; pthread_mutex_unlock(&lock); RET(h); }
static void w_GetFocus(CPU *c) { pthread_mutex_lock(&lock); uint32_t h = focus_hwnd; pthread_mutex_unlock(&lock); RET(h); }
static void w_SetFocus(CPU *c) { pthread_mutex_lock(&lock); uint32_t old = focus_hwnd; if (window_of(ARG(0))) focus_hwnd = ARG(0); pthread_mutex_unlock(&lock); RET(old); }
static void w_SetCapture(CPU *c) { pthread_mutex_lock(&lock); uint32_t old = capture_hwnd; capture_hwnd = ARG(0); pthread_mutex_unlock(&lock); RET(old); }
static void w_ReleaseCapture(CPU *c) { pthread_mutex_lock(&lock); capture_hwnd = 0; pthread_mutex_unlock(&lock); RET(1); }
static void w_GetCapture(CPU *c) { pthread_mutex_lock(&lock); uint32_t h = capture_hwnd; pthread_mutex_unlock(&lock); RET(h); }

// Curseur virtuel : la souris relative (et la visée tactile) avance le curseur,
// le moteur le recentre par SetCursorPos comme sous Windows.
static void w_GetCursorPos(CPU *c) {
    if (!ARG(0)) RET(0);
    pthread_mutex_lock(&lock); int32_t x = cursor_x, y = cursor_y; pthread_mutex_unlock(&lock);
    rt_write_span(c, ARG(0), 8); W32(ARG(0), (uint32_t)x); W32(ARG(0) + 4, (uint32_t)y);
    RET(1);
}
static void w_SetCursorPos(CPU *c) {
    pthread_mutex_lock(&lock); cursor_x = (int32_t)ARG(0); cursor_y = (int32_t)ARG(1); pthread_mutex_unlock(&lock);
    RET(1);
}
static void w_ClientToScreen(CPU *c) {
    uint32_t point = ARG(1);
    if (!point) RET(0);
    pthread_mutex_lock(&lock); Window *w = window_of(ARG(0)); int32_t x = w ? w->x : 0, y = w ? w->y : 0; pthread_mutex_unlock(&lock);
    W32(point, R32(point) + (uint32_t)x); W32(point + 4, R32(point + 4) + (uint32_t)y);
    RET(1);
}
static void w_ScreenToClient(CPU *c) {
    uint32_t point = ARG(1);
    if (!point) RET(0);
    pthread_mutex_lock(&lock); Window *w = window_of(ARG(0)); int32_t x = w ? w->x : 0, y = w ? w->y : 0; pthread_mutex_unlock(&lock);
    W32(point, R32(point) - (uint32_t)x); W32(point + 4, R32(point + 4) - (uint32_t)y);
    RET(1);
}
static void w_ShowCursor(CPU *c) {
    pthread_mutex_lock(&lock); cursor_count += ARG(0) ? 1 : -1; int n = cursor_count; pthread_mutex_unlock(&lock);
    RET((uint32_t)n);
}
static void w_GetKeyState(CPU *c) {
    uint32_t vk = ARG(0) & 0xff;
    pthread_mutex_lock(&lock); uint32_t state = keys[vk]; pthread_mutex_unlock(&lock);
    RET(state & 0x80 ? 0xffff8000u : 0);
}
static void w_GetAsyncKeyState(CPU *c) {
    uint32_t vk = ARG(0) & 0xff;
    pthread_mutex_lock(&lock); uint32_t state = keys[vk]; pthread_mutex_unlock(&lock);
    RET(state & 0x80 ? 0x8000u : 0);
}

// ---- file de messages ---------------------------------------------------------------------
// MSG : hwnd, message, wParam, lParam, time, pt.x, pt.y (28 octets).
static int take(uint32_t hwnd, uint32_t low, uint32_t high, int remove, Msg *out) {
    int found = 0;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < queue_count; ++i) {
        Msg *m = &queue[(queue_head + i) % QUEUE_SIZE];
        if (hwnd && hwnd != 0xffffffffu && m->hwnd != hwnd) continue;
        if ((low || high) && (m->message < low || m->message > high)) continue;
        *out = *m; found = 1;
        if (remove) {
            for (unsigned j = i; j + 1 < queue_count; ++j)
                queue[(queue_head + j) % QUEUE_SIZE] = queue[(queue_head + j + 1) % QUEUE_SIZE];
            --queue_count;
        }
        break;
    }
    pthread_mutex_unlock(&lock);
    return found;
}
static void write_msg(CPU *c, uint32_t address, const Msg *m) {
    rt_write_span(c, address, 28);
    W32(address, m->hwnd); W32(address + 4, m->message); W32(address + 8, m->wparam); W32(address + 12, m->lparam);
    W32(address + 16, m->time); W32(address + 20, (uint32_t)m->x); W32(address + 24, (uint32_t)m->y);
}
static void w_PeekMessageA(CPU *c) {
    pump();
    Msg m;
    if (!take(ARG(1), ARG(2), ARG(3), ARG(4) & 1, &m)) RET(0);
    if (ARG(0)) write_msg(c, ARG(0), &m);
    RET(1);
}
static void w_GetMessageA(CPU *c) {
    Msg m;
    for (;;) {
        pump();
        if (take(ARG(1), ARG(2), ARG(3), 1, &m)) break;
        unsigned saved = rt_guest_suspend(); usleep(4000); rt_guest_resume(saved);
    }
    if (ARG(0)) write_msg(c, ARG(0), &m);
    RET(m.message == WM_QUIT ? 0 : 1);
}
static void w_PostMessageA(CPU *c) { post(ARG(0), ARG(1), ARG(2), ARG(3)); RET(1); }
static void w_PostQuitMessage(CPU *c) { post(0, WM_QUIT, ARG(0), 0); RET(0); }
static void w_SendMessageA(CPU *c) { RET(send_message(c, ARG(0), ARG(1), ARG(2), ARG(3))); }
static void w_DispatchMessageA(CPU *c) {
    uint32_t address = ARG(0);
    if (!address) RET(0);
    uint32_t hwnd = R32(address), message = R32(address + 4), wparam = R32(address + 8), lparam = R32(address + 12);
    if (message == WM_TIMER && lparam) {   // TIMERPROC(hwnd, WM_TIMER, id, time)
        uint32_t args[] = {hwnd, message, wparam, now_ms()};
        RET(rt_invoke_stdcall(c, lparam, args, 4));
    }
    RET(send_message(c, hwnd, message, wparam, lparam));
}
// WM_CHAR vient de SDL_TEXTINPUT quand la saisie de texte est active ; sinon
// (iOS sans clavier affiché) on le déduit des touches imprimables, comme Windows.
static void w_TranslateMessage(CPU *c) {
    uint32_t address = ARG(0);
    if (!address || SDL_IsTextInputActive()) RET(0);
    uint32_t message = R32(address + 4), vk = R32(address + 8);
    if (message != WM_KEYDOWN) RET(0);
    int shift = (keys[0x10] & 0x80) != 0;
    uint32_t ch = 0;
    if (vk >= 'A' && vk <= 'Z') ch = shift ? vk : vk + 32;
    else if (vk >= '0' && vk <= '9') ch = shift ? (uint32_t)")!@#$%^&*("[vk - '0'] : vk;
    else if (vk == 0x20 || vk == 0x0d || vk == 0x08 || vk == 0x09 || vk == 0x1b) ch = vk;
    else if (vk == 0xc0) ch = shift ? '~' : '`';
    if (ch) post(R32(address), WM_CHAR, ch, R32(address + 12));
    RET(ch != 0);
}
static void w_RegisterWindowMessageA(CPU *c) {
    static uint32_t next = 0xc100;
    (void)c;
    RET(next++);
}
static void w_EnumWindows(CPU *c) {
    // Une seule fenêtre de premier niveau à énumérer : celle du jeu.
    pthread_mutex_lock(&lock); uint32_t h = game_hwnd; pthread_mutex_unlock(&lock);
    if (h && ARG(0)) { uint32_t args[] = {h, ARG(1)}; rt_invoke_stdcall(c, ARG(0), args, 2); }
    RET(1);
}
static void w_WindowFromPoint(CPU *c) { pthread_mutex_lock(&lock); uint32_t h = game_hwnd; pthread_mutex_unlock(&lock); RET(h); }

static const WinApi win_window_api[] = {
    {"user32!RegisterClassA", w_RegisterClassA, 1}, {"user32!RegisterClassW", w_RegisterClassW, 1},
    {"user32!RegisterClassExA", w_RegisterClassExA, 1}, {"user32!RegisterClassExW", w_RegisterClassExW, 1},
    {"user32!UnregisterClassA", w_UnregisterClassA, 2}, {"user32!UnregisterClassW", w_UnregisterClassA, 2},
    {"user32!CreateWindowExA", w_CreateWindowExA, 12}, {"user32!CreateWindowExW", w_CreateWindowExW, 12},
    {"user32!DestroyWindow", w_DestroyWindow, 1},
    {"user32!DefWindowProcA", w_DefWindowProc, 4}, {"user32!DefWindowProcW", w_DefWindowProc, 4},
    {"user32!CallWindowProcA", w_CallWindowProc, 5}, {"user32!CallWindowProcW", w_CallWindowProc, 5},
    {"user32!GetWindowLongA", w_GetWindowLong, 2}, {"user32!GetWindowLongW", w_GetWindowLong, 2},
    {"user32!SetWindowLongA", w_SetWindowLong, 3}, {"user32!SetWindowLongW", w_SetWindowLong, 3},
    {"user32!GetClientRect", w_GetClientRect, 2}, {"user32!GetWindowRect", w_GetWindowRect, 2},
    {"user32!SetWindowPos", w_SetWindowPos, 7}, {"user32!MoveWindow", w_MoveWindow, 6},
    {"user32!ShowWindow", w_ShowWindow, 2}, {"user32!IsWindow", w_IsWindow, 1},
    {"user32!IsWindowVisible", w_IsWindowVisible, 1}, {"user32!GetParent", w_GetParent, 1},
    {"user32!GetForegroundWindow", w_game, 0}, {"user32!GetActiveWindow", w_game, 0}, {"user32!GetFocus", w_GetFocus, 0},
    {"user32!SetFocus", w_SetFocus, 1}, {"user32!SetCapture", w_SetCapture, 1}, {"user32!ReleaseCapture", w_ReleaseCapture, 0},
    {"user32!GetCapture", w_GetCapture, 0},
    {"user32!GetCursorPos", w_GetCursorPos, 1}, {"user32!SetCursorPos", w_SetCursorPos, 2},
    {"user32!ClientToScreen", w_ClientToScreen, 2}, {"user32!ScreenToClient", w_ScreenToClient, 2},
    {"user32!ShowCursor", w_ShowCursor, 1}, {"user32!GetKeyState", w_GetKeyState, 1},
    {"user32!GetAsyncKeyState", w_GetAsyncKeyState, 1},
    {"user32!PeekMessageA", w_PeekMessageA, 5}, {"user32!GetMessageA", w_GetMessageA, 4},
    {"user32!PostMessageA", w_PostMessageA, 4}, {"user32!PostQuitMessage", w_PostQuitMessage, 1},
    {"user32!SendMessageA", w_SendMessageA, 4}, {"user32!DispatchMessageA", w_DispatchMessageA, 1},
    {"user32!TranslateMessage", w_TranslateMessage, 1}, {"user32!RegisterWindowMessageA", w_RegisterWindowMessageA, 1},
    {"user32!EnumWindows", w_EnumWindows, 2}, {"user32!WindowFromPoint", w_WindowFromPoint, 2},
};
WIN_TABLE(win_window_api)
