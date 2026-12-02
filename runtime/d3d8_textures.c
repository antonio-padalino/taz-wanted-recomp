/* HD texture replacement (and dumping, to make the replacements).
 *
 * The game fills its textures (managed pool, one mip level, mostly A1R5G5B5) with
 * LockRect/UnlockRect. After every upload of a level-0 surface the runtime hashes the pixels
 * (format, size and the rows without pitch padding, FNV-1a 64-bit):
 *
 *   - [graphics] dump_textures = 1 (default; RECOMP_TEX_DUMP=0/1): new ones are saved as
 *     game/textures/dump/<hash>.bin (16-byte header "TZTX", width, height, D3DFORMAT, then the
 *     packed rows) - tools/hd_textures.py turns them into PNGs for an upscaler;
 *   - [graphics] hd_textures = 1 (default): if game/textures/hd/<hash>.dds exists (32-bit BGRA
 *     with mip levels, written by tools/hd_textures.py), it is loaded into its own texture and
 *     attached to the game's texture wrapper (ComObj.alt). SetTexture binds the HD texture; every
 *     other method (level sizes, locks) still reaches the original, so the game never sees a
 *     different size. Re-uploads re-hash: different contents drop or switch the replacement.
 *
 * Loaded HD textures are cached by hash (identical textures are created repeatedly); entries
 * nobody else references are evicted once the cache holds more than CACHE_LIMIT bytes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d8_shim.h"

#define CACHE_LIMIT (768u << 20)

static int hd_on = -1, dump_on;
static uint64_t *hd_hashes;                 /* sorted hashes of the .dds files in game/textures/hd */
static size_t n_hd;

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void init(void) {
    hd_on = d3d8_graphics_setting("hd_textures", "RECOMP_HD_TEXTURES", 1);
    dump_on = d3d8_graphics_setting("dump_textures", "RECOMP_TEX_DUMP", 1);   /* playing collects them */
    if (dump_on) {
        CreateDirectoryA("game\\textures", NULL);
        CreateDirectoryA("game\\textures\\dump", NULL);
    }
    if (!hd_on) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("game\\textures\\hd\\*.dds", &fd);
    size_t cap = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            uint64_t v;
            if (sscanf(fd.cFileName, "%16llx", (unsigned long long *)&v) != 1) continue;
            if (n_hd == cap) hd_hashes = realloc(hd_hashes, (cap = cap ? cap * 2 : 1024) * sizeof *hd_hashes);
            hd_hashes[n_hd++] = v;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(hd_hashes, n_hd, sizeof *hd_hashes, cmp_u64);
    logf_("[tex] %zu HD textures in game/textures/hd\n", n_hd);
}

static int have_hd(uint64_t hash) {
    return n_hd && bsearch(&hash, hd_hashes, n_hd, sizeof *hd_hashes, cmp_u64) != NULL;
}

static uint32_t bytes_per_pixel(D3DFORMAT f) {
    switch (f) {
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: return 4;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: return 2;
    default: return 0;                      /* compressed / palettised / other: not handled */
    }
}

/* ---------------------------------------------------------------- cache */

typedef struct { uint64_t hash; IDirect3DTexture8 *tex; uint32_t bytes; } CacheEntry;
static CacheEntry *cache;
static size_t n_cache, cap_cache;
static uint64_t cache_bytes;

static void cache_evict(uint32_t need) {          /* make room for need more bytes */
    for (size_t i = 0; i < n_cache && cache_bytes + need > CACHE_LIMIT;) {
        IDirect3DTexture8 *t = cache[i].tex;
        ULONG refs = t->lpVtbl->AddRef(t);
        t->lpVtbl->Release(t);
        if (refs == 2) {                    /* only the cache (and our probe) hold it */
            t->lpVtbl->Release(t);
            cache_bytes -= cache[i].bytes;
            cache[i] = cache[--n_cache];
        } else {
            i++;
        }
    }
}

