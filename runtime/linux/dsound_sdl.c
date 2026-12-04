/* Linux build: DirectSound 8 as a software mixer on SDL audio.
 *
 * The runtime's DirectSound bridge (dsound.c + generated dsound_thunks.c) talks to host COM
 * objects; on Linux these are the objects below. Secondary buffers are PCM rings (8-bit unsigned
 * or 16-bit signed, mono or stereo) mixed with linear resampling into a 48 kHz float stream on
 * SDL's audio thread, with volume, pan, frequency, looping, position notifications and simple
 * 3D positioning (distance roll-off and left/right panning relative to the listener).
 * Each buffer object has extra "faces" for IDirectSound3DBuffer and IDirectSoundNotify; the
 * primary buffer has one for IDirectSound3DListener. All state is guarded by one mixer lock. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>
#include <dsound.h>

static const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_DS = {0x279AFA83, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const GUID IID_DS8 = {0xC50A7E93, 0xF395, 0x4834, {0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66}};
static const GUID IID_DSB = {0x279AFA85, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const GUID IID_DSB8 = {0x6825A449, 0x7524, 0x4D82, {0x92, 0x0F, 0x50, 0xE3, 0x6A, 0xB3, 0xAB, 0x1E}};
static const GUID IID_DS3DL = {0x279AFA84, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const GUID IID_DS3DB = {0x279AFA86, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
static const GUID IID_DSN = {0xB0210783, 0x89CD, 0x11D0, {0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16}};

#define OUT_RATE 48000
#define LEAD_MS 15                      /* write cursor distance ahead of the play cursor */

typedef struct { uint8_t *data; DWORD size; int refs; } Shared;
typedef struct Buffer Buffer;
/* COM reference counts are per interface, as in Windows' (and Wine's) DirectSound: the buffer
 * lives until every interface is released. Taz releases a buffer's IDirectSoundNotify and then
 * still calls Stop on the buffer, which a single shared count turns into a use-after-free. */
typedef struct { void *lpVtbl; Buffer *b; int refs; } Face;

struct Buffer {
    IDirectSoundBuffer8Vtbl *lpVtbl;
    Face f3d, fnotify, flistener;
    int refs, ifaces;                   /* buffer interface count; interfaces with a count > 0 */
    int primary, playing, looping;
    DWORD flags, freq;
    LONG volume, pan;
    WAVEFORMATEX fmt;
    Shared *sh;
    double pos;                         /* play position in frames */
    DSBPOSITIONNOTIFY *notify;
    DWORD nnotify;
    DS3DBUFFER p3d;
    Buffer *next;
};

typedef struct {
    IDirectSound8Vtbl *lpVtbl;
    int refs;
} DS;

