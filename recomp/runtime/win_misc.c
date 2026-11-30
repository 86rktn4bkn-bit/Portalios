// user32, gdi32, imm32, shell32, ole32/oleaut32, rpcrt4, shlwapi, wininet,
// advapi32 (registre vide, aléa), winmm et Winsock pour Portal Windows.
//
// La fenêtre, les entrées et le rendu passent par SDL2 (version 2024 du jeu) :
// l'essentiel de user32/gdi32 ne sert qu'à des chemins hérités et répond ici de
// façon neutre (pas de messages, fenêtres factices). Pas de réseau (jeu solo) :
// les sockets échouent proprement (WSAENETDOWN).
#include "win32.h"
#include <SDL2/SDL.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

// ---- user32 -------------------------------------------------------------------
#define FAKE_HWND 0x00010010u
#define FAKE_HDC 0x01010010u
static void screen_size(int *w, int *h) {
    SDL_DisplayMode mode;
    if (SDL_WasInit(SDL_INIT_VIDEO) && !SDL_GetDesktopDisplayMode(0, &mode)) { *w = mode.w; *h = mode.h; return; }
    *w = 1920; *h = 1080;
}
static void u_GetSystemMetrics(CPU *c) {
    int w, h; screen_size(&w, &h);
    switch (ARG(0)) {
    case 0: case 78: RET(w);          // SM_CXSCREEN, SM_CXVIRTUALSCREEN
    case 1: case 79: RET(h);
    case 76: case 77: RET(0);         // SM_X/YVIRTUALSCREEN
    case 80: RET(1);                  // SM_CMONITORS
    case 4: RET(23);                  // SM_CYCAPTION
    case 5: case 6: RET(1);           // SM_CXBORDER
    case 7: case 8: RET(3);           // SM_CXDLGFRAME
    case 32: case 33: RET(4);         // SM_CXFRAME
    case 11: case 12: RET(32);        // SM_CXICON
    case 13: case 14: RET(32);        // SM_CXCURSOR
    case 19: RET(1);                  // SM_MOUSEPRESENT
    case 43: RET(3);                  // SM_CMOUSEBUTTONS
    default: RET(0);
    }
}
static void u_zero(CPU *c) { RET(0); }
static void u_one(CPU *c) { RET(1); }
static void u_hwnd(CPU *c) { RET(FAKE_HWND); }
static void u_hdc(CPU *c) { RET(FAKE_HDC); }
static void u_handle(CPU *c) { static uint32_t next = 0x02000000u; next += 0x10; RET(next); }
static void u_MessageBoxA(CPU *c) {
    fprintf(stderr, "[win] MessageBox \"%s\": %s\n", ARG(2) ? (const char *)GPTR(ARG(2)) : "",
            ARG(1) ? (const char *)GPTR(ARG(1)) : "");
    RET(1);   // IDOK
}
static void u_GetCursorPos(CPU *c) {
    int x = 0, y = 0;
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_GetGlobalMouseState(&x, &y);
    W32(ARG(0), (uint32_t)x); W32(ARG(0) + 4, (uint32_t)y);
    RET(1);
}
static void u_rect(CPU *c) {   // GetClientRect / GetWindowRect (hwnd, rect)
    int w, h; screen_size(&w, &h);
    W32(ARG(1), 0); W32(ARG(1) + 4, 0); W32(ARG(1) + 8, (uint32_t)w); W32(ARG(1) + 12, (uint32_t)h);
    RET(1);
}
static void u_AdjustWindowRect(CPU *c) { RET(1); }
static void u_ShowCursor(CPU *c) { static int32_t count; count += ARG(0) ? 1 : -1; RET((uint32_t)count); }
static void u_GetKeyState(CPU *c) { RET(0); }
static void u_MapVirtualKeyExA(CPU *c) { RET(0); }
static void u_GetKeyboardLayout(CPU *c) { RET(0x04090409u); }
static void u_GetKeyboardLayoutList(CPU *c) { if (ARG(0) && ARG(1)) W32(ARG(1), 0x04090409u); RET(1); }
static void u_EnumDisplaySettingsA(CPU *c) {
    uint32_t mode = ARG(1), out = ARG(2);
    if (mode != 0xffffffffu && mode != 0xfffffffeu && mode != 0) RET(0);   // un seul mode : l'actuel
    int w, h; screen_size(&w, &h);
    uint16_t size = R16(out + 36) ? R16(out + 36) : 156;
    memset(GPTR(out), 0, size);
    W16(out + 36, size); W32(out + 40, 0x5c0000u);   // dmSize, dmFields (BITSPERPEL | PELSWIDTH | PELSHEIGHT | DISPLAYFREQUENCY)
    W32(out + 104, 32); W32(out + 108, (uint32_t)w); W32(out + 112, (uint32_t)h); W32(out + 120, 60);
    RET(1);
}
static void u_SystemParametersInfoA(CPU *c) {
    if (ARG(0) == 0x30 && ARG(2)) {   // SPI_GETWORKAREA
        int w, h; screen_size(&w, &h);
        W32(ARG(2), 0); W32(ARG(2) + 4, 0); W32(ARG(2) + 8, (uint32_t)w); W32(ARG(2) + 12, (uint32_t)h);
        RET(1);
    }
    RET(0);
}
static void u_RegisterWindowMessageA(CPU *c) { static uint32_t next = 0xc000; RET(next++); }
static void u_GetWindowThreadProcessId(CPU *c) { if (ARG(1)) W32(ARG(1), 0x1000); RET(win_thread_id(c)); }
static void u_LoadStringA(CPU *c) { if (ARG(3)) W8(ARG(2), 0); RET(0); }
static void u_DialogBoxParamA(CPU *c) { RET(0xffffffffu); }
static void u_GetGUIThreadInfo(CPU *c) { RET(0); }
static void u_GetDlgItemInt(CPU *c) { if (ARG(2)) W32(ARG(2), 0); RET(0); }
// wsprintfA (cdecl, variadique) : %s %S %c %d %i %u %x %X %ld..., largeur, '-', '0'.
static void u_wsprintfA(CPU *c) {
    uint32_t out = ARG(0), format = ARG(1), cursor = c->esp + 12;
    const char *f = (const char *)GPTR(format);
    char buffer[1025]; size_t at = 0;
    while (*f && at < 1024) {
        if (*f != '%') { buffer[at++] = *f++; continue; }
        ++f;
        if (*f == '%') { buffer[at++] = *f++; continue; }
        char spec[16] = "%"; size_t k = 1;
        while (*f && strchr("-#0", *f) && k < 8) spec[k++] = *f++;
        while (*f >= '0' && *f <= '9' && k < 12) spec[k++] = *f++;
        if (*f == '.') { spec[k++] = *f++; while (*f >= '0' && *f <= '9' && k < 14) spec[k++] = *f++; }
        if (*f == 'l' || *f == 'h') ++f;
        char conversion = *f ? *f++ : 0;
        char piece[1024];
        uint32_t value = R32(cursor); cursor += 4;
        if (conversion == 's') { spec[k++] = 's'; spec[k] = 0; snprintf(piece, sizeof(piece), spec, value ? (const char *)GPTR(value) : "(null)"); }
        else if (conversion == 'S') { char wide[512]; win_wide_to_utf8(value, wide, sizeof(wide)); spec[k++] = 's'; spec[k] = 0; snprintf(piece, sizeof(piece), spec, wide); }
        else if (conversion == 'c') { piece[0] = (char)value; piece[1] = 0; }
        else if (conversion == 'd' || conversion == 'i') { spec[k++] = 'd'; spec[k] = 0; snprintf(piece, sizeof(piece), spec, (int32_t)value); }
        else if (conversion == 'u' || conversion == 'x' || conversion == 'X') { spec[k++] = conversion; spec[k] = 0; snprintf(piece, sizeof(piece), spec, value); }
        else { piece[0] = 0; }
        for (const char *p = piece; *p && at < 1024; ) buffer[at++] = *p++;
    }
    buffer[at] = 0;
    memcpy(GPTR(out), buffer, at + 1);
    RET(at);
}