/* DDS: "DDS " + 124-byte header; we only write/read uncompressed 32-bit BGRA with mips */
static IDirect3DTexture8 *load_dds(IDirect3DDevice8 *dev, uint64_t hash, uint32_t *bytes_out) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "game\\textures\\hd\\%016llx.dds", (unsigned long long)hash);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint32_t hd[32];
    IDirect3DTexture8 *t = NULL;
    if (fread(hd, 4, 32, f) != 32 || hd[0] != 0x20534444u || hd[22] != 32 || hd[23] != 0x00FF0000u) {
        logf_("[tex] %s: not a 32-bit BGRA DDS\n", path);
        fclose(f);
        return NULL;
    }
    uint32_t h = hd[3], w = hd[4], levels = hd[7] ? hd[7] : 1;
    if (FAILED(dev->lpVtbl->CreateTexture(dev, w, h, levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t))) {
        fclose(f);
        return NULL;
    }
    uint32_t total = 0;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        D3DLOCKED_RECT lr;
        if (FAILED(t->lpVtbl->LockRect(t, l, &lr, NULL, 0))) break;
        for (uint32_t y = 0; y < lh; y++)
            if (fread((uint8_t *)lr.pBits + (size_t)y * lr.Pitch, 4, lw, f) != lw) break;
        t->lpVtbl->UnlockRect(t, l);
        total += lw * lh * 4;
    }
    fclose(f);
    *bytes_out = total;
    return t;
}

static IDirect3DTexture8 *get_hd(IDirect3DDevice8 *dev, uint64_t hash) {
    for (size_t i = 0; i < n_cache; i++)
        if (cache[i].hash == hash) return cache[i].tex;
    uint32_t bytes = 0;
    IDirect3DTexture8 *t = load_dds(dev, hash, &bytes);
    if (!t) return NULL;
    /* evict before inserting: the new texture is referenced only by the cache until the caller
     * attaches it, and would look unused */
    if (cache_bytes + bytes > CACHE_LIMIT) cache_evict(bytes);
    if (n_cache == cap_cache) cache = realloc(cache, (cap_cache = cap_cache ? cap_cache * 2 : 256) * sizeof *cache);
    cache[n_cache++] = (CacheEntry){hash, t, bytes};
    cache_bytes += bytes;
    return t;
}

/* ---------------------------------------------------------------- hashes by host texture
 * (for RECOMP_TEX_LOG=N: log every SetTexture of frame N with the texture's hash) */
#define HASH_SLOTS 16384
static struct { void *tex; uint64_t hash; } hashes[HASH_SLOTS];

static void remember_hash(void *tex, uint64_t h) {
    uint32_t i = (uint32_t)(((uintptr_t)tex >> 4) * 2654435761u) % HASH_SLOTS;
    for (int n = 0; n < HASH_SLOTS && hashes[i].tex && hashes[i].tex != tex; n++) i = (i + 1) % HASH_SLOTS;
    hashes[i].tex = tex;
    hashes[i].hash = h;
}

static uint64_t hash_of(void *tex) {
    uint32_t i = (uint32_t)(((uintptr_t)tex >> 4) * 2654435761u) % HASH_SLOTS;
    for (int n = 0; n < HASH_SLOTS && hashes[i].tex; n++, i = (i + 1) % HASH_SLOTS)
        if (hashes[i].tex == tex) return hashes[i].hash;
    return 0;
}

/* ---------------------------------------------------------------- uploads */

static void dump(uint64_t hash, const D3DSURFACE_DESC *d, const D3DLOCKED_RECT *lr, uint32_t row) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "game\\textures\\dump\\%016llx.bin", (unsigned long long)hash);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t hdr[4] = {0x58545A54u /* "TZTX" */, d->Width, d->Height, (uint32_t)d->Format};
    fwrite(hdr, 4, 4, f);
    for (uint32_t y = 0; y < d->Height; y++) fwrite((const uint8_t *)lr->pBits + (size_t)y * lr->Pitch, 1, row, f);
    fclose(f);
}

void d3d8_texture_uploaded(IDirect3DTexture8 *tex) {
    if (hd_on < 0) init();
    if (!hd_on && !dump_on) return;
    D3DSURFACE_DESC d;
    if (FAILED(tex->lpVtbl->GetLevelDesc(tex, 0, &d)) || d.Pool == D3DPOOL_DEFAULT) return;
    uint32_t bpp = bytes_per_pixel(d.Format), row = d.Width * bpp;
    if (!bpp) return;
    D3DLOCKED_RECT lr;
    if (FAILED(tex->lpVtbl->LockRect(tex, 0, &lr, NULL, D3DLOCK_READONLY))) return;
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t key[3] = {d.Width, d.Height, (uint32_t)d.Format};
    for (int i = 0; i < 12; i++) h = (h ^ ((const uint8_t *)key)[i]) * 0x100000001b3ull;
    for (uint32_t y = 0; y < d.Height; y++) {
        const uint8_t *p = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
        for (uint32_t x = 0; x < row; x++) h = (h ^ p[x]) * 0x100000001b3ull;
    }
    if (dump_on) dump(h, &d, &lr, row);
    tex->lpVtbl->UnlockRect(tex, 0);

    remember_hash(tex, h);
    ComObj *o = com_find_host(tex);
    if (!o || !hd_on) return;
    IDirect3DTexture8 *hd = NULL;
    char hex[17];                           /* RECOMP_HD_SKIP=hash,hash,...: keep these original (debugging) */
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
    const char *skip = getenv("RECOMP_HD_SKIP");
    if (have_hd(h) && !(skip && strstr(skip, hex))) {
        IDirect3DDevice8 *dev = NULL;
        tex->lpVtbl->GetDevice(tex, &dev);
        if (dev) {
            hd = get_hd(dev, h);
            dev->lpVtbl->Release(dev);
        }
    }
    if (o->alt == (IUnknown *)hd) return;
    if (o->alt) o->alt->lpVtbl->Release(o->alt);
    if (hd) hd->lpVtbl->AddRef(hd);
    o->alt = (IUnknown *)hd;
}