static SDL_AudioDeviceID device;
static SDL_mutex *mix_lock;
static Buffer *buffers;                 /* secondary buffers, mixed */
static DS3DLISTENER listener = {sizeof(DS3DLISTENER), {0, 0, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 1, 1, 1};
static float master = 1.0f;
static int out_rate = OUT_RATE;

#define LOCK() SDL_LockMutex(mix_lock)
#define UNLOCK() SDL_UnlockMutex(mix_lock)

/* ------------------------------------------------------------------ mixer */

static float mb_gain(LONG mb) { return mb <= DSBVOLUME_MIN ? 0.0f : powf(10.0f, (float)mb / 2000.0f); }

static float sample_at(const Buffer *b, DWORD frame, int ch) {
    const uint8_t *p = b->sh->data + (size_t)frame * b->fmt.nBlockAlign;
    int c = b->fmt.nChannels > 1 ? ch : 0;
    if (b->fmt.wBitsPerSample == 8) return ((float)p[c] - 128.0f) / 128.0f;
    int16_t v;
    memcpy(&v, p + 2 * c, 2);
    return (float)v / 32768.0f;
}

static void notify_range(Buffer *b, DWORD from, DWORD to) {      /* byte offsets in (from, to] */
    for (DWORD i = 0; i < b->nnotify; i++) {
        DWORD o = b->notify[i].dwOffset;
        if (o == DSBPN_OFFSETSTOP) continue;
        int hit = from <= to ? (o > from && o <= to) : (o > from || o <= to);
        if (hit && b->notify[i].hEventNotify) SetEvent(b->notify[i].hEventNotify);
    }
}

static void notify_stop(Buffer *b) {
    for (DWORD i = 0; i < b->nnotify; i++)
        if (b->notify[i].dwOffset == DSBPN_OFFSETSTOP && b->notify[i].hEventNotify) SetEvent(b->notify[i].hEventNotify);
}

typedef struct { float x, y, z; } V3;
static V3 v3(D3DVECTOR v) { return (V3){v.x, v.y, v.z}; }
static float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 cross(V3 a, V3 b) { return (V3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static V3 norm(V3 a) { float l = sqrtf(dot(a, a)); return l > 1e-6f ? (V3){a.x / l, a.y / l, a.z / l} : a; }

/* 3D: distance attenuation and a pan from the source's side relative to the listener */
static void spatialize(const Buffer *b, float *gl, float *gr) {
    if (!(b->flags & DSBCAPS_CTRL3D) || b->p3d.dwMode == DS3DMODE_DISABLE) return;
    V3 rel = v3(b->p3d.vPosition);
    if (b->p3d.dwMode != DS3DMODE_HEADRELATIVE) {
        V3 l = v3(listener.vPosition);
        rel = (V3){rel.x - l.x, rel.y - l.y, rel.z - l.z};
    }
    V3 front = norm(v3(listener.vOrientFront)), top = norm(v3(listener.vOrientTop));
    V3 right = norm(cross(top, front));
    float d = sqrtf(dot(rel, rel)) * listener.flDistanceFactor;
    float mn = b->p3d.flMinDistance > 0 ? b->p3d.flMinDistance : 1.0f, mx = b->p3d.flMaxDistance;
    if (d > mx) {
        if (b->flags & DSBCAPS_MUTE3DATMAXDISTANCE) { *gl = *gr = 0; return; }
        d = mx;
    }
    float att = d <= mn ? 1.0f : mn / (mn + listener.flRolloffFactor * (d - mn));
    float side = d > 1e-4f ? dot(rel, right) / sqrtf(dot(rel, rel)) : 0.0f;
    *gl *= att * (side > 0 ? 1.0f - 0.7f * side : 1.0f);
    *gr *= att * (side < 0 ? 1.0f + 0.7f * side : 1.0f);
}

static void mix_buffer(Buffer *b, float *out, int frames) {
    DWORD total = b->sh->size / b->fmt.nBlockAlign;
    if (!total) { b->playing = 0; return; }
    double step = (double)(b->freq ? b->freq : b->fmt.nSamplesPerSec) / out_rate;
    float g = mb_gain(b->volume) * master, gl = g, gr = g;
    if (b->pan > 0) gl *= mb_gain(-b->pan);
    if (b->pan < 0) gr *= mb_gain(b->pan);
    spatialize(b, &gl, &gr);
    DWORD start_byte = (DWORD)b->pos * b->fmt.nBlockAlign;
    for (int i = 0; i < frames; i++) {
        DWORD f0 = (DWORD)b->pos, f1 = f0 + 1;
        if (f1 >= total) f1 = b->looping ? 0 : f0;
        float t = (float)(b->pos - f0);
        float l = sample_at(b, f0, 0) * (1 - t) + sample_at(b, f1, 0) * t;
        float r = b->fmt.nChannels > 1 ? sample_at(b, f0, 1) * (1 - t) + sample_at(b, f1, 1) * t : l;
        out[2 * i] += l * gl;
        out[2 * i + 1] += r * gr;
        b->pos += step;
        if (b->pos >= total) {
            if (b->looping) b->pos -= total * (DWORD)(b->pos / total);
            else {
                notify_range(b, start_byte, b->sh->size);
                b->playing = 0;
                b->pos = 0;
                notify_stop(b);
                return;
            }
        }
    }
    if (b->nnotify) notify_range(b, start_byte, (DWORD)b->pos * b->fmt.nBlockAlign);
}

static void audio_callback(void *u, Uint8 *stream, int len) {
    (void)u;
    float *out = (float *)stream;
    int frames = len / (int)(2 * sizeof(float));
    memset(stream, 0, (size_t)len);
    LOCK();
    for (Buffer *b = buffers; b; b = b->next)
        if (b->playing) mix_buffer(b, out, frames);
    UNLOCK();
    for (int i = 0; i < 2 * frames; i++) out[i] = out[i] > 1.0f ? 1.0f : out[i] < -1.0f ? -1.0f : out[i];
}

/* --------------------------------------------------------------- buffers */

static IDirectSoundBuffer8Vtbl BUF_VTBL;
static IDirectSound3DBufferVtbl B3D_VTBL;
static IDirectSoundNotifyVtbl NOTIFY_VTBL;
static IDirectSound3DListenerVtbl LISTENER_VTBL;

static Buffer *new_buffer(void) {
    Buffer *b = calloc(1, sizeof *b);
    b->lpVtbl = &BUF_VTBL;
    b->f3d = (Face){&B3D_VTBL, b};
    b->fnotify = (Face){&NOTIFY_VTBL, b};
    b->flistener = (Face){&LISTENER_VTBL, b};
    b->refs = b->ifaces = 1;
    b->p3d = (DS3DBUFFER){sizeof(DS3DBUFFER), {0, 0, 0}, {0, 0, 0}, 360, 360, {0, 0, 1}, 0, 1.0f, 1e9f, DS3DMODE_NORMAL};
    return b;
}

static void link_buffer(Buffer *b) {
    LOCK();
    b->next = buffers;
    buffers = b;
    UNLOCK();
}

static void free_buffer(Buffer *b) {
    LOCK();
    for (Buffer **p = &buffers; *p; p = &(*p)->next)
        if (*p == b) { *p = b->next; break; }
    UNLOCK();
    if (b->sh && __atomic_sub_fetch(&b->sh->refs, 1, __ATOMIC_ACQ_REL) == 0) { free(b->sh->data); free(b->sh); }
    free(b->notify);
    free(b);
}

#define B(self) ((Buffer *)(self))
#define FB(self) (((Face *)(self))->b)

static ULONG iface_addref(Buffer *b, int *refs) {
    int r = __atomic_add_fetch(refs, 1, __ATOMIC_ACQ_REL);
    if (r == 1) __atomic_add_fetch(&b->ifaces, 1, __ATOMIC_ACQ_REL);
    return (ULONG)r;
}
static ULONG iface_release(Buffer *b, int *refs) {
    int r = __atomic_sub_fetch(refs, 1, __ATOMIC_ACQ_REL);
    if (r < 0) { __atomic_add_fetch(refs, 1, __ATOMIC_ACQ_REL); return 0; }     /* over-release */
    if (r == 0 && __atomic_sub_fetch(&b->ifaces, 1, __ATOMIC_ACQ_REL) == 0) free_buffer(b);
    return (ULONG)r;
}

static HRESULT query(Buffer *b, REFIID iid, void **out) {
    int *refs;
    if (IsEqualGUID(iid, &IID_DSB) || IsEqualGUID(iid, &IID_DSB8) || IsEqualGUID(iid, &IID_IUnknown_))
        *out = b, refs = &b->refs;
    else if (IsEqualGUID(iid, &IID_DS3DB) && !b->primary && (b->flags & DSBCAPS_CTRL3D))
        *out = &b->f3d, refs = &b->f3d.refs;
    else if (IsEqualGUID(iid, &IID_DSN) && !b->primary)
        *out = &b->fnotify, refs = &b->fnotify.refs;
    else if (IsEqualGUID(iid, &IID_DS3DL) && b->primary)
        *out = &b->flistener, refs = &b->flistener.refs;
    else { *out = NULL; return E_NOINTERFACE; }
    iface_addref(b, refs);
    return S_OK;
}

static HRESULT b_QueryInterface(IDirectSoundBuffer8 *self, REFIID iid, void **out) { return query(B(self), iid, out); }
static ULONG b_AddRef(IDirectSoundBuffer8 *self) { return iface_addref(B(self), &B(self)->refs); }
static ULONG b_Release(IDirectSoundBuffer8 *self) { return iface_release(B(self), &B(self)->refs); }
#define FACE_ADDREF(self) iface_addref(FB(self), &((Face *)(self))->refs)
#define FACE_RELEASE(self) iface_release(FB(self), &((Face *)(self))->refs)

static HRESULT b_GetCaps(IDirectSoundBuffer8 *self, LPDSBCAPS c) {
    if (!c || c->dwSize < sizeof *c) return DSERR_INVALIDPARAM;
    c->dwFlags = B(self)->flags | DSBCAPS_LOCSOFTWARE;
    c->dwBufferBytes = B(self)->sh ? B(self)->sh->size : 0;
    c->dwUnlockTransferRate = 0;
    c->dwPlayCpuOverhead = 0;
    return DS_OK;
}

static HRESULT b_GetCurrentPosition(IDirectSoundBuffer8 *self, LPDWORD play, LPDWORD write) {
    Buffer *b = B(self);
    if (b->primary || !b->sh) { if (play) *play = 0; if (write) *write = 0; return DS_OK; }
    LOCK();
    DWORD p = (DWORD)b->pos * b->fmt.nBlockAlign;
    DWORD rate = b->freq ? b->freq : b->fmt.nSamplesPerSec;
    DWORD lead = b->playing ? rate * LEAD_MS / 1000 * b->fmt.nBlockAlign : 0;
    UNLOCK();
    if (play) *play = p;
    if (write) *write = b->sh->size ? (p + lead) % b->sh->size : 0;
    return DS_OK;
}

static HRESULT b_GetFormat(IDirectSoundBuffer8 *self, LPWAVEFORMATEX f, DWORD size, LPDWORD written) {
    DWORD n = size < sizeof(WAVEFORMATEX) ? size : sizeof(WAVEFORMATEX);
    if (f) memcpy(f, &B(self)->fmt, n);
    if (written) *written = sizeof(WAVEFORMATEX);
    return DS_OK;
}

static HRESULT b_GetVolume(IDirectSoundBuffer8 *self, LPLONG v) { *v = B(self)->volume; return DS_OK; }
static HRESULT b_GetPan(IDirectSoundBuffer8 *self, LPLONG v) { *v = B(self)->pan; return DS_OK; }
static HRESULT b_GetFrequency(IDirectSoundBuffer8 *self, LPDWORD v) {
    *v = B(self)->freq ? B(self)->freq : B(self)->fmt.nSamplesPerSec;
    return DS_OK;
}
static HRESULT b_GetStatus(IDirectSoundBuffer8 *self, LPDWORD s) {
    LOCK();
    *s = (B(self)->playing ? DSBSTATUS_PLAYING : 0) | (B(self)->playing && B(self)->looping ? DSBSTATUS_LOOPING : 0);
    UNLOCK();
    return DS_OK;
}
static HRESULT b_Initialize(IDirectSoundBuffer8 *self, LPDIRECTSOUND ds, LPCDSBUFFERDESC d) { return DSERR_ALREADYINITIALIZED; }

static HRESULT b_Lock(IDirectSoundBuffer8 *self, DWORD off, DWORD bytes, LPVOID *p1, LPDWORD b1, LPVOID *p2,
                      LPDWORD b2, DWORD flags) {
    Buffer *b = B(self);
    if (b->primary || !b->sh) return DSERR_PRIOLEVELNEEDED;
    DWORD size = b->sh->size;
    if (flags & DSBLOCK_FROMWRITECURSOR) b_GetCurrentPosition(self, NULL, &off);
    if (flags & DSBLOCK_ENTIREBUFFER) { off = 0; bytes = size; }
    if (off >= size || bytes > size || !bytes) return DSERR_INVALIDPARAM;
    DWORD first = bytes < size - off ? bytes : size - off;
    *p1 = b->sh->data + off;
    *b1 = first;
    if (p2) *p2 = bytes > first ? b->sh->data : NULL;
    if (b2) *b2 = bytes > first ? bytes - first : 0;
    return DS_OK;
}

static HRESULT b_Play(IDirectSoundBuffer8 *self, DWORD reserved, DWORD prio, DWORD flags) {
    Buffer *b = B(self);
    if (b->primary) return DS_OK;
    LOCK();
    b->looping = (flags & DSBPLAY_LOOPING) != 0;
    b->playing = 1;
    UNLOCK();
    return DS_OK;
}

static HRESULT b_SetCurrentPosition(IDirectSoundBuffer8 *self, DWORD pos) {
    Buffer *b = B(self);
    if (b->primary || !b->sh || pos > b->sh->size) return DSERR_INVALIDPARAM;
    LOCK();
    b->pos = (double)(pos / b->fmt.nBlockAlign);
    UNLOCK();
    return DS_OK;
}

static HRESULT b_SetFormat(IDirectSoundBuffer8 *self, LPCWAVEFORMATEX f) {
    if (!B(self)->primary) return DSERR_INVALIDCALL;
    if (f) B(self)->fmt = *f;
    return DS_OK;
}

static HRESULT b_SetVolume(IDirectSoundBuffer8 *self, LONG v) {
    if (v < DSBVOLUME_MIN || v > DSBVOLUME_MAX) return DSERR_INVALIDPARAM;
    LOCK();
    if (B(self)->primary) master = mb_gain(v);
    B(self)->volume = v;
    UNLOCK();
    return DS_OK;
}

static HRESULT b_SetPan(IDirectSoundBuffer8 *self, LONG v) {
    if (v < DSBPAN_LEFT || v > DSBPAN_RIGHT) return DSERR_INVALIDPARAM;
    LOCK();
    B(self)->pan = v;
    UNLOCK();
    return DS_OK;
}

static HRESULT b_SetFrequency(IDirectSoundBuffer8 *self, DWORD f) {
    if (f && (f < DSBFREQUENCY_MIN || f > DSBFREQUENCY_MAX)) return DSERR_INVALIDPARAM;
    LOCK();
    B(self)->freq = f;
    UNLOCK();
    return DS_OK;
}

static HRESULT b_Stop(IDirectSoundBuffer8 *self) {
    Buffer *b = B(self);
    LOCK();
    int was = b->playing;
    b->playing = 0;
    UNLOCK();
    if (was) notify_stop(b);
    return DS_OK;
}

static HRESULT b_Unlock(IDirectSoundBuffer8 *self, LPVOID p1, DWORD b1, LPVOID p2, DWORD b2) { return DS_OK; }
static HRESULT b_Restore(IDirectSoundBuffer8 *self) { return DS_OK; }
static HRESULT b_SetFX(IDirectSoundBuffer8 *self, DWORD n, LPDSEFFECTDESC d, LPDWORD r) { return DSERR_UNSUPPORTED; }
static HRESULT b_AcquireResources(IDirectSoundBuffer8 *self, DWORD f, DWORD n, LPDWORD r) { return DS_OK; }
static HRESULT b_GetObjectInPath(IDirectSoundBuffer8 *self, REFGUID o, DWORD i, REFGUID iid, LPVOID *out) {
    *out = NULL;
    return DSERR_OBJECTNOTFOUND;
}

static IDirectSoundBuffer8Vtbl BUF_VTBL = {
    b_QueryInterface, b_AddRef, b_Release, b_GetCaps, b_GetCurrentPosition, b_GetFormat, b_GetVolume, b_GetPan,
    b_GetFrequency, b_GetStatus, b_Initialize, b_Lock, b_Play, b_SetCurrentPosition, b_SetFormat, b_SetVolume,
    b_SetPan, b_SetFrequency, b_Stop, b_Unlock, b_Restore, b_SetFX, b_AcquireResources, b_GetObjectInPath,
};

/* -------------------------------------------------------------- notify */

static HRESULT n_QueryInterface(IDirectSoundNotify *self, REFIID iid, void **out) { return query(FB(self), iid, out); }
static ULONG n_AddRef(IDirectSoundNotify *self) { return FACE_ADDREF(self); }
static ULONG n_Release(IDirectSoundNotify *self) { return FACE_RELEASE(self); }
static HRESULT n_SetNotificationPositions(IDirectSoundNotify *self, DWORD n, LPCDSBPOSITIONNOTIFY p) {
    Buffer *b = FB(self);
    LOCK();
    free(b->notify);
    b->notify = n ? malloc(n * sizeof *p) : NULL;
    if (n) memcpy(b->notify, p, n * sizeof *p);
    b->nnotify = n;
    UNLOCK();
    return DS_OK;
}
static IDirectSoundNotifyVtbl NOTIFY_VTBL = {n_QueryInterface, n_AddRef, n_Release, n_SetNotificationPositions};

/* ----------------------------------------------------------- 3D buffer */

#define P3D (FB(self)->p3d)
static HRESULT t_QueryInterface(IDirectSound3DBuffer *self, REFIID iid, void **out) { return query(FB(self), iid, out); }
static ULONG t_AddRef(IDirectSound3DBuffer *self) { return FACE_ADDREF(self); }
static ULONG t_Release(IDirectSound3DBuffer *self) { return FACE_RELEASE(self); }
static HRESULT t_GetAllParameters(IDirectSound3DBuffer *self, LPDS3DBUFFER p) { *p = P3D; return DS_OK; }
static HRESULT t_GetConeAngles(IDirectSound3DBuffer *self, LPDWORD in, LPDWORD out) {
    *in = P3D.dwInsideConeAngle; *out = P3D.dwOutsideConeAngle; return DS_OK;
}
static HRESULT t_GetConeOrientation(IDirectSound3DBuffer *self, D3DVECTOR *v) { *v = P3D.vConeOrientation; return DS_OK; }
static HRESULT t_GetConeOutsideVolume(IDirectSound3DBuffer *self, LPLONG v) { *v = P3D.lConeOutsideVolume; return DS_OK; }
static HRESULT t_GetMaxDistance(IDirectSound3DBuffer *self, D3DVALUE *v) { *v = P3D.flMaxDistance; return DS_OK; }
static HRESULT t_GetMinDistance(IDirectSound3DBuffer *self, D3DVALUE *v) { *v = P3D.flMinDistance; return DS_OK; }
static HRESULT t_GetMode(IDirectSound3DBuffer *self, LPDWORD v) { *v = P3D.dwMode; return DS_OK; }
static HRESULT t_GetPosition(IDirectSound3DBuffer *self, D3DVECTOR *v) { *v = P3D.vPosition; return DS_OK; }
static HRESULT t_GetVelocity(IDirectSound3DBuffer *self, D3DVECTOR *v) { *v = P3D.vVelocity; return DS_OK; }
static HRESULT t_SetAllParameters(IDirectSound3DBuffer *self, LPCDS3DBUFFER p, DWORD a) {
    LOCK(); P3D = *p; P3D.dwSize = sizeof P3D; UNLOCK(); return DS_OK;
}
static HRESULT t_SetConeAngles(IDirectSound3DBuffer *self, DWORD in, DWORD out, DWORD a) {
    P3D.dwInsideConeAngle = in; P3D.dwOutsideConeAngle = out; return DS_OK;
}
static HRESULT t_SetConeOrientation(IDirectSound3DBuffer *self, D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD a) {
    P3D.vConeOrientation = (D3DVECTOR){x, y, z}; return DS_OK;
}
static HRESULT t_SetConeOutsideVolume(IDirectSound3DBuffer *self, LONG v, DWORD a) { P3D.lConeOutsideVolume = v; return DS_OK; }
static HRESULT t_SetMaxDistance(IDirectSound3DBuffer *self, D3DVALUE v, DWORD a) { LOCK(); P3D.flMaxDistance = v; UNLOCK(); return DS_OK; }
static HRESULT t_SetMinDistance(IDirectSound3DBuffer *self, D3DVALUE v, DWORD a) { LOCK(); P3D.flMinDistance = v; UNLOCK(); return DS_OK; }
static HRESULT t_SetMode(IDirectSound3DBuffer *self, DWORD v, DWORD a) { LOCK(); P3D.dwMode = v; UNLOCK(); return DS_OK; }
static HRESULT t_SetPosition(IDirectSound3DBuffer *self, D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD a) {
    LOCK(); P3D.vPosition = (D3DVECTOR){x, y, z}; UNLOCK(); return DS_OK;
}
static HRESULT t_SetVelocity(IDirectSound3DBuffer *self, D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD a) {
    P3D.vVelocity = (D3DVECTOR){x, y, z}; return DS_OK;
}
static IDirectSound3DBufferVtbl B3D_VTBL = {
    t_QueryInterface, t_AddRef, t_Release, t_GetAllParameters, t_GetConeAngles, t_GetConeOrientation,
    t_GetConeOutsideVolume, t_GetMaxDistance, t_GetMinDistance, t_GetMode, t_GetPosition, t_GetVelocity,
    t_SetAllParameters, t_SetConeAngles, t_SetConeOrientation, t_SetConeOutsideVolume, t_SetMaxDistance,
    t_SetMinDistance, t_SetMode, t_SetPosition, t_SetVelocity,
};

/* ------------------------------------------------------------ listener */

static HRESULT l_QueryInterface(IDirectSound3DListener *self, REFIID iid, void **out) { return query(FB(self), iid, out); }
static ULONG l_AddRef(IDirectSound3DListener *self) { return FACE_ADDREF(self); }
static ULONG l_Release(IDirectSound3DListener *self) { return FACE_RELEASE(self); }
static HRESULT l_GetAllParameters(IDirectSound3DListener *self, LPDS3DLISTENER p) { *p = listener; return DS_OK; }
static HRESULT l_GetDistanceFactor(IDirectSound3DListener *self, D3DVALUE *v) { *v = listener.flDistanceFactor; return DS_OK; }
static HRESULT l_GetDopplerFactor(IDirectSound3DListener *self, D3DVALUE *v) { *v = listener.flDopplerFactor; return DS_OK; }
static HRESULT l_GetOrientation(IDirectSound3DListener *self, D3DVECTOR *f, D3DVECTOR *t) {
    *f = listener.vOrientFront; *t = listener.vOrientTop; return DS_OK;
}
static HRESULT l_GetPosition(IDirectSound3DListener *self, D3DVECTOR *v) { *v = listener.vPosition; return DS_OK; }
static HRESULT l_GetRolloffFactor(IDirectSound3DListener *self, D3DVALUE *v) { *v = listener.flRolloffFactor; return DS_OK; }
static HRESULT l_GetVelocity(IDirectSound3DListener *self, D3DVECTOR *v) { *v = listener.vVelocity; return DS_OK; }
static HRESULT l_SetAllParameters(IDirectSound3DListener *self, LPCDS3DLISTENER p, DWORD a) {
    LOCK(); listener = *p; listener.dwSize = sizeof listener; UNLOCK(); return DS_OK;
}
static HRESULT l_SetDistanceFactor(IDirectSound3DListener *self, D3DVALUE v, DWORD a) { listener.flDistanceFactor = v; return DS_OK; }
static HRESULT l_SetDopplerFactor(IDirectSound3DListener *self, D3DVALUE v, DWORD a) { listener.flDopplerFactor = v; return DS_OK; }
static HRESULT l_SetOrientation(IDirectSound3DListener *self, D3DVALUE fx, D3DVALUE fy, D3DVALUE fz, D3DVALUE tx,
                                D3DVALUE ty, D3DVALUE tz, DWORD a) {
    LOCK();
    listener.vOrientFront = (D3DVECTOR){fx, fy, fz};
    listener.vOrientTop = (D3DVECTOR){tx, ty, tz};
    UNLOCK();
    return DS_OK;
}
static HRESULT l_SetPosition(IDirectSound3DListener *self, D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD a) {
    LOCK(); listener.vPosition = (D3DVECTOR){x, y, z}; UNLOCK(); return DS_OK;
}
static HRESULT l_SetRolloffFactor(IDirectSound3DListener *self, D3DVALUE v, DWORD a) { listener.flRolloffFactor = v; return DS_OK; }
static HRESULT l_SetVelocity(IDirectSound3DListener *self, D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD a) {
    listener.vVelocity = (D3DVECTOR){x, y, z}; return DS_OK;
}
static HRESULT l_CommitDeferredSettings(IDirectSound3DListener *self) { return DS_OK; }
static IDirectSound3DListenerVtbl LISTENER_VTBL = {
    l_QueryInterface, l_AddRef, l_Release, l_GetAllParameters, l_GetDistanceFactor, l_GetDopplerFactor,
    l_GetOrientation, l_GetPosition, l_GetRolloffFactor, l_GetVelocity, l_SetAllParameters, l_SetDistanceFactor,
    l_SetDopplerFactor, l_SetOrientation, l_SetPosition, l_SetRolloffFactor, l_SetVelocity,
    l_CommitDeferredSettings,
};

/* ---------------------------------------------------------- IDirectSound8 */

static HRESULT s_QueryInterface(IDirectSound8 *self, REFIID iid, void **out) {
    if (IsEqualGUID(iid, &IID_DS) || IsEqualGUID(iid, &IID_DS8) || IsEqualGUID(iid, &IID_IUnknown_)) {
        ((DS *)self)->refs++;
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG s_AddRef(IDirectSound8 *self) { return (ULONG)++((DS *)self)->refs; }
static ULONG s_Release(IDirectSound8 *self) { return (ULONG)(((DS *)self)->refs > 0 ? --((DS *)self)->refs : 0); }

static HRESULT s_CreateSoundBuffer(IDirectSound8 *self, LPCDSBUFFERDESC d, LPDIRECTSOUNDBUFFER *out, LPUNKNOWN outer) {
    if (!d || !out) return DSERR_INVALIDPARAM;
    Buffer *b = new_buffer();
    b->flags = d->dwFlags;
    if (d->dwFlags & DSBCAPS_PRIMARYBUFFER) {
        b->primary = 1;
        b->fmt = (WAVEFORMATEX){WAVE_FORMAT_PCM, 2, (DWORD)out_rate, (DWORD)out_rate * 4, 4, 16, 0};
        *out = (LPDIRECTSOUNDBUFFER)b;
        return DS_OK;
    }
    const WAVEFORMATEX *f = d->lpwfxFormat;
    if (!f || f->wFormatTag != WAVE_FORMAT_PCM || (f->wBitsPerSample != 8 && f->wBitsPerSample != 16) ||
        f->nChannels < 1 || f->nChannels > 2 || !d->dwBufferBytes) {
        free(b);
        return DSERR_BADFORMAT;
    }
    b->fmt = *f;
    b->fmt.nBlockAlign = (WORD)(f->nChannels * f->wBitsPerSample / 8);
    b->sh = calloc(1, sizeof *b->sh);
    b->sh->size = d->dwBufferBytes - d->dwBufferBytes % b->fmt.nBlockAlign;
    b->sh->data = calloc(1, d->dwBufferBytes);
    if (f->wBitsPerSample == 8) memset(b->sh->data, 0x80, d->dwBufferBytes);
    b->sh->refs = 1;
    link_buffer(b);
    *out = (LPDIRECTSOUNDBUFFER)b;
    return DS_OK;
}

static HRESULT s_GetCaps(IDirectSound8 *self, LPDSCAPS c) {
    if (!c || c->dwSize < sizeof *c) return DSERR_INVALIDPARAM;
    memset(c, 0, sizeof *c);
    c->dwSize = sizeof *c;
    c->dwFlags = DSCAPS_PRIMARYMONO | DSCAPS_PRIMARYSTEREO | DSCAPS_PRIMARY8BIT | DSCAPS_PRIMARY16BIT |
                 DSCAPS_CONTINUOUSRATE | DSCAPS_SECONDARYMONO | DSCAPS_SECONDARYSTEREO | DSCAPS_SECONDARY8BIT |
                 DSCAPS_SECONDARY16BIT;
    c->dwMinSecondarySampleRate = DSBFREQUENCY_MIN;
    c->dwMaxSecondarySampleRate = DSBFREQUENCY_MAX;
    c->dwPrimaryBuffers = 1;
    return DS_OK;
}

static HRESULT s_DuplicateSoundBuffer(IDirectSound8 *self, LPDIRECTSOUNDBUFFER src, LPDIRECTSOUNDBUFFER *out) {
    Buffer *s = (Buffer *)src;
    if (!s || s->primary || !out) return DSERR_INVALIDPARAM;
    Buffer *b = new_buffer();
    b->flags = s->flags;
    b->fmt = s->fmt;
    b->volume = s->volume;
    b->pan = s->pan;
    b->freq = s->freq;
    b->p3d = s->p3d;
    b->sh = s->sh;
    __atomic_add_fetch(&s->sh->refs, 1, __ATOMIC_ACQ_REL);
    link_buffer(b);
    *out = (LPDIRECTSOUNDBUFFER)b;
    return DS_OK;
}

static HRESULT s_SetCooperativeLevel(IDirectSound8 *self, HWND w, DWORD level) { return DS_OK; }
static HRESULT s_Compact(IDirectSound8 *self) { return DS_OK; }
static HRESULT s_GetSpeakerConfig(IDirectSound8 *self, LPDWORD c) { *c = DSSPEAKER_STEREO; return DS_OK; }
static HRESULT s_SetSpeakerConfig(IDirectSound8 *self, DWORD c) { return DS_OK; }
static HRESULT s_Initialize(IDirectSound8 *self, LPCGUID g) { return DSERR_ALREADYINITIALIZED; }
static HRESULT s_VerifyCertification(IDirectSound8 *self, LPDWORD c) { *c = 0; return DS_OK; }   /* DS_CERTIFIED */

static IDirectSound8Vtbl DS_VTBL = {
    s_QueryInterface, s_AddRef, s_Release, s_CreateSoundBuffer, s_GetCaps, s_DuplicateSoundBuffer,
    s_SetCooperativeLevel, s_Compact, s_GetSpeakerConfig, s_SetSpeakerConfig, s_Initialize, s_VerifyCertification,
};

HRESULT DirectSoundCreate8(LPCGUID guid, LPDIRECTSOUND8 *out, LPUNKNOWN outer) {
    (void)guid; (void)outer;
    static DS ds = {&DS_VTBL, 1};
    if (!device) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr, "[dsound] SDL audio: %s\n", SDL_GetError());
            *out = NULL;
            return DSERR_NODRIVER;
        }
        mix_lock = SDL_CreateMutex();
        SDL_AudioSpec want = {0}, have;
        want.freq = OUT_RATE;
        want.format = AUDIO_F32SYS;
        want.channels = 2;
        want.samples = 512;
        want.callback = audio_callback;
        device = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
        if (!device) {
            fprintf(stderr, "[dsound] no audio device: %s\n", SDL_GetError());
            *out = NULL;
            return DSERR_NODRIVER;
        }
        out_rate = have.freq;
        fprintf(stderr, "[dsound] SDL audio %d Hz, %d-frame chunks (%s)\n", have.freq, have.samples,
                SDL_GetCurrentAudioDriver());
        SDL_PauseAudioDevice(device, 0);
    }
    ds.refs++;
    *out = (LPDIRECTSOUND8)&ds;
    return DS_OK;
}