// ---- gdi32 (polices et dessins hérités : sans effet) ----------------------------
static void g_GetDeviceCaps(CPU *c) {
    int w, h; screen_size(&w, &h);
    switch (ARG(1)) {
    case 8: RET(w); case 10: RET(h);        // HORZRES, VERTRES
    case 12: RET(32); case 14: RET(1);      // BITSPIXEL, PLANES
    case 88: case 90: RET(96);              // LOGPIXELSX/Y
    case 116: RET(60);                      // VREFRESH
    default: RET(0);
    }
}
static void g_GetTextMetricsA(CPU *c) { memset(GPTR(ARG(1)), 0, 53); W32(ARG(1), 16); W32(ARG(1) + 4, 13); W32(ARG(1) + 8, 3); W32(ARG(1) + 20, 8); RET(1); }
static void g_GetTextExtentPoint32A(CPU *c) { W32(ARG(3), ARG(2) * 8); W32(ARG(3) + 4, 16); RET(1); }
static void g_GetCharABCWidths(CPU *c) {
    for (uint32_t ch = ARG(1); ch <= ARG(2); ++ch) { W32(ARG(3) + 12 * (ch - ARG(1)), 0); W32(ARG(3) + 12 * (ch - ARG(1)) + 4, 8); W32(ARG(3) + 12 * (ch - ARG(1)) + 8, 0); }
    RET(1);
}
static void g_GetGlyphOutlineA(CPU *c) { RET(0xffffffffu); }   // GDI_ERROR
static void g_GetObjectA(CPU *c) { if (ARG(2)) memset(GPTR(ARG(2)), 0, ARG(1)); RET(0); }
static void g_GetDIBits(CPU *c) { RET(0); }
static void g_CreateDIBSection(CPU *c) { if (ARG(3)) W32(ARG(3), 0); RET(0); }
static void g_EnumFontFamiliesExA(CPU *c) { RET(1); }

