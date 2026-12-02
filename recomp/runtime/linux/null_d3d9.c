// Direct3D 9 nul pour le test Linux de Portalios (P2_NULL_D3D9=1) : de vrais
// objets COM hôtes, sans rendu, pour faire passer shaderapivk.dll et le pont
// runtime/d3d9.c (conventions MSVC du build Windows) sans GPU ni Metal. Chaque
// méthode inconnue rend S_OK ; celles qui rendent un objet ou une structure
// sont écrites d'après d3d9.h. Les verrous (Lock*) rendent une mémoire
// adressable par l'invité (alloc_app), gardée tant que l'objet vit.
// Compilé seulement par tools/build_linux_test.sh.
#include "d3d9_bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { K_D3D, K_DEVICE, K_TEXTURE, K_CUBE, K_VOLTEX, K_SURFACE, K_VOLUME, K_VB, K_IB, K_SHADER, K_DECL,
       K_QUERY, K_STATEBLOCK, K_SWAPCHAIN, K_COUNT };
#define SLOTS 140
typedef struct Obj {
    void **vtbl;
    int refs, kind;
    uint32_t format, type, usage, pool, width, height, depth, levels, size, fvf, query;
    struct Obj *parent, *sub[6 * 16];   // niveaux (cube : 6 faces × 16)
    void *bits; size_t bits_size;
    uint32_t pitch, slice;
} Obj;

static const D3D9MetalHost *host;
static void *vtables[K_COUNT][SLOTS];
static Obj *device_object, *d3d_object, *backbuffer, *depth, *swapchain;

typedef uintptr_t W;   // mot d'argument (entier ou pointeur, ABI hôte)
static long ok(void) { return 0; }

static Obj *new_obj(int kind) {
    Obj *o = calloc(1, sizeof(*o));
    o->vtbl = vtables[kind]; o->refs = 1; o->kind = kind;
    return o;
}
static uint32_t bytes_per_block(uint32_t format, uint32_t *block) {
    *block = 1;
    switch (format) {
    case 0x31545844: case 0x31495441: *block = 4; return 8;                       // DXT1, ATI1
    case 0x32545844: case 0x33545844: case 0x34545844: case 0x35545844:
    case 0x32495441: *block = 4; return 16;                                        // DXT2-5, ATI2
    case 20: return 3;                                                             // R8G8B8
    case 27: case 28: case 41: case 50: case 52: return 1;
    case 23: case 24: case 25: case 26: case 29: case 30: case 40: case 51: case 60: case 61:
    case 70: case 73: case 80: case 81: case 111: return 2;
    case 36: case 110: case 113: case 115: return 8;
    case 116: return 16;
    default: return 4;
    }
}
static void ensure_bits(Obj *o) {
    if (o->bits) return;
    uint32_t block, bpb = bytes_per_block(o->format, &block);
    uint32_t w = o->width ? o->width : 1, h = o->height ? o->height : 1, d = o->depth ? o->depth : 1;
    o->pitch = (w + block - 1) / block * bpb;
    o->slice = o->pitch * ((h + block - 1) / block);
    o->bits_size = o->size ? o->size : (size_t)o->slice * d;
    if (!o->bits_size) o->bits_size = 16;
    o->bits = host->alloc_app(host->user, o->bits_size, 16);
}
static Obj *surface_of(Obj *parent, uint32_t width, uint32_t height, uint32_t format, int kind) {
    Obj *s = new_obj(kind);
    s->parent = parent; s->width = width ? width : 1; s->height = height ? height : 1; s->depth = 1;
    s->format = format; s->type = kind == K_VOLUME ? 2 : 1;
    if (parent) { s->usage = parent->usage; s->pool = parent->pool; }
    return s;
}

// --- IUnknown -------------------------------------------------------------------
static long u_qi(Obj *self, W iid, void **out) { (void)iid; if (out) *out = self; ++self->refs; return 0; }
static unsigned long u_addref(Obj *self) { return (unsigned long)++self->refs; }
static unsigned long u_release(Obj *self) {
    // Objets enfants (niveaux, faces) : le compte du conteneur.
    if (self->parent && self->kind != K_SWAPCHAIN) return (unsigned long)(self->parent->refs > 1 ? --self->parent->refs : 1);
    if (self->refs > 1) return (unsigned long)--self->refs;
    return 1;   // jamais libéré : le test ne vise pas les fuites
}
static long r_get_device(Obj *self, void **out) { (void)self; *out = device_object; ++device_object->refs; return 0; }
static unsigned long r_get_type(Obj *self) { return self->type; }

