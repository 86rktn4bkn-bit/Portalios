// Sortie audio Windows (Portalios) : winmm waveOut sur SDL audio. Le moteur de
// Portal (CAudioWave, faute de DirectSound) et Miles écrivent des tampons PCM
// (WAVEHDR) et attendent leur drapeau WHDR_DONE ; ici chaque waveOutWrite part
// dans la file SDL (SDL_QueueAudio), et un thread hôte par périphérique marque
// les tampons joués toutes les 4 ms, puis prévient par CALLBACK_EVENT ou
// CALLBACK_FUNCTION (waveOutProc invité, __stdcall) comme Windows.
#include "win32.h"
#include <SDL2/SDL.h>
#include <errno.h>
#include <stdlib.h>
#include <time.h>

enum {
    MMSYSERR_NOERROR = 0, MMSYSERR_ERROR = 1, MMSYSERR_BADDEVICEID = 2, MMSYSERR_INVALHANDLE = 5,
    MMSYSERR_NODRIVER = 6, MMSYSERR_NOMEM = 7, MMSYSERR_INVALPARAM = 11, WAVERR_BADFORMAT = 32,
    WAVERR_STILLPLAYING = 33, WAVERR_UNPREPARED = 34,
};
enum { WHDR_DONE = 1, WHDR_PREPARED = 2, WHDR_INQUEUE = 0x10 };
enum { WOM_OPEN = 0x3bb, WOM_CLOSE = 0x3bc, WOM_DONE = 0x3bd };
#define CALLBACK_TYPEMASK 0x70000u
#define CALLBACK_EVENT 0x50000u
#define CALLBACK_FUNCTION 0x30000u
#define WAVE_FORMAT_QUERY 1u
#define WAVE_FORMAT_PCM 1u
#define WAVE_HANDLE_BASE 0x7e000000u   // HWAVEOUT : jamais une poignée noyau
#define MAX_PENDING 512

typedef struct { uint32_t header; uint64_t end; } Pending;   // end : octets cumulés une fois joué
typedef struct WaveOut {
    uint32_t handle, callback, instance, mode;
    SDL_AudioDeviceID device;
    uint32_t bytes_per_second, block_align;
    pthread_mutex_t lock;             // file des tampons (pas le verrou invité)
    Pending pending[MAX_PENDING];
    unsigned head, count;
    uint64_t queued;                  // octets envoyés à SDL depuis l'ouverture ou le dernier reset
    uint64_t base;                    // octets déjà joués au dernier reset (position remise à 0)
    pthread_t thread;
    int stop;
} WaveOut;

static pthread_mutex_t devices_lock = PTHREAD_MUTEX_INITIALIZER;
static WaveOut *devices[8];

static WaveOut *device_of(uint32_t handle) {
    unsigned i = handle - WAVE_HANDLE_BASE;
    if (handle < WAVE_HANDLE_BASE || i >= sizeof(devices) / sizeof(*devices)) return NULL;
    pthread_mutex_lock(&devices_lock);
    WaveOut *w = devices[i];
    pthread_mutex_unlock(&devices_lock);
    return w;
}

static uint64_t played_bytes(WaveOut *w) {
    uint32_t left = SDL_GetQueuedAudioSize(w->device);
    return w->queued > left ? w->queued - left : 0;
}

// Prévient l'invité d'un tampon fini (ou de l'ouverture / la fermeture).
static void notify(WaveOut *w, CPU *c, uint32_t message, uint32_t header) {
    uint32_t mode = w->mode & CALLBACK_TYPEMASK;
    if (mode == CALLBACK_EVENT && w->callback) {
        WinObject *o = win_object(w->callback, WIN_OBJ_EVENT);
        if (!o) return;
        pthread_mutex_lock(&win_objects_lock);
        o->signaled = 1;
        win_objects_changed();
        pthread_mutex_unlock(&win_objects_lock);
    } else if (mode == CALLBACK_FUNCTION && w->callback && c) {
        uint32_t args[] = {w->handle, message, w->instance, header, 0};
        rt_invoke_stdcall(c, w->callback, args, 5);
    }
}

