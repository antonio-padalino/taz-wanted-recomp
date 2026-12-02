/* DirectSound 8: entry point and the methods whose arguments need real translation.
 * Everything else is generated into dsound_thunks.c by tools/gen_com.py.
 * Backend: the host's dsound.dll. RECOMP_NOSOUND=1 reports "no driver" instead. */
#include <stdio.h>
#include <stdlib.h>

#include "dsound_shim.h"

static int trace_all = -1;

void dsound_trace(Ctx *c, const char *method, HRESULT r) {
    static int failures;
    if (trace_all < 0) trace_all = getenv("RECOMP_DS_TRACE") != NULL;
    if (FAILED(r) && failures < 100) {
        failures++;
        logf_("[dsound] %s failed with %08lX (args %08X %08X %08X, [arg1] = %08X; fn %08X ret %08X)\n", method, r,
              ARG(1), ARG(2), ARG(3), ARG(1) > 0x10000 ? M32(ARG(1)) : 0, c->cur_fn, M32(c->esp.d));
    } else if (trace_all) {
        logf_("[dsound] %s -> %08lX\n", method, r);
    }
}

/* ------------------------------------------------------------------ entry */

static void ensure_types(void) {
    static int registered;
    if (!registered) { dsound_register_types(); registered = 1; }
}

IMPORT(DSOUND, _11) {          /* ordinal 11: DirectSoundCreate8(guid, ppDS8, outer) */
    if (getenv("RECOMP_NOSOUND")) {
        logf_("[dsound] DirectSoundCreate8 -> DSERR_NODRIVER (RECOMP_NOSOUND)\n");
        if (ARG(1)) M32(ARG(1)) = 0;
        RETURN_STDCALL(3, DSERR_NODRIVER);
    }
    ensure_types();
    IDirectSound8 *ds = NULL;
    HRESULT r = DirectSoundCreate8(GP(0), &ds, NULL);
    logf_("[dsound] DirectSoundCreate8 -> %08lX\n", r);
    if (ARG(1)) M32(ARG(1)) = SUCCEEDED(r) ? com_wrap(ds, T_IDirectSound8) : 0;
    RETURN_STDCALL(3, (uint32_t)r);
}

/* DirectSoundCreate(guid, ppDS, outer): the pre-DX8 entry point (Bink loads it dynamically) */
IMPORT(DSOUND, DirectSoundCreate) {
    ensure_types();
    IDirectSound8 *ds = NULL;
    HRESULT r = DirectSoundCreate8(GP(0), &ds, NULL);   /* same object; IDirectSound is a prefix */
    logf_("[dsound] DirectSoundCreate -> %08lX\n", r);
    if (ARG(1)) M32(ARG(1)) = SUCCEEDED(r) ? com_wrap(ds, T_IDirectSound) : 0;
    RETURN_STDCALL(3, (uint32_t)r);
}

void ds_Initialize(Ctx *c)        { RETURN_STDCALL(2, DSERR_ALREADYINITIALIZED); }
void ds_Buffer_Initialize(Ctx *c) { RETURN_STDCALL(3, DSERR_ALREADYINITIALIZED); }
void ds_Unsupported3(Ctx *c)      { RETURN_STDCALL(4, DSERR_UNSUPPORTED); }       /* SetFX */
void ds_GetObjectInPath(Ctx *c)   { if (ARG(4)) M32(ARG(4)) = 0; RETURN_STDCALL(5, DSERR_OBJECTNOTFOUND); }

/* -------------------------------------------------------------- buffers */

void ds_CreateSoundBuffer(Ctx *c) {
    /* this, DSBUFFERDESC* (32-bit: size, flags, bytes, reserved, wfx*, [guid3DAlgorithm]), buffer**, outer */
    IDirectSound8 *self = com_host(c, ARG(0));
    uint32_t g = ARG(1);
    DSBUFFERDESC d = {sizeof d, M32(g + 4), M32(g + 8), 0, M32(g + 16) ? (WAVEFORMATEX *)(RAM + M32(g + 16)) : NULL};
    if (M32(g) >= 36) memcpy(&d.guid3DAlgorithm, RAM + g + 20, sizeof(GUID));
    IDirectSoundBuffer *buf = NULL;
    HRESULT r = self->lpVtbl->CreateSoundBuffer(self, &d, &buf, NULL);
    if (d.lpwfxFormat)
        logf_("[dsound] CreateSoundBuffer(flags %05lX, %lu bytes, %u ch %lu Hz %u-bit) -> %08lX\n", d.dwFlags,
              d.dwBufferBytes, d.lpwfxFormat->nChannels, d.lpwfxFormat->nSamplesPerSec, d.lpwfxFormat->wBitsPerSample, r);
    else
        logf_("[dsound] CreateSoundBuffer(flags %05lX, primary) -> %08lX\n", d.dwFlags, r);
    M32(ARG(2)) = SUCCEEDED(r) ? com_wrap(buf, T_IDirectSoundBuffer) : 0;
    RETURN_STDCALL(4, (uint32_t)r);
}

/* Lock/Unlock: each buffer has a guest shadow copy. Only the game writes sound data, so the
 * shadow never goes stale and locks need no copy-in. A lock can return two regions when it
 * wraps around the end of the ring buffer. */

#define MAX_LOCKS 4

typedef struct {
    uint32_t shadow, size;
    struct { uint32_t g1, g2; void *h1, *h2; } l[MAX_LOCKS];
} SndState;

static void snd_state_free(void *p) {
    SndState *s = p;
    if (s->shadow) guest_free(s->shadow);
    free(s);
}