/* the surface a guest unlocked: level 0 of a texture? */
void d3d8_surface_uploaded(IDirect3DSurface8 *s) {
    if (hd_on < 0) init();
    if (!hd_on && !dump_on) return;
    IDirect3DTexture8 *tex = NULL;
    if (FAILED(s->lpVtbl->GetContainer(s, &IID_IDirect3DTexture8, (void **)&tex)) || !tex) return;
    IDirect3DSurface8 *top = NULL;
    if (SUCCEEDED(tex->lpVtbl->GetSurfaceLevel(tex, 0, &top))) {
        if (top == s) d3d8_texture_uploaded(tex);
        top->lpVtbl->Release(top);
    }
    tex->lpVtbl->Release(tex);
}

int d3d8_hd_textures_on(void) {
    if (hd_on < 0) init();
    return hd_on && n_hd;
}

/* 2D textures (menus, HUD, fonts, loading screens) are listed in game/textures/dump/ui.txt
 * while dumping: tools/hd_textures.py upscales their alpha with the AI too, for crisp letters
 * and icons (3D textures get a smooth alpha upscale, which keeps soft effects soft). */
static void *cur_tex0;                      /* host texture on stage 0 */

/* the engine's character shadow: a 32x32 white blob on black that modulates the ground */
#define BLOB_SHADOW 0x513e288315978d19ull

uint64_t d3d8_tex0_hash(void) { return cur_tex0 ? hash_of(cur_tex0) : 0; }   /* stage 0, 0 = none */
int d3d8_blob_shadow_bound(void) { return cur_tex0 && hash_of(cur_tex0) == BLOB_SHADOW; }

void d3d8_texture_mark_2d(void) {
    static uint64_t seen[4096];
    static int nseen;
    uint64_t h = cur_tex0 ? hash_of(cur_tex0) : 0;
    static int log_frame = -2;
    if (log_frame == -2) log_frame = getenv("RECOMP_TEX_LOG") ? atoi(getenv("RECOMP_TEX_LOG")) : -1;
    if (log_frame >= 0 && g_frame == (uint32_t)log_frame) logf_("[tex] 2D draw with %016llx\n", (unsigned long long)h);
    if (!dump_on || !h) return;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == h) return;
    if (nseen < 4096) seen[nseen++] = h;
    FILE *f = fopen("game\\textures\\dump\\ui.txt", "a");
    if (f) {
        fprintf(f, "%016llx\n", (unsigned long long)h);
        fclose(f);
    }
}

void d3d8_SetTexture(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    ComObj *o = ARG(2) ? com_obj(c, ARG(2)) : NULL;
    if (ARG(1) == 0) cur_tex0 = o ? o->host : NULL;
    IDirect3DBaseTexture8 *t = o ? (IDirect3DBaseTexture8 *)(o->alt && !d3d8_ab_off() ? (void *)o->alt : o->host) : NULL;
    HRESULT r = self->lpVtbl->SetTexture(self, ARG(1), t);
    static int log_frame = -2;
    if (log_frame == -2) log_frame = getenv("RECOMP_TEX_LOG") ? atoi(getenv("RECOMP_TEX_LOG")) : -1;
    if (log_frame >= 0 && g_frame == (uint32_t)log_frame && o)
        logf_("[tex] stage %u: %016llx%s (fn %08X)\n", ARG(1), (unsigned long long)hash_of(o->host),
              o->alt ? " HD" : "", c->cur_fn);
    d3d8_trace(c, "Device8::SetTexture", r);
    RETURN_STDCALL(3, (uint32_t)r);
}