// --- IDirect3D9 -----------------------------------------------------------------
static unsigned long d_adapter_count(Obj *self) { (void)self; return 1; }
static long d_identifier(Obj *self, W adapter, W flags, uint8_t *id) {
    (void)self; (void)adapter; (void)flags;
    memset(id, 0, 1104);
    strcpy((char *)id, "nulld3d9");
    strcpy((char *)id + 512, "Portalios null Direct3D 9");
    strcpy((char *)id + 1024, "\\\\.\\DISPLAY1");
    uint32_t *tail = (uint32_t *)(id + 1064);
    tail[0] = 0x106b; tail[1] = 0x0001;   // VendorId Apple, DeviceId
    return 0;
}
// Modes : 1920x1080, ou P2_NULL_D3D9_MODES="667x375,1334x750" (comme mtld3d sur l'iPhone ;
// le mode d'affichage actuel est le dernier).
static uint32_t mode_list[16][2];
static unsigned mode_total;
static void load_modes(void) {
    if (mode_total) return;
    const char *spec = getenv("P2_NULL_D3D9_MODES");
    for (const char *p = spec; p && *p && mode_total < 16;) {
        unsigned w = 0, h = 0;
        if (sscanf(p, "%ux%u", &w, &h) == 2 && w && h) { mode_list[mode_total][0] = w; mode_list[mode_total][1] = h; ++mode_total; }
        const char *comma = strchr(p, ',');
        p = comma ? comma + 1 : "";
    }
    if (!mode_total) { mode_list[0][0] = 1920; mode_list[0][1] = 1080; mode_total = 1; }
}
static unsigned long d_mode_count(Obj *self, W adapter, W format) { (void)self; (void)adapter; (void)format; load_modes(); return mode_total; }
static void fill_mode(uint32_t *mode, unsigned index) {
    load_modes();
    if (index >= mode_total) index = mode_total - 1;
    mode[0] = mode_list[index][0]; mode[1] = mode_list[index][1]; mode[2] = 60; mode[3] = 22;   // X8R8G8B8
}
static long d_enum_modes(Obj *self, W adapter, W format, W index, uint32_t *mode) { (void)self; (void)adapter; (void)format; fill_mode(mode, index); return 0; }
static long d_display_mode(Obj *self, W adapter, uint32_t *mode) { (void)self; (void)adapter; load_modes(); fill_mode(mode, mode_total - 1); return 0; }
static void fill_caps(uint32_t *caps) {
    memset(caps, 0, 304);
    for (int i = 2; i < 22; ++i) caps[i] = 0xffffffffu;   // Caps .. LineCaps : tout
    caps[15] = 0x0001ec05u;   // TextureCaps : sans POW2/SQUAREONLY (restrictions)
    caps[4] = 0x000003a0u;    // Caps3
    caps[0] = 1;                       // D3DDEVTYPE_HAL
    caps[22] = caps[23] = 8192;        // MaxTextureWidth/Height
    caps[24] = 2048; caps[25] = 8192; caps[26] = 8192; caps[27] = 16;   // MaxVolumeExtent, Repeat, Aspect, MaxAnisotropy
    float *f = (float *)caps;
    f[28] = 1e10f; f[29] = -1e8f; f[30] = -1e8f; f[31] = 1e8f; f[32] = 1e8f; f[33] = 0;
    caps[34] = caps[35] = caps[36] = 0xffffffffu;   // StencilCaps, FVFCaps, TextureOpCaps
    caps[35] = 0x00080008u;           // FVFCaps : 8 coordonnées de texture
    caps[37] = 8; caps[38] = 16;       // MaxTextureBlendStages, MaxSimultaneousTextures
    caps[39] = 0xffffffffu; caps[40] = 8; caps[41] = 6; caps[42] = 4; caps[43] = 255;
    f[44] = 256.0f;
    caps[45] = 0x00ffffffu; caps[46] = 0x00ffffffu; caps[47] = 16; caps[48] = 255;
    caps[49] = 0xfffe0300u; caps[50] = 256; caps[51] = 0xffff0300u;   // VS 3.0, 256 constantes, PS 3.0
    f[52] = 65504.0f; caps[53] = 0xffffffffu; f[54] = 0;
    caps[56] = 0; caps[57] = 0; caps[58] = 1; caps[59] = 0x3ff; caps[60] = 4; caps[61] = 0xffffffffu;
    caps[62] = 1; caps[63] = 24; caps[64] = 32; caps[65] = 4;          // VS20Caps
    caps[66] = 0x1f; caps[67] = 24; caps[68] = 32; caps[69] = 4; caps[70] = 512;   // PS20Caps
    caps[71] = 0xffffffffu; caps[72] = 65535; caps[73] = 65535; caps[74] = 32768; caps[75] = 32768;
}
static long d_caps(Obj *self, W adapter, W type, uint32_t *caps) { (void)self; (void)adapter; (void)type; fill_caps(caps); return 0; }
static long d_create_device(Obj *self, W adapter, W type, W window, W flags, uint8_t *params, void **out) {
    (void)self; (void)adapter; (void)type; (void)window; (void)flags;
    uint32_t *p = (uint32_t *)params;
    uint32_t width = p[0] ? p[0] : 1920, height = p[1] ? p[1] : 1080;
    if (!device_object) {
        device_object = new_obj(K_DEVICE);
        swapchain = new_obj(K_SWAPCHAIN); swapchain->parent = device_object;
        backbuffer = surface_of(NULL, width, height, p[2] ? p[2] : 22, K_SURFACE);
        backbuffer->usage = 1;   // D3DUSAGE_RENDERTARGET
        depth = surface_of(NULL, width, height, p[13] ? p[13] : 75, K_SURFACE);   // AutoDepthStencilFormat
        depth->usage = 2;
    }
    fprintf(stderr, "[null-d3d9] CreateDevice %ux%u\n", width, height);
    *out = device_object; ++device_object->refs;
    return 0;
}