void ds_Buffer_Lock(Ctx *c) {
    /* this, offset, bytes, ptr1*, bytes1*, ptr2*, bytes2*, flags */
    ComObj *o = com_obj(c, ARG(0));
    IDirectSoundBuffer *self = o->host;
    SndState *s = o->state;
    if (!s) {
        DSBCAPS caps = {sizeof caps};
        self->lpVtbl->GetCaps(self, &caps);
        s = o->state = calloc(1, sizeof *s);
        o->state_free = snd_state_free;
        s->size = caps.dwBufferBytes;
        s->shadow = guest_alloc(s->size ? s->size : 1);
        memset(RAM + s->shadow, 0, s->size);
    }
    uint32_t flags = ARG(7), off = ARG(1);
    if (flags & DSBLOCK_ENTIREBUFFER) off = 0;
    else if (flags & DSBLOCK_FROMWRITECURSOR) {
        DWORD play, write;
        self->lpVtbl->GetCurrentPosition(self, &play, &write);
        off = write;
    }
    void *h1 = NULL, *h2 = NULL;
    DWORD b1 = 0, b2 = 0;
    HRESULT r = self->lpVtbl->Lock(self, ARG(1), ARG(2), &h1, &b1, ARG(5) ? &h2 : NULL, ARG(5) ? &b2 : NULL, flags);
    uint32_t g1 = 0, g2 = 0;
    if (SUCCEEDED(r)) {
        int i = 0;
        while (i < MAX_LOCKS && s->l[i].h1) i++;
        if (i == MAX_LOCKS) fatal(c, "too many simultaneous sound buffer locks");
        g1 = s->shadow + (s->size ? off % s->size : 0);
        g2 = h2 ? s->shadow : 0;
        s->l[i].g1 = g1; s->l[i].h1 = h1;
        s->l[i].g2 = g2; s->l[i].h2 = h2;
    }
    if (ARG(3)) M32(ARG(3)) = g1;
    if (ARG(4)) M32(ARG(4)) = b1;
    if (ARG(5)) M32(ARG(5)) = g2;
    if (ARG(6)) M32(ARG(6)) = b2;
    dsound_trace(c, "Buffer::Lock", r);
    RETURN_STDCALL(8, (uint32_t)r);
}

/* RECOMP_DS_DUMP=1: save every unlocked region as build/sounds/<buffer>_<n>.wav (for checking) */
static void dump_region(IDirectSoundBuffer *buf, uint32_t guest, const void *data, uint32_t bytes) {
    static int dump = -1, n;
    if (dump < 0) dump = getenv("RECOMP_DS_DUMP") != NULL;
    if (!dump || !bytes || n >= 2000) return;
    WAVEFORMATEX f = {0};
    buf->lpVtbl->GetFormat(buf, &f, sizeof f, NULL);
    char path[MAX_PATH];
    CreateDirectoryA("build/sounds", NULL);
    snprintf(path, sizeof path, "build/sounds/%08X_%04d.wav", guest, n++);
    FILE *o = fopen(path, "wb");
    if (!o) return;
    uint32_t hdr[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16,
                        f.wFormatTag | (uint32_t)f.nChannels << 16, f.nSamplesPerSec, f.nAvgBytesPerSec,
                        f.nBlockAlign | (uint32_t)f.wBitsPerSample << 16, 0x61746164, bytes};
    fwrite(hdr, 4, 11, o);
    fwrite(data, 1, bytes, o);
    fclose(o);
}

void ds_Buffer_Unlock(Ctx *c) {
    /* this, ptr1, bytes1, ptr2, bytes2 (guest pointers from Lock) */
    ComObj *o = com_obj(c, ARG(0));
    IDirectSoundBuffer *self = o->host;
    SndState *s = o->state;
    void *h1 = NULL, *h2 = NULL;
    for (int i = 0; s && i < MAX_LOCKS; i++)
        if (s->l[i].h1 && s->l[i].g1 == ARG(1)) {
            h1 = s->l[i].h1;
            h2 = s->l[i].h2;
            memcpy(h1, RAM + ARG(1), ARG(2));
            if (h2 && ARG(3)) memcpy(h2, RAM + ARG(3), ARG(4));
            dump_region(self, ARG(0), RAM + ARG(1), ARG(2));
            s->l[i].h1 = NULL;
            break;
        }
    if (!h1) fatal(c, "sound buffer Unlock(%08X) does not match a Lock", ARG(1));
    HRESULT r = self->lpVtbl->Unlock(self, h1, ARG(2), h2, h2 ? ARG(4) : 0);
    dsound_trace(c, "Buffer::Unlock", r);
    RETURN_STDCALL(5, (uint32_t)r);
}

void ds_SetNotificationPositions(Ctx *c) {
    /* this, count, DSBPOSITIONNOTIFY* (32-bit: offset, HANDLE event) */
    IDirectSoundNotify *self = com_host(c, ARG(0));
    uint32_t n = ARG(1);
    DSBPOSITIONNOTIFY *p = calloc(n ? n : 1, sizeof *p);
    for (uint32_t i = 0; i < n; i++) {
        p[i].dwOffset = M32(ARG(2) + 8 * i);
        p[i].hEventNotify = (HANDLE)(uintptr_t)M32(ARG(2) + 8 * i + 4);
    }
    HRESULT r = self->lpVtbl->SetNotificationPositions(self, n, p);
    free(p);
    dsound_trace(c, "Notify::SetNotificationPositions", r);
    RETURN_STDCALL(3, (uint32_t)r);
}