// Marque joués les tampons dont la fin est passée ; renvoie leur nombre.
static unsigned retire(WaveOut *w, Pending *done, unsigned capacity, int all) {
    unsigned n = 0;
    pthread_mutex_lock(&w->lock);
    uint64_t played = played_bytes(w);
    while (w->count && n < capacity && (all || w->pending[w->head].end <= played)) {
        uint32_t header = w->pending[w->head].header;
        W32(header + 16, (R32(header + 16) & ~(uint32_t)WHDR_INQUEUE) | WHDR_DONE);
        done[n++] = w->pending[w->head];
        w->head = (w->head + 1) % MAX_PENDING;
        --w->count;
    }
    pthread_mutex_unlock(&w->lock);
    return n;
}

static void *completion_thread(void *argument) {
    WaveOut *w = argument;
    CPU *c = NULL;
    while (!__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) {
        struct timespec delay = {0, 4000000};
        nanosleep(&delay, NULL);
        Pending done[64];
        unsigned n = retire(w, done, 64, 0);
        if (!n) continue;
        if ((w->mode & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION) {
            if (!c) c = rt_foreign_thread_attach();
            rt_guest_enter();
            rt_teb(c);
            for (unsigned i = 0; i < n; ++i) notify(w, c, WOM_DONE, done[i].header);
            rt_guest_leave();
        } else {
            notify(w, NULL, WOM_DONE, 0);
        }
    }
    return NULL;
}

static int audio_ready(void) {
    if (SDL_WasInit(SDL_INIT_AUDIO)) return 1;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        fprintf(stderr, "[win] waveOut: SDL audio: %s\n", SDL_GetError());
        return 0;
    }
    return 1;
}

// WAVEFORMATEX : wFormatTag, nChannels, nSamplesPerSec, nAvgBytesPerSec, nBlockAlign, wBitsPerSample.
static int read_format(uint32_t format, SDL_AudioSpec *spec, uint32_t *bytes_per_second, uint32_t *block_align) {
    if (!format) return 0;
    uint16_t tag = R16(format), channels = R16(format + 2), bits = R16(format + 14);
    uint32_t rate = R32(format + 4);
    if ((tag != WAVE_FORMAT_PCM && tag != 0xfffe) || !channels || channels > 8 || rate < 1000 || rate > 192000) return 0;
    if (bits != 8 && bits != 16) return 0;
    SDL_zero(*spec);
    spec->freq = (int)rate;
    spec->format = bits == 8 ? AUDIO_U8 : AUDIO_S16LSB;
    spec->channels = (Uint8)channels;
    spec->samples = 1024;
    *block_align = channels * bits / 8u;
    *bytes_per_second = rate * *block_align;
    return 1;
}