// --- IDirect3DDevice9 -------------------------------------------------------------
static unsigned long v_texture_mem(Obj *self) { (void)self; return 1024u << 20; }
static long v_get_direct3d(Obj *self, void **out) { (void)self; *out = d3d_object; ++d3d_object->refs; return 0; }
static long v_creation(Obj *self, uint32_t *params) { (void)self; memset(params, 0, 24); params[1] = 1; return 0; }
static long v_get_backbuffer(Obj *self, W chain, W index, W type, void **out) { (void)self; (void)chain; (void)index; (void)type; *out = backbuffer; ++backbuffer->refs; return 0; }
static long v_get_swapchain(Obj *self, W index, void **out) { (void)self; (void)index; *out = swapchain; ++swapchain->refs; return 0; }
static unsigned long v_swapchain_count(Obj *self) { (void)self; return 1; }
static long v_display_mode(Obj *self, W chain, uint32_t *mode) { (void)self; (void)chain; load_modes(); fill_mode(mode, mode_total - 1); return 0; }
static long v_create_texture(Obj *self, W width, W height, W levels, W usage, W format, W pool, void **out, W shared) {
    (void)self; (void)shared;
    Obj *t = new_obj(K_TEXTURE);
    t->width = (uint32_t)width; t->height = (uint32_t)height; t->format = (uint32_t)format; t->usage = (uint32_t)usage;
    t->pool = (uint32_t)pool; t->type = 3;
    if (getenv("P2_NULL_D3D9_DUMP"))
        fprintf(stderr, "[null-d3d9] CreateTexture %p %ux%u levels %u format %u usage %#x pool %u\n", (void *)t,
                t->width, t->height, (unsigned)levels, t->format, t->usage, t->pool);
    uint32_t n = 1, w = t->width, h = t->height;
    while ((w > 1 || h > 1) && n < 16) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; ++n; }
    t->levels = levels && levels < n ? (uint32_t)levels : n;
    for (uint32_t i = 0; i < t->levels; ++i) {
        uint32_t lw = t->width >> i, lh = t->height >> i;
        t->sub[i] = surface_of(t, lw ? lw : 1, lh ? lh : 1, t->format, K_SURFACE);
    }
    *out = t;
    return 0;
}
static long v_create_volume_texture(Obj *self, W width, W height, W depth_, W levels, W usage, W format, W pool, void **out, W shared) {
    (void)self; (void)shared;
    Obj *t = new_obj(K_VOLTEX);
    t->width = (uint32_t)width; t->height = (uint32_t)height; t->depth = (uint32_t)depth_; t->format = (uint32_t)format;
    t->usage = (uint32_t)usage; t->pool = (uint32_t)pool; t->type = 4; t->levels = levels ? (uint32_t)levels : 1;
    if (t->levels > 16) t->levels = 16;
    for (uint32_t i = 0; i < t->levels; ++i) {
        Obj *v = surface_of(t, t->width >> i, t->height >> i, t->format, K_VOLUME);
        v->depth = (t->depth >> i) ? t->depth >> i : 1;
        t->sub[i] = v;
    }
    *out = t;
    return 0;
}
static long v_create_cube(Obj *self, W edge, W levels, W usage, W format, W pool, void **out, W shared) {
    (void)self; (void)shared;
    Obj *t = new_obj(K_CUBE);
    t->width = t->height = (uint32_t)edge; t->format = (uint32_t)format; t->usage = (uint32_t)usage; t->pool = (uint32_t)pool;
    t->type = 5;
    uint32_t n = 1, w = t->width;
    while (w > 1 && n < 16) { w /= 2; ++n; }
    t->levels = levels && levels < n ? (uint32_t)levels : n;
    for (uint32_t f = 0; f < 6; ++f)
        for (uint32_t i = 0; i < t->levels; ++i) {
            uint32_t lw = t->width >> i;
            t->sub[f * 16 + i] = surface_of(t, lw ? lw : 1, lw ? lw : 1, t->format, K_SURFACE);
        }
    *out = t;
    return 0;
}
static long v_create_buffer(int kind, W length, W usage, W format_or_fvf, W pool, void **out) {
    Obj *b = new_obj(kind);
    b->size = (uint32_t)length; b->usage = (uint32_t)usage; b->pool = (uint32_t)pool; b->type = kind == K_VB ? 6 : 7;
    if (kind == K_VB) { b->fvf = (uint32_t)format_or_fvf; b->format = 100; } else b->format = (uint32_t)format_or_fvf;
    *out = b;
    return 0;
}
static long v_create_vb(Obj *self, W length, W usage, W fvf, W pool, void **out, W shared) { (void)self; (void)shared; return v_create_buffer(K_VB, length, usage, fvf, pool, out); }
static long v_create_ib(Obj *self, W length, W usage, W format, W pool, void **out, W shared) { (void)self; (void)shared; return v_create_buffer(K_IB, length, usage, format, pool, out); }
static long v_create_rt(Obj *self, W width, W height, W format, W ms, W quality, W lockable, void **out, W shared) {
    (void)self; (void)ms; (void)quality; (void)lockable; (void)shared;
    Obj *s = surface_of(NULL, (uint32_t)width, (uint32_t)height, (uint32_t)format, K_SURFACE);
    s->usage = 1; *out = s; return 0;
}
static long v_create_ds(Obj *self, W width, W height, W format, W ms, W quality, W discard, void **out, W shared) {
    (void)self; (void)ms; (void)quality; (void)discard; (void)shared;
    Obj *s = surface_of(NULL, (uint32_t)width, (uint32_t)height, (uint32_t)format, K_SURFACE);
    s->usage = 2; *out = s; return 0;
}
static long v_create_offscreen(Obj *self, W width, W height, W format, W pool, void **out, W shared) {
    (void)self; (void)shared;
    Obj *s = surface_of(NULL, (uint32_t)width, (uint32_t)height, (uint32_t)format, K_SURFACE);
    s->pool = (uint32_t)pool; *out = s; return 0;
}
static long v_get_rt(Obj *self, W index, void **out) { (void)self; *out = index ? NULL : backbuffer; if (*out) ++backbuffer->refs; return index ? 0x8876086cL : 0; }
static long v_get_ds(Obj *self, void **out) { (void)self; *out = depth; ++depth->refs; return 0; }
static long v_create_simple(int kind, void **out) { *out = new_obj(kind); return 0; }
static long v_create_stateblock(Obj *self, W type, void **out) { (void)self; (void)type; return v_create_simple(K_STATEBLOCK, out); }
static long v_end_stateblock(Obj *self, void **out) { (void)self; return v_create_simple(K_STATEBLOCK, out); }
static long v_create_decl(Obj *self, W elements, void **out) { (void)self; (void)elements; return v_create_simple(K_DECL, out); }
static long v_create_shader(Obj *self, W function, void **out) { (void)self; (void)function; return v_create_simple(K_SHADER, out); }
static long v_get_null(Obj *self, W a, void **out) { (void)self; (void)a; *out = NULL; return 0; }
static long v_get_null0(Obj *self, void **out) { (void)self; *out = NULL; return 0; }
static long v_get_stream(Obj *self, W stream, void **out, uint32_t *offset, uint32_t *stride) { (void)self; (void)stream; *out = NULL; *offset = 0; *stride = 0; return 0; }
static long v_get_state(Obj *self, W a, uint32_t *value) { (void)self; (void)a; *value = 0; return 0; }
static long v_get_state2(Obj *self, W a, W b, uint32_t *value) { (void)self; (void)a; (void)b; *value = 0; return 0; }
static long v_create_query(Obj *self, W type, void **out) {
    (void)self;
    if (!out) return 0;   // sonde de prise en charge
    Obj *q = new_obj(K_QUERY); q->query = (uint32_t)type; *out = q; return 0;
}
static long v_raster(Obj *self, W chain, uint32_t *status) { (void)self; (void)chain; status[0] = 1; status[1] = 0; return 0; }
static long v_get_viewport(Obj *self, uint32_t *vp) { (void)self; vp[0] = vp[1] = 0; vp[2] = backbuffer->width; vp[3] = backbuffer->height; ((float *)vp)[4] = 0; ((float *)vp)[5] = 1; return 0; }