// ---- imm32, shell32, ole32, oleaut32, rpcrt4, shlwapi, wininet -----------------
static void s_SHGetSpecialFolderPathA(CPU *c) {
    snprintf((char *)GPTR(ARG(1)), 260, "%s\\userdata", WIN_ROOT);
    char host[2048]; win_host_path(WIN_ROOT "\\userdata", host, sizeof(host)); mkdir(host, 0755);
    RET(1);
}
static void s_ShellExecuteA(CPU *c) {
    fprintf(stderr, "[win] ShellExecute(%s): ignored\n", ARG(2) ? (const char *)GPTR(ARG(2)) : "");
    RET(33);
}
static void o_CoCreateInstance(CPU *c) { if (ARG(4)) W32(ARG(4), 0); RET(0x80040154u); }   // REGDB_E_CLASSNOTREG
static void r_UuidCreate(CPU *c) {
    for (int i = 0; i < 16; ++i) W8(ARG(0) + (uint32_t)i, (uint32_t)rand());
    W8(ARG(0) + 7, (R8(ARG(0) + 7) & 0x0f) | 0x40); W8(ARG(0) + 8, (R8(ARG(0) + 8) & 0x3f) | 0x80);
    RET(0);
}
static void r_UuidToStringA(CPU *c) {
    uint32_t u = ARG(0);
    char text[40];
    snprintf(text, sizeof(text), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", R32(u), R16(u + 4), R16(u + 6),
             R8(u + 8), R8(u + 9), R8(u + 10), R8(u + 11), R8(u + 12), R8(u + 13), R8(u + 14), R8(u + 15));
    W32(ARG(1), rt_guest_strdup(text));
    RET(0);
}
static void r_RpcStringFreeA(CPU *c) { if (R32(ARG(0))) rt_free(R32(ARG(0))); W32(ARG(0), 0); RET(0); }
static void r_UuidFromStringA(CPU *c) {
    unsigned a, b, d, e[8];
    const char *s = (const char *)GPTR(ARG(0));
    if (sscanf(s, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &b, &d, &e[0], &e[1], &e[2], &e[3], &e[4], &e[5], &e[6], &e[7]) != 11) RET(1705);
    W32(ARG(1), a); W16(ARG(1) + 4, b); W16(ARG(1) + 6, d);
    for (int i = 0; i < 8; ++i) W8(ARG(1) + 8 + (uint32_t)i, e[i]);
    RET(0);
}