static void w_waveOutOpen(CPU *c) {
    uint32_t out = ARG(0), format = ARG(2), callback = ARG(3), instance = ARG(4), flags = ARG(5);
    SDL_AudioSpec want;
    uint32_t bytes_per_second, block_align;
    if (!read_format(format, &want, &bytes_per_second, &block_align)) RET(WAVERR_BADFORMAT);
    if (flags & WAVE_FORMAT_QUERY) RET(MMSYSERR_NOERROR);
    if (!out) RET(MMSYSERR_INVALPARAM);
    // Ouvrir le périphérique SDL peut attendre son thread audio : sans le verrou invité.
    unsigned saved = rt_guest_suspend();
    SDL_AudioDeviceID device = audio_ready() ? SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0) : 0;
    if (device) SDL_PauseAudioDevice(device, 0);
    rt_guest_resume(saved);
    if (!device) {
        fprintf(stderr, "[win] waveOutOpen: %s\n", SDL_GetError());
        RET(MMSYSERR_NODRIVER);
    }
    WaveOut *w = calloc(1, sizeof(*w));
    if (!w) { SDL_CloseAudioDevice(device); RET(MMSYSERR_NOMEM); }
    pthread_mutex_lock(&devices_lock);
    unsigned slot = 0;
    while (slot < sizeof(devices) / sizeof(*devices) && devices[slot]) ++slot;
    if (slot == sizeof(devices) / sizeof(*devices)) {
        pthread_mutex_unlock(&devices_lock);
        SDL_CloseAudioDevice(device); free(w);
        RET(MMSYSERR_NOMEM);
    }
    devices[slot] = w;
    pthread_mutex_unlock(&devices_lock);
    pthread_mutex_init(&w->lock, NULL);
    w->handle = WAVE_HANDLE_BASE + slot;
    w->callback = callback; w->instance = instance; w->mode = flags;
    w->device = device; w->bytes_per_second = bytes_per_second; w->block_align = block_align;
    pthread_create(&w->thread, NULL, completion_thread, w);
    W32(out, w->handle);
    fprintf(stderr, "[win] waveOutOpen: %d Hz, %u channel(s), %u bit, callback mode %#x\n", want.freq,
            want.channels, (unsigned)(want.format & 0xff), flags & CALLBACK_TYPEMASK);
    if ((flags & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION) notify(w, c, WOM_OPEN, 0);
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutClose(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    if (!w) RET(MMSYSERR_INVALHANDLE);
    pthread_mutex_lock(&w->lock);
    int busy = w->count != 0;
    pthread_mutex_unlock(&w->lock);
    if (busy && SDL_GetQueuedAudioSize(w->device)) RET(WAVERR_STILLPLAYING);
    __atomic_store_n(&w->stop, 1, __ATOMIC_RELEASE);
    unsigned saved = rt_guest_suspend();   // le thread peut attendre le verrou invité
    pthread_join(w->thread, NULL);
    SDL_CloseAudioDevice(w->device);
    rt_guest_resume(saved);
    if ((w->mode & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION) notify(w, c, WOM_CLOSE, 0);
    pthread_mutex_lock(&devices_lock);
    devices[w->handle - WAVE_HANDLE_BASE] = NULL;
    pthread_mutex_unlock(&devices_lock);
    pthread_mutex_destroy(&w->lock);
    free(w);
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutPrepareHeader(CPU *c) {
    uint32_t header = ARG(1);
    if (!device_of(ARG(0))) RET(MMSYSERR_INVALHANDLE);
    if (!header || ARG(2) < 32) RET(MMSYSERR_INVALPARAM);
    W32(header + 16, R32(header + 16) | WHDR_PREPARED);
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutUnprepareHeader(CPU *c) {
    uint32_t header = ARG(1);
    if (!device_of(ARG(0))) RET(MMSYSERR_INVALHANDLE);
    if (!header || ARG(2) < 32) RET(MMSYSERR_INVALPARAM);
    if (R32(header + 16) & WHDR_INQUEUE) RET(WAVERR_STILLPLAYING);
    W32(header + 16, R32(header + 16) & ~(uint32_t)WHDR_PREPARED);
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutWrite(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    uint32_t header = ARG(1);
    if (!w) RET(MMSYSERR_INVALHANDLE);
    if (!header || ARG(2) < 32) RET(MMSYSERR_INVALPARAM);
    uint32_t flags = R32(header + 16);
    if (!(flags & WHDR_PREPARED)) RET(WAVERR_UNPREPARED);
    if (flags & WHDR_INQUEUE) RET(WAVERR_STILLPLAYING);
    uint32_t data = R32(header), length = R32(header + 4);
    length -= length % (w->block_align ? w->block_align : 1);
    pthread_mutex_lock(&w->lock);
    if (w->count == MAX_PENDING) { pthread_mutex_unlock(&w->lock); RET(MMSYSERR_NOMEM); }
    W32(header + 16, (flags & ~(uint32_t)WHDR_DONE) | WHDR_INQUEUE);
    if (length && SDL_QueueAudio(w->device, rt_span(c, data, length), length) == 0) w->queued += length;
    w->pending[(w->head + w->count) % MAX_PENDING] = (Pending){header, w->queued};
    ++w->count;
    pthread_mutex_unlock(&w->lock);
    RET(MMSYSERR_NOERROR);
}

// MMTIME : wType puis l'union (ms, échantillons ou octets).
static void w_waveOutGetPosition(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    uint32_t time = ARG(1);
    if (!w) RET(MMSYSERR_INVALHANDLE);
    if (!time || ARG(2) < 8) RET(MMSYSERR_INVALPARAM);
    pthread_mutex_lock(&w->lock);
    uint64_t played = played_bytes(w) - w->base;
    pthread_mutex_unlock(&w->lock);
    switch (R32(time)) {
    case 1: W32(time + 4, (uint32_t)(played * 1000 / (w->bytes_per_second ? w->bytes_per_second : 1))); break;   // TIME_MS
    case 2: W32(time + 4, (uint32_t)(played / (w->block_align ? w->block_align : 1))); break;                     // TIME_SAMPLES
    default: W32(time, 4); W32(time + 4, (uint32_t)played); break;                                                 // TIME_BYTES
    }
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutReset(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    if (!w) RET(MMSYSERR_INVALHANDLE);
    Pending done[MAX_PENDING];
    unsigned saved = rt_guest_suspend();
    SDL_LockAudioDevice(w->device);
    SDL_ClearQueuedAudio(w->device);
    SDL_UnlockAudioDevice(w->device);
    rt_guest_resume(saved);
    unsigned n = retire(w, done, MAX_PENDING, 1);
    pthread_mutex_lock(&w->lock);
    w->base = w->queued;   // la position repart de 0
    pthread_mutex_unlock(&w->lock);
    for (unsigned i = 0; i < n; ++i) notify(w, c, WOM_DONE, done[i].header);
    RET(MMSYSERR_NOERROR);
}

static void w_waveOutPause(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    if (!w) RET(MMSYSERR_INVALHANDLE);
    SDL_PauseAudioDevice(w->device, 1);
    RET(MMSYSERR_NOERROR);
}
static void w_waveOutRestart(CPU *c) {
    WaveOut *w = device_of(ARG(0));
    if (!w) RET(MMSYSERR_INVALHANDLE);
    SDL_PauseAudioDevice(w->device, 0);
    RET(MMSYSERR_NOERROR);
}

// WAVEOUTCAPSA : wMid, wPid, vDriverVersion, szPname[32], dwFormats, wChannels, wReserved1, dwSupport (52 octets).
static void w_waveOutGetDevCapsA(CPU *c) {
    uint32_t caps = ARG(1), size = ARG(2);
    if (!caps || size < 52) RET(MMSYSERR_INVALPARAM);
    memset(rt_write_span(c, caps, 52), 0, 52);
    W32(caps + 4, 0x0100);
    memcpy(rt_write_span(c, caps + 8, 32), "SDL Audio", 10);
    W32(caps + 40, 0x000fffffu);   // tous les WAVE_FORMAT_* PCM
    W16(caps + 44, 2);
    W32(caps + 48, 0x000cu);       // WAVECAPS_VOLUME | WAVECAPS_LRVOLUME
    RET(MMSYSERR_NOERROR);
}
static void w_waveOutGetNumDevs(CPU *c) { RET(1); }
static void w_waveOutGetID(CPU *c) {
    if (!device_of(ARG(0))) RET(MMSYSERR_INVALHANDLE);
    if (ARG(1)) W32(ARG(1), 0);
    RET(MMSYSERR_NOERROR);
}
static void w_waveOutGetVolume(CPU *c) {
    if (ARG(1)) W32(ARG(1), 0xffffffffu);
    RET(MMSYSERR_NOERROR);
}
static void w_waveOutSetVolume(CPU *c) { RET(MMSYSERR_NOERROR); }

static const WinApi win_audio_api[] = {
    {"winmm!waveOutOpen", w_waveOutOpen, 6}, {"winmm!waveOutClose", w_waveOutClose, 1},
    {"winmm!waveOutPrepareHeader", w_waveOutPrepareHeader, 3}, {"winmm!waveOutUnprepareHeader", w_waveOutUnprepareHeader, 3},
    {"winmm!waveOutWrite", w_waveOutWrite, 3}, {"winmm!waveOutGetPosition", w_waveOutGetPosition, 3},
    {"winmm!waveOutReset", w_waveOutReset, 1}, {"winmm!waveOutPause", w_waveOutPause, 1},
    {"winmm!waveOutRestart", w_waveOutRestart, 1}, {"winmm!waveOutGetDevCapsA", w_waveOutGetDevCapsA, 3},
    {"winmm!waveOutGetNumDevs", w_waveOutGetNumDevs, 0}, {"winmm!waveOutGetID", w_waveOutGetID, 2},
    {"winmm!waveOutGetVolume", w_waveOutGetVolume, 2}, {"winmm!waveOutSetVolume", w_waveOutSetVolume, 2},
};
WIN_TABLE(win_audio_api)