// --- Textures, surfaces, volumes, tampons --------------------------------------------
static unsigned long t_level_count(Obj *self) { return self->levels; }
static void surface_desc(Obj *s, uint32_t *desc) {
    desc[0] = s->format; desc[1] = 1; desc[2] = s->usage; desc[3] = s->pool; desc[4] = 0; desc[5] = 0; desc[6] = s->width; desc[7] = s->height;
}
static long t_level_desc(Obj *self, W level, uint32_t *desc) {
    if (level >= self->levels) return 0x8876086cL;
    surface_desc(self->sub[level], desc); return 0;
}
static long t_surface_level(Obj *self, W level, void **out) {
    if (level >= self->levels) return 0x8876086cL;
    *out = self->sub[level]; ++self->refs; return 0;
}
// rect (RECT hôte : left, top, right, bottom) : pBits pointe sur son coin, comme D3D9.
static long lock_rect_at(Obj *s, uint8_t *locked, W rect) {
    ensure_bits(s);
    uint8_t *bits = s->bits;
    if (rect) {
        const int32_t *r = (const int32_t *)rect;
        uint32_t block, bpb = bytes_per_block(s->format, &block);
        bits += (size_t)(r[1] / (int32_t)block) * s->pitch + (size_t)(r[0] / (int32_t)block) * bpb;
    }
    *(int32_t *)locked = (int32_t)s->pitch; *(void **)(locked + 8) = bits; return 0;
}
static long lock_rect(Obj *s, uint8_t *locked) { return lock_rect_at(s, locked, 0); }
static long t_lock(Obj *self, W level, uint8_t *locked, W rect, W flags) { (void)flags; return level < self->levels ? lock_rect_at(self->sub[level], locked, rect) : 0x8876086cL; }
// P2_NULL_D3D9_DUMP=dossier : niveau 0 des textures d'au moins 128x128 écrit à chaque
// UnlockRect (<objet>_<l>x<h>_<format>.raw, dernier contenu), pour examiner sur
// Linux ce que le moteur envoie au GPU (lightmaps, textures décompressées).
static void dump_level(Obj *s) {
    static const char *dir; static int checked;
    if (!checked) { dir = getenv("P2_NULL_D3D9_DUMP"); checked = 1; }
    if (!dir || !s || !s->bits || s->width < 128 || s->height < 128) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%p_%ux%u_%u.raw", dir, (void *)s, s->width, s->height, s->format);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(s->bits, 1, s->bits_size, f); fclose(f); }
}
static long t_unlock(Obj *self, W level) { if (level == 0 && level < self->levels) dump_level(self->sub[level]); return 0; }
static long s_unlock(Obj *self) { if (!self->parent || self->parent->sub[0] == self) dump_level(self); return 0; }
// P2_NULL_D3D9_NO_DXT=1 : DXT1-5, ATI1/2 refusés (comme mtld3d sur un A13 sans BC).
static long d_check_format(Obj *self, W adapter, W type, W adapter_format, W usage, W rtype, W format) {
    (void)self; (void)adapter; (void)type; (void)adapter_format;
    static int no_dxt = -1;
    if (no_dxt < 0) { const char *e = getenv("P2_NULL_D3D9_NO_DXT"); no_dxt = e && *e == '1'; }
    uint32_t f = (uint32_t)format;
    long answer = no_dxt && (f == 0x31545844 || f == 0x32545844 || f == 0x33545844 || f == 0x34545844 || f == 0x35545844
                             || f == 0x31495441 || f == 0x32495441) ? 0x8876086aL : 0;   // D3DERR_NOTAVAILABLE
    if (getenv("P2_NULL_D3D9_STATS") && (usage & 0x50000))   // questions sRGB (lecture 0x10000, écriture 0x40000)
        fprintf(stderr, "[null-d3d9] CheckDeviceFormat usage %#lx rtype %lu format %#x -> %s\n", (unsigned long)usage,
                (unsigned long)rtype, f, answer ? "NOTAVAILABLE" : "OK");
    return answer;
}
// P2_NULL_D3D9_STATS=1 : première apparition de chaque valeur des états sRGB
// (D3DRS_SRGBWRITEENABLE 194, D3DSAMP_SRGBTEXTURE 11), pour voir le chemin de rendu choisi.
static void note_state(const char *what, unsigned long value) {
    static char seen[8][48]; static int count;
    if (!getenv("P2_NULL_D3D9_STATS")) return;
    char key[48]; snprintf(key, sizeof(key), "%s=%lu", what, value);
    for (int i = 0; i < count; ++i) if (!strcmp(seen[i], key)) return;
    if (count < 8) snprintf(seen[count++], sizeof(seen[0]), "%s", key);
    fprintf(stderr, "[null-d3d9] first %s\n", key);
}
static long v_set_render_state(Obj *self, W state, W value) { (void)self; if (state == 194) note_state("SRGBWRITEENABLE", (unsigned long)value); return 0; }
static long v_set_sampler_state(Obj *self, W sampler, W type, W value) { (void)self; (void)sampler; if (type == 11) note_state("SRGBTEXTURE", (unsigned long)value); return 0; }
static long c_surface(Obj *self, W face, W level, void **out) { *out = self->sub[face * 16 + level]; ++self->refs; return 0; }
static long c_lock(Obj *self, W face, W level, uint8_t *locked, W rect, W flags) { (void)rect; (void)flags; return lock_rect(self->sub[face * 16 + level], locked); }
static long c_unlock(Obj *self, W face, W level) { (void)self; (void)face; (void)level; return 0; }
static long vt_level_desc(Obj *self, W level, uint32_t *desc) {
    Obj *v = self->sub[level];
    desc[0] = v->format; desc[1] = 2; desc[2] = v->usage; desc[3] = v->pool; desc[4] = v->width; desc[5] = v->height; desc[6] = v->depth; return 0;
}
static long vt_volume_level(Obj *self, W level, void **out) { *out = self->sub[level]; ++self->refs; return 0; }
static long lock_box(Obj *v, uint8_t *locked) {
    ensure_bits(v);
    ((int32_t *)locked)[0] = (int32_t)v->pitch; ((int32_t *)locked)[1] = (int32_t)v->slice; *(void **)(locked + 8) = v->bits; return 0;
}
static long vt_lock(Obj *self, W level, uint8_t *locked, W box, W flags) { (void)box; (void)flags; return lock_box(self->sub[level], locked); }
static long s_container(Obj *self, W iid, void **out) { (void)iid; if (!self->parent) { *out = NULL; return 0x80004002L; } *out = self->parent; ++self->parent->refs; return 0; }
static long s_desc(Obj *self, uint32_t *desc) { surface_desc(self, desc); return 0; }
static long s_lock(Obj *self, uint8_t *locked, W rect, W flags) { (void)flags; return lock_rect_at(self, locked, rect); }
static long vol_desc(Obj *self, uint32_t *desc) {
    desc[0] = self->format; desc[1] = 2; desc[2] = self->usage; desc[3] = self->pool; desc[4] = self->width; desc[5] = self->height; desc[6] = self->depth; return 0;
}
static long vol_lock(Obj *self, uint8_t *locked, W box, W flags) { (void)box; (void)flags; return lock_box(self, locked); }
static long b_lock(Obj *self, W offset, W size, void **data, W flags) {
    (void)size; (void)flags; ensure_bits(self);
    *data = (uint8_t *)self->bits + (offset < self->bits_size ? offset : 0); return 0;
}
static long b_desc(Obj *self, uint32_t *desc) {
    desc[0] = self->format; desc[1] = self->type; desc[2] = self->usage; desc[3] = self->pool; desc[4] = self->size;
    if (self->kind == K_VB) desc[5] = self->fvf;
    return 0;
}
static long sh_function(Obj *self, void *data, uint32_t *size) { (void)self; (void)data; *size = 0; return 0; }
static unsigned long q_type(Obj *self) { return self->query; }
static unsigned long q_size(Obj *self) { return self->query == 9 ? 4 : 8; }
static long q_data(Obj *self, uint8_t *data, W size, W flags) {
    (void)self; (void)flags;
    if (data && size) memset(data, 0, size);
    if (data && size >= 4 && self->query == 9) *(uint32_t *)data = 1000;   // occlusion : pixels visibles
    return 0;
}
static long sc_present(Obj *self, W a, W b, W c, W d, W e) { (void)self; (void)a; (void)b; (void)c; (void)d; (void)e; return 0; }
static long sc_backbuffer(Obj *self, W index, W type, void **out) { (void)self; (void)index; (void)type; *out = backbuffer; ++backbuffer->refs; return 0; }
static long sc_mode(Obj *self, uint32_t *mode) { (void)self; load_modes(); fill_mode(mode, mode_total - 1); return 0; }
static long sc_params(Obj *self, uint8_t *params) {
    (void)self; memset(params, 0, 64);
    uint32_t *p = (uint32_t *)params; p[0] = backbuffer->width; p[1] = backbuffer->height; p[2] = backbuffer->format; p[3] = 1;
    return 0;
}