// ---- advapi32 : registre vide (lectures absentes, écritures oubliées) ----------
#define FAKE_HKEY 0x00000777u
static void a_RegOpenKey(CPU *c) { RET(WIN_ERROR_FILE_NOT_FOUND); }
static void a_RegCreateKeyExA(CPU *c) {
    if (ARG(7)) W32(ARG(7), FAKE_HKEY);
    if (ARG(8)) W32(ARG(8), 1);   // REG_CREATED_NEW_KEY
    RET(0);
}
static void a_RegQueryValueExA(CPU *c) { RET(WIN_ERROR_FILE_NOT_FOUND); }
static void a_RegSetValueExA(CPU *c) { RET(0); }
static void a_RegDeleteValueA(CPU *c) { RET(WIN_ERROR_FILE_NOT_FOUND); }
static void a_RegCloseKey(CPU *c) { RET(0); }
static void a_GetUserNameA(CPU *c) {
    const char *name = "Player";
    if (R32(ARG(1)) < strlen(name) + 1) { W32(ARG(1), (uint32_t)strlen(name) + 1); win_set_error(c, WIN_ERROR_INSUFFICIENT_BUFFER); RET(0); }
    strcpy((char *)GPTR(ARG(0)), name); W32(ARG(1), (uint32_t)strlen(name) + 1);
    RET(1);
}
static void a_CryptAcquireContextA(CPU *c) { W32(ARG(0), 0x00000999u); RET(1); }
static void a_CryptGenRandom(CPU *c) {
    uint8_t *p = rt_write_span(c, ARG(2), ARG(1));
    for (uint32_t i = 0; i < ARG(1); ++i) p[i] = (uint8_t)arc4random();
    RET(1);
}

// ---- winmm -----------------------------------------------------------------------
static struct timespec start_time;
__attribute__((constructor)) static void winmm_start(void) { clock_gettime(CLOCK_MONOTONIC, &start_time); }
static void m_timeGetTime(CPU *c) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    RET((uint32_t)((now.tv_sec - start_time.tv_sec) * 1000 + (now.tv_nsec - start_time.tv_nsec) / 1000000));
}
static void m_nodriver(CPU *c) { RET(6); }   // MMSYSERR_NODRIVER
static void m_waveOutOpen(CPU *c) {
    // Sortie WaveOut : pas encore branchée (le moteur continue sans son).
    fprintf(stderr, "[win] waveOutOpen: no device yet\n");
    RET(6);
}

// ---- Winsock : aucune pile réseau (jeu solo en boucle locale) --------------------
#define WSAENETDOWN 10050u
#define WSAENOTSOCK 10038u
static uint32_t wsa_error;
static void w_WSAStartup(CPU *c) {
    uint32_t out = ARG(1);
    if (out) { memset(GPTR(out), 0, 400); W16(out, 0x0202); W16(out + 2, 0x0202); strcpy((char *)GPTR(out + 4), "WinSock 2.0"); W16(out + 390, 32767); W16(out + 392, 65507); }
    RET(0);
}
static void w_socket(CPU *c) { wsa_error = WSAENETDOWN; RET(0xffffffffu); }   // INVALID_SOCKET
static void w_fail(CPU *c) { wsa_error = WSAENOTSOCK; RET(0xffffffffu); }      // SOCKET_ERROR
static void w_WSAGetLastError(CPU *c) { RET(wsa_error); }
static void w_WSASetLastError(CPU *c) { wsa_error = ARG(0); RET(0); }
static void w_htonl(CPU *c) { RET(htonl(ARG(0))); }
static void w_htons(CPU *c) { RET(htons((uint16_t)ARG(0))); }
static void w_inet_addr(CPU *c) { RET(inet_addr((const char *)GPTR(ARG(0)))); }
static void w_gethostname(CPU *c) { snprintf((char *)GPTR(ARG(0)), ARG(1), "localhost"); RET(0); }
static void w_gethostbyname(CPU *c) { wsa_error = 11001; RET(0); }   // WSAHOST_NOT_FOUND
static void w_select(CPU *c) { RET(0); }

static const WinApi misc_apis[] = {
    // user32
    {"user32!GetSystemMetrics", u_GetSystemMetrics, 1}, {"user32!MessageBoxA", u_MessageBoxA, 4},
    {"user32!GetCursorPos", u_GetCursorPos, 1}, {"user32!SetCursorPos", u_one, 2}, {"user32!ShowCursor", u_ShowCursor, 1},
    {"user32!SetCursor", u_zero, 1}, {"user32!LoadCursorA", u_handle, 2}, {"user32!LoadCursorFromFileA", u_handle, 1},
    {"user32!LoadIconA", u_handle, 2}, {"user32!LoadImageA", u_handle, 6}, {"user32!CopyIcon", u_handle, 1},
    {"user32!CreateIconIndirect", u_handle, 1}, {"user32!DestroyIcon", u_one, 1}, {"user32!DestroyCursor", u_one, 1},
    {"user32!GetIconInfo", u_zero, 2}, {"user32!DrawIconEx", u_one, 9},
    {"user32!GetKeyState", u_GetKeyState, 1}, {"user32!MapVirtualKeyExA", u_MapVirtualKeyExA, 3},
    {"user32!GetKeyboardLayout", u_GetKeyboardLayout, 1}, {"user32!GetKeyboardLayoutList", u_GetKeyboardLayoutList, 2},
    {"user32!LoadKeyboardLayoutA", u_GetKeyboardLayout, 2}, {"user32!ActivateKeyboardLayout", u_GetKeyboardLayout, 2},
    {"user32!GetClientRect", u_rect, 2}, {"user32!GetWindowRect", u_rect, 2},
    {"user32!AdjustWindowRect", u_AdjustWindowRect, 3}, {"user32!AdjustWindowRectEx", u_AdjustWindowRect, 4},
    {"user32!ClientToScreen", u_one, 2}, {"user32!ScreenToClient", u_one, 2},
    {"user32!PeekMessageA", u_zero, 5}, {"user32!GetMessageA", u_zero, 4}, {"user32!TranslateMessage", u_zero, 1},
    {"user32!DispatchMessageA", u_zero, 1}, {"user32!PostMessageA", u_one, 4}, {"user32!SendMessageA", u_zero, 4},
    {"user32!PostQuitMessage", u_zero, 1}, {"user32!DefWindowProcA", u_zero, 4}, {"user32!DefWindowProcW", u_zero, 4},
    {"user32!CallWindowProcA", u_zero, 5}, {"user32!CallWindowProcW", u_zero, 5},
    {"user32!RegisterClassA", u_one, 1}, {"user32!RegisterClassW", u_one, 1},
    {"user32!UnregisterClassA", u_one, 2}, {"user32!UnregisterClassW", u_one, 2},
    {"user32!CreateWindowExA", u_hwnd, 12}, {"user32!CreateWindowExW", u_hwnd, 12}, {"user32!DestroyWindow", u_one, 1},
    {"user32!ShowWindow", u_one, 2}, {"user32!UpdateWindow", u_one, 1}, {"user32!MoveWindow", u_one, 6},
    {"user32!SetWindowPos", u_one, 7}, {"user32!SetWindowTextA", u_one, 2}, {"user32!SetWindowTextW", u_one, 2},
    {"user32!GetWindowLongA", u_zero, 2}, {"user32!GetWindowLongW", u_zero, 2},
    {"user32!SetWindowLongA", u_zero, 3}, {"user32!SetWindowLongW", u_zero, 3},
    {"user32!IsWindow", u_zero, 1}, {"user32!IsWindowVisible", u_one, 1}, {"user32!IsWindowEnabled", u_one, 1},
    {"user32!IsIconic", u_zero, 1}, {"user32!GetParent", u_zero, 1}, {"user32!GetWindow", u_zero, 2},
    {"user32!GetTopWindow", u_zero, 1}, {"user32!GetDesktopWindow", u_hwnd, 0}, {"user32!GetForegroundWindow", u_hwnd, 0},
    {"user32!GetActiveWindow", u_hwnd, 0}, {"user32!GetFocus", u_hwnd, 0}, {"user32!SetFocus", u_zero, 1},
    {"user32!SetActiveWindow", u_zero, 1}, {"user32!SetForegroundWindow", u_one, 1}, {"user32!SetCapture", u_zero, 1},
    {"user32!ReleaseCapture", u_one, 0}, {"user32!FindWindowA", u_zero, 2}, {"user32!EnumWindows", u_one, 2},
    {"user32!EnumChildWindows", u_one, 3}, {"user32!WindowFromPoint", u_zero, 2},
    {"user32!FlashWindow", u_one, 2}, {"user32!FlashWindowEx", u_one, 1},
    {"user32!GetDC", u_hdc, 1}, {"user32!ReleaseDC", u_one, 2}, {"user32!BeginPaint", u_hdc, 2}, {"user32!EndPaint", u_one, 2},
    {"user32!InvalidateRect", u_one, 3}, {"user32!ValidateRect", u_one, 2}, {"user32!FillRect", u_one, 3},
    {"user32!DrawTextA", u_zero, 5},
    {"user32!OpenClipboard", u_zero, 1}, {"user32!CloseClipboard", u_one, 0}, {"user32!EmptyClipboard", u_one, 0},
    {"user32!GetClipboardData", u_zero, 1}, {"user32!SetClipboardData", u_zero, 2},
    {"user32!ChangeDisplaySettingsA", u_zero, 2}, {"user32!ChangeDisplaySettingsExA", u_zero, 5},
    {"user32!EnumDisplaySettingsA", u_EnumDisplaySettingsA, 3}, {"user32!SystemParametersInfoA", u_SystemParametersInfoA, 4},
    {"user32!RegisterWindowMessageA", u_RegisterWindowMessageA, 1}, {"user32!GetWindowThreadProcessId", u_GetWindowThreadProcessId, 2},
    {"user32!SetTimer", u_one, 4}, {"user32!LoadStringA", u_LoadStringA, 4},
    {"user32!DialogBoxParamA", u_DialogBoxParamA, 5}, {"user32!EndDialog", u_one, 2},
    {"user32!GetDlgItemInt", u_GetDlgItemInt, 4}, {"user32!SetDlgItemInt", u_one, 4}, {"user32!SetDlgItemTextA", u_one, 3},
    {"user32!GetGUIThreadInfo", u_GetGUIThreadInfo, 2}, {"user32!wsprintfA", u_wsprintfA, WIN_CDECL},
    // gdi32
    {"gdi32!GetDeviceCaps", g_GetDeviceCaps, 2}, {"gdi32!CreateCompatibleDC", u_hdc, 1}, {"gdi32!DeleteDC", u_one, 1},
    {"gdi32!CreateFontA", u_handle, 14}, {"gdi32!SelectObject", u_handle, 2}, {"gdi32!DeleteObject", u_one, 1},
    {"gdi32!GetStockObject", u_handle, 1}, {"gdi32!CreateSolidBrush", u_handle, 1}, {"gdi32!CreatePen", u_handle, 3},
    {"gdi32!CreateBitmap", u_handle, 5}, {"gdi32!CreateCompatibleBitmap", u_handle, 3}, {"gdi32!CreateRectRgn", u_handle, 4},
    {"gdi32!SetRectRgn", u_one, 5}, {"gdi32!CreateDIBSection", g_CreateDIBSection, 6}, {"gdi32!GetDIBits", g_GetDIBits, 7},
    {"gdi32!GetObjectA", g_GetObjectA, 3}, {"gdi32!GetTextMetricsA", g_GetTextMetricsA, 2},
    {"gdi32!GetTextExtentPoint32A", g_GetTextExtentPoint32A, 4},
    {"gdi32!GetCharABCWidthsA", g_GetCharABCWidths, 4}, {"gdi32!GetCharABCWidthsW", g_GetCharABCWidths, 4},
    {"gdi32!GetGlyphOutlineA", g_GetGlyphOutlineA, 7}, {"gdi32!EnumFontFamiliesExA", g_EnumFontFamiliesExA, 5},
    {"gdi32!AddFontResourceA", u_one, 1}, {"gdi32!RemoveFontResourceA", u_one, 1},
    {"gdi32!SetBkMode", u_one, 2}, {"gdi32!SetBkColor", u_zero, 2}, {"gdi32!GetBkColor", u_zero, 1},
    {"gdi32!SetTextColor", u_zero, 2}, {"gdi32!GetTextColor", u_zero, 1}, {"gdi32!SetTextAlign", u_zero, 2},
    {"gdi32!SetMapMode", u_one, 2}, {"gdi32!SetViewportOrgEx", u_one, 4}, {"gdi32!MoveToEx", u_one, 4},
    {"gdi32!ExtTextOutA", u_one, 8}, {"gdi32!ExtTextOutW", u_one, 8}, {"gdi32!BitBlt", u_one, 9}, {"gdi32!StretchBlt", u_one, 11},
    {"gdi32!Rectangle", u_one, 5}, {"gdi32!Polygon", u_one, 3}, {"gdi32!Polyline", u_one, 3},
    // imm32
    {"imm32!ImmGetContext", u_zero, 1}, {"imm32!ImmReleaseContext", u_one, 2}, {"imm32!ImmGetCompositionStringW", u_zero, 4},
    {"imm32!ImmGetCandidateListW", u_zero, 4}, {"imm32!ImmGetCandidateListCountW", u_zero, 2},
    {"imm32!ImmGetConversionStatus", u_zero, 3}, {"imm32!ImmSetConversionStatus", u_zero, 3},
    {"imm32!ImmGetProperty", u_zero, 2}, {"imm32!ImmIsUIMessageA", u_zero, 4}, {"imm32!ImmNotifyIME", u_zero, 4},
    {"imm32!ImmSetCandidateWindow", u_zero, 2},
    // shell32, ole32, oleaut32, rpcrt4, shlwapi, wininet
    {"shell32!SHGetSpecialFolderPathA", s_SHGetSpecialFolderPathA, 4}, {"shell32!ShellExecuteA", s_ShellExecuteA, 6},
    {"shell32!DragQueryFileA", u_zero, 4}, {"shell32!SHGetFileInfoA", u_zero, 5}, {"shell32!SHGetFileInfoW", u_zero, 5},
    {"shell32!SHBrowseForFolderW", u_zero, 1}, {"shell32!SHGetPathFromIDListW", u_zero, 2}, {"shell32!Shell_NotifyIconA", u_zero, 2},
    {"ole32!CoInitialize", u_zero, 1}, {"ole32!CoUninitialize", u_zero, 0}, {"ole32!OleInitialize", u_zero, 1},
    {"ole32!CoCreateInstance", o_CoCreateInstance, 5}, {"ole32!RegisterDragDrop", u_zero, 2}, {"ole32!RevokeDragDrop", u_zero, 1},
    {"ole32!ReleaseStgMedium", u_zero, 1}, {"oleaut32!VariantClear", u_zero, 1},
    {"rpcrt4!UuidCreate", r_UuidCreate, 1}, {"rpcrt4!UuidToStringA", r_UuidToStringA, 2},
    {"rpcrt4!RpcStringFreeA", r_RpcStringFreeA, 1}, {"rpcrt4!UuidFromStringA", r_UuidFromStringA, 2},
    {"shlwapi!SHDeleteKeyA", a_RegOpenKey, 2},
    {"wininet!InternetOpenA", u_zero, 5}, {"wininet!InternetOpenUrlA", u_zero, 6}, {"wininet!InternetReadFile", u_zero, 4},
    {"wininet!InternetCloseHandle", u_one, 1}, {"wininet!InternetCrackUrlA", u_zero, 4},
    {"wininet!HttpQueryInfoA", u_zero, 5}, {"wininet!InternetSetStatusCallback", u_zero, 2},
    // advapi32
    {"advapi32!RegOpenKeyA", a_RegOpenKey, 3}, {"advapi32!RegOpenKeyExA", a_RegOpenKey, 5},
    {"advapi32!RegCreateKeyExA", a_RegCreateKeyExA, 9}, {"advapi32!RegQueryValueExA", a_RegQueryValueExA, 6},
    {"advapi32!RegSetValueExA", a_RegSetValueExA, 6}, {"advapi32!RegDeleteValueA", a_RegDeleteValueA, 2},
    {"advapi32!RegCloseKey", a_RegCloseKey, 1}, {"advapi32!GetUserNameA", a_GetUserNameA, 2},
    {"advapi32!CryptAcquireContextA", a_CryptAcquireContextA, 5}, {"advapi32!CryptGenRandom", a_CryptGenRandom, 3},
    {"advapi32!CryptReleaseContext", u_one, 2},
    // winmm
    {"winmm!timeGetTime", m_timeGetTime, 0}, {"winmm!timeBeginPeriod", u_zero, 1}, {"winmm!timeEndPeriod", u_zero, 1},
    {"winmm!PlaySoundA", u_zero, 3},
    {"winmm!mixerGetNumDevs", u_zero, 0}, {"winmm!mixerOpen", m_nodriver, 5}, {"winmm!mixerClose", u_zero, 1},
    {"winmm!mixerGetDevCapsA", m_nodriver, 3}, {"winmm!mixerGetLineInfoA", m_nodriver, 3},
    {"winmm!mixerGetLineControlsA", m_nodriver, 3}, {"winmm!mixerGetControlDetailsA", m_nodriver, 3},
    {"winmm!mixerSetControlDetails", m_nodriver, 3},
    {"winmm!waveInOpen", m_nodriver, 6}, {"winmm!waveInClose", u_zero, 1}, {"winmm!waveInStart", m_nodriver, 1},
    {"winmm!waveInReset", u_zero, 1}, {"winmm!waveInAddBuffer", m_nodriver, 3}, {"winmm!waveInPrepareHeader", m_nodriver, 3},
    {"winmm!waveInUnprepareHeader", u_zero, 3},
    {"winmm!waveOutOpen", m_waveOutOpen, 6}, {"winmm!waveOutClose", u_zero, 1}, {"winmm!waveOutReset", u_zero, 1},
    {"winmm!waveOutPrepareHeader", m_nodriver, 3}, {"winmm!waveOutUnprepareHeader", u_zero, 3},
    {"winmm!waveOutWrite", m_nodriver, 3}, {"winmm!waveOutGetPosition", m_nodriver, 3},
    {"winmm!waveOutGetDevCapsA", m_nodriver, 3}, {"winmm!waveOutGetID", m_nodriver, 2},
    // Winsock (wsock32 et ws2_32 : mêmes fonctions)
    {"wsock32!WSAStartup", w_WSAStartup, 2}, {"wsock32!WSACleanup", u_zero, 0},
    {"wsock32!WSAGetLastError", w_WSAGetLastError, 0}, {"ws2_32!WSAGetLastError", w_WSAGetLastError, 0},
    {"ws2_32!WSASetLastError", w_WSASetLastError, 1},
    {"wsock32!socket", w_socket, 3}, {"wsock32!closesocket", u_zero, 1}, {"wsock32!bind", w_fail, 3},
    {"wsock32!connect", w_fail, 3}, {"wsock32!listen", w_fail, 2}, {"wsock32!accept", w_socket, 3},
    {"wsock32!send", w_fail, 4}, {"ws2_32!send", w_fail, 4}, {"wsock32!recv", w_fail, 4}, {"ws2_32!recv", w_fail, 4},
    {"wsock32!sendto", w_fail, 6}, {"wsock32!recvfrom", w_fail, 6}, {"ws2_32!recvfrom", w_fail, 6},
    {"wsock32!setsockopt", w_fail, 5}, {"wsock32!getsockopt", w_fail, 5}, {"wsock32!ioctlsocket", w_fail, 3},
    {"wsock32!select", w_select, 5}, {"wsock32!__WSAFDIsSet", u_zero, 2},
    {"wsock32!htonl", w_htonl, 1}, {"wsock32!ntohl", w_htonl, 1}, {"wsock32!htons", w_htons, 1}, {"wsock32!ntohs", w_htons, 1},
    {"wsock32!inet_addr", w_inet_addr, 1}, {"wsock32!gethostname", w_gethostname, 2},
    {"wsock32!gethostbyname", w_gethostbyname, 1},
};
WIN_TABLE(misc_apis)