// --- tables ---------------------------------------------------------------------
static int slot_of(const char *name) {
    for (unsigned i = 0; i < rt_d3d9_method_count; ++i)
        if (!strcmp(rt_d3d9_methods[i].name, name)) return rt_d3d9_methods[i].slot;
    fprintf(stderr, "[null-d3d9] unknown method %s\n", name);
    abort();
}
#define SET(kind, name, fn) (vtables[kind][slot_of(name)] = (void *)(fn))
static void build(void) {
    for (int k = 0; k < K_COUNT; ++k)
        for (int s = 0; s < SLOTS; ++s) vtables[k][s] = (void *)ok;
    for (int k = 0; k < K_COUNT; ++k) {
        SET(k, "IUnknown::QueryInterface", u_qi); SET(k, "IUnknown::AddRef", u_addref); SET(k, "IUnknown::Release", u_release);
    }
    int resources[] = {K_TEXTURE, K_CUBE, K_VOLTEX, K_SURFACE, K_VB, K_IB};
    for (unsigned i = 0; i < sizeof(resources) / sizeof(*resources); ++i) {
        SET(resources[i], "IDirect3DResource9::GetDevice", r_get_device);
        SET(resources[i], "IDirect3DResource9::GetType", r_get_type);
    }
    SET(K_D3D, "IDirect3D9::GetAdapterCount", d_adapter_count);
    SET(K_D3D, "IDirect3D9::GetAdapterIdentifier", d_identifier);
    SET(K_D3D, "IDirect3D9::GetAdapterModeCount", d_mode_count);
    SET(K_D3D, "IDirect3D9::EnumAdapterModes", d_enum_modes);
    SET(K_D3D, "IDirect3D9::GetAdapterDisplayMode", d_display_mode);
    SET(K_D3D, "IDirect3D9::GetDeviceCaps", d_caps);
    SET(K_D3D, "IDirect3D9::CheckDeviceFormat", d_check_format);
    SET(K_DEVICE, "IDirect3DDevice9::SetRenderState", v_set_render_state);
    SET(K_DEVICE, "IDirect3DDevice9::SetSamplerState", v_set_sampler_state);
    SET(K_D3D, "IDirect3D9::CreateDevice", d_create_device);
    SET(K_DEVICE, "IDirect3DDevice9::GetAvailableTextureMem", v_texture_mem);
    SET(K_DEVICE, "IDirect3DDevice9::GetDirect3D", v_get_direct3d);
    SET(K_DEVICE, "IDirect3DDevice9::GetDisplayMode", v_display_mode);
    SET(K_DEVICE, "IDirect3DDevice9::GetCreationParameters", v_creation);
    SET(K_DEVICE, "IDirect3DDevice9::GetSwapChain", v_get_swapchain);
    SET(K_DEVICE, "IDirect3DDevice9::GetNumberOfSwapChains", v_swapchain_count);
    SET(K_DEVICE, "IDirect3DDevice9::GetBackBuffer", v_get_backbuffer);
    SET(K_DEVICE, "IDirect3DDevice9::GetRasterStatus", v_raster);
    SET(K_DEVICE, "IDirect3DDevice9::CreateTexture", v_create_texture);
    SET(K_DEVICE, "IDirect3DDevice9::CreateVolumeTexture", v_create_volume_texture);
    SET(K_DEVICE, "IDirect3DDevice9::CreateCubeTexture", v_create_cube);
    SET(K_DEVICE, "IDirect3DDevice9::CreateVertexBuffer", v_create_vb);
    SET(K_DEVICE, "IDirect3DDevice9::CreateIndexBuffer", v_create_ib);
    SET(K_DEVICE, "IDirect3DDevice9::CreateRenderTarget", v_create_rt);
    SET(K_DEVICE, "IDirect3DDevice9::CreateDepthStencilSurface", v_create_ds);
    SET(K_DEVICE, "IDirect3DDevice9::CreateOffscreenPlainSurface", v_create_offscreen);
    SET(K_DEVICE, "IDirect3DDevice9::GetRenderTarget", v_get_rt);
    SET(K_DEVICE, "IDirect3DDevice9::GetDepthStencilSurface", v_get_ds);
    SET(K_DEVICE, "IDirect3DDevice9::GetViewport", v_get_viewport);
    SET(K_DEVICE, "IDirect3DDevice9::CreateStateBlock", v_create_stateblock);
    SET(K_DEVICE, "IDirect3DDevice9::EndStateBlock", v_end_stateblock);
    SET(K_DEVICE, "IDirect3DDevice9::GetTexture", v_get_null);
    SET(K_DEVICE, "IDirect3DDevice9::GetRenderState", v_get_state);
    SET(K_DEVICE, "IDirect3DDevice9::GetSamplerState", v_get_state2);
    SET(K_DEVICE, "IDirect3DDevice9::GetTextureStageState", v_get_state2);
    SET(K_DEVICE, "IDirect3DDevice9::CreateVertexDeclaration", v_create_decl);
    SET(K_DEVICE, "IDirect3DDevice9::GetVertexDeclaration", v_get_null0);
    SET(K_DEVICE, "IDirect3DDevice9::CreateVertexShader", v_create_shader);
    SET(K_DEVICE, "IDirect3DDevice9::GetVertexShader", v_get_null0);
    SET(K_DEVICE, "IDirect3DDevice9::CreatePixelShader", v_create_shader);
    SET(K_DEVICE, "IDirect3DDevice9::GetPixelShader", v_get_null0);
    SET(K_DEVICE, "IDirect3DDevice9::GetStreamSource", v_get_stream);
    SET(K_DEVICE, "IDirect3DDevice9::GetIndices", v_get_null0);
    SET(K_DEVICE, "IDirect3DDevice9::CreateQuery", v_create_query);
    int textures[] = {K_TEXTURE, K_CUBE, K_VOLTEX};
    for (unsigned i = 0; i < 3; ++i) SET(textures[i], "IDirect3DBaseTexture9::GetLevelCount", t_level_count);
    SET(K_TEXTURE, "IDirect3DTexture9::GetLevelDesc", t_level_desc);
    SET(K_TEXTURE, "IDirect3DTexture9::GetSurfaceLevel", t_surface_level);
    SET(K_TEXTURE, "IDirect3DTexture9::LockRect", t_lock);
    SET(K_TEXTURE, "IDirect3DTexture9::UnlockRect", t_unlock);
    SET(K_SURFACE, "IDirect3DSurface9::UnlockRect", s_unlock);
    SET(K_CUBE, "IDirect3DCubeTexture9::GetLevelDesc", t_level_desc);
    SET(K_CUBE, "IDirect3DCubeTexture9::GetCubeMapSurface", c_surface);
    SET(K_CUBE, "IDirect3DCubeTexture9::LockRect", c_lock);
    SET(K_CUBE, "IDirect3DCubeTexture9::UnlockRect", c_unlock);
    SET(K_VOLTEX, "IDirect3DVolumeTexture9::GetLevelDesc", vt_level_desc);
    SET(K_VOLTEX, "IDirect3DVolumeTexture9::GetVolumeLevel", vt_volume_level);
    SET(K_VOLTEX, "IDirect3DVolumeTexture9::LockBox", vt_lock);
    SET(K_SURFACE, "IDirect3DSurface9::GetContainer", s_container);
    SET(K_SURFACE, "IDirect3DSurface9::GetDesc", s_desc);
    SET(K_SURFACE, "IDirect3DSurface9::LockRect", s_lock);
    SET(K_VOLUME, "IDirect3DVolume9::GetDesc", vol_desc);
    SET(K_VOLUME, "IDirect3DVolume9::LockBox", vol_lock);
    SET(K_VOLUME, "IDirect3DVolume9::GetContainer", s_container);
    SET(K_VB, "IDirect3DVertexBuffer9::Lock", b_lock);
    SET(K_VB, "IDirect3DVertexBuffer9::GetDesc", b_desc);
    SET(K_IB, "IDirect3DIndexBuffer9::Lock", b_lock);
    SET(K_IB, "IDirect3DIndexBuffer9::GetDesc", b_desc);
    SET(K_SHADER, "IDirect3DVertexShader9::GetFunction", sh_function);
    SET(K_QUERY, "IDirect3DQuery9::GetType", q_type);
    SET(K_QUERY, "IDirect3DQuery9::GetDataSize", q_size);
    SET(K_QUERY, "IDirect3DQuery9::GetData", q_data);
    SET(K_SWAPCHAIN, "IDirect3DSwapChain9::Present", sc_present);
    SET(K_SWAPCHAIN, "IDirect3DSwapChain9::GetBackBuffer", sc_backbuffer);
    SET(K_SWAPCHAIN, "IDirect3DSwapChain9::GetDisplayMode", sc_mode);
    SET(K_SWAPCHAIN, "IDirect3DSwapChain9::GetPresentParameters", sc_params);
    SET(K_SWAPCHAIN, "IDirect3DSwapChain9::GetDevice", r_get_device);
}

static long v_device_caps(Obj *self, uint32_t *caps) { (void)self; fill_caps(caps); return 0; }

static int null_init(const D3D9MetalHost *given) { host = given; return 0; }
static void *null_create(unsigned sdk) {
    (void)sdk;
    if (!d3d_object) d3d_object = new_obj(K_D3D);
    ++d3d_object->refs;
    return d3d_object;
}

__attribute__((constructor)) static void null_d3d9_register(void) {
    const char *wanted = getenv("P2_NULL_D3D9");
    if (!wanted || strcmp(wanted, "1")) return;
    build();
    vtables[K_DEVICE][slot_of("IDirect3DDevice9::GetDeviceCaps")] = (void *)v_device_caps;
    rt_d3d9_set_library(null_init, null_create);
    fprintf(stderr, "[null-d3d9] null Direct3D 9 registered\n");
}
