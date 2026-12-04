/* Linux build: DirectSound 8 declarations. DirectSoundCreate8 is implemented on SDL audio in
 * runtime/linux/dsound_sdl.c (a software mixer of secondary buffers). */
#pragma once
#include <windows.h>

#ifndef D3DVECTOR_DEFINED
typedef struct _D3DVECTOR { float x, y, z; } D3DVECTOR;
#define D3DVECTOR_DEFINED
#endif
typedef float D3DVALUE;

#pragma pack(push, 1)
typedef struct {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX, *LPWAVEFORMATEX;
#pragma pack(pop)
typedef const WAVEFORMATEX *LPCWAVEFORMATEX;
#define WAVE_FORMAT_PCM 1

typedef struct {
    DWORD dwSize, dwFlags, dwMinSecondarySampleRate, dwMaxSecondarySampleRate, dwPrimaryBuffers,
          dwMaxHwMixingAllBuffers, dwMaxHwMixingStaticBuffers, dwMaxHwMixingStreamingBuffers,
          dwFreeHwMixingAllBuffers, dwFreeHwMixingStaticBuffers, dwFreeHwMixingStreamingBuffers, dwMaxHw3DAllBuffers,
          dwMaxHw3DStaticBuffers, dwMaxHw3DStreamingBuffers, dwFreeHw3DAllBuffers, dwFreeHw3DStaticBuffers,
          dwFreeHw3DStreamingBuffers, dwTotalHwMemBytes, dwFreeHwMemBytes, dwMaxContigFreeHwMemBytes,
          dwUnlockTransferRateHwBuffers, dwPlayCpuOverheadSwBuffers, dwReserved1, dwReserved2;
} DSCAPS, *LPDSCAPS;
typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead; } DSBCAPS, *LPDSBCAPS;
typedef struct {
    DWORD dwSize, dwFlags, dwBufferBytes, dwReserved;
    LPWAVEFORMATEX lpwfxFormat;
    GUID guid3DAlgorithm;
} DSBUFFERDESC, *LPDSBUFFERDESC;
typedef const DSBUFFERDESC *LPCDSBUFFERDESC;
typedef struct { DWORD dwOffset; HANDLE hEventNotify; } DSBPOSITIONNOTIFY, *LPDSBPOSITIONNOTIFY;
typedef const DSBPOSITIONNOTIFY *LPCDSBPOSITIONNOTIFY;
typedef struct {
    DWORD dwSize;
    D3DVECTOR vPosition, vVelocity;
    DWORD dwInsideConeAngle, dwOutsideConeAngle;
    D3DVECTOR vConeOrientation;
    LONG lConeOutsideVolume;
    D3DVALUE flMinDistance, flMaxDistance;
    DWORD dwMode;
} DS3DBUFFER, *LPDS3DBUFFER;
typedef const DS3DBUFFER *LPCDS3DBUFFER;
typedef struct {
    DWORD dwSize;
    D3DVECTOR vPosition, vVelocity, vOrientFront, vOrientTop;
    D3DVALUE flDistanceFactor, flRolloffFactor, flDopplerFactor;
} DS3DLISTENER, *LPDS3DLISTENER;
typedef const DS3DLISTENER *LPCDS3DLISTENER;
typedef struct DSEFFECTDESC DSEFFECTDESC, *LPDSEFFECTDESC;

#define DS_OK S_OK
#define DSERR_ALLOCATED ((HRESULT)0x8878000A)
#define DSERR_CONTROLUNAVAIL ((HRESULT)0x8878001E)
#define DSERR_INVALIDPARAM E_INVALIDARG
#define DSERR_INVALIDCALL ((HRESULT)0x88780032)
#define DSERR_GENERIC E_FAIL
#define DSERR_PRIOLEVELNEEDED ((HRESULT)0x88780046)
#define DSERR_OUTOFMEMORY E_OUTOFMEMORY
#define DSERR_BADFORMAT ((HRESULT)0x88780064)
#define DSERR_UNSUPPORTED E_NOTIMPL
#define DSERR_NODRIVER ((HRESULT)0x88780078)
#define DSERR_ALREADYINITIALIZED ((HRESULT)0x88780082)
#define DSERR_NOAGGREGATION ((HRESULT)0x80040110)
#define DSERR_BUFFERLOST ((HRESULT)0x88780096)
#define DSERR_OTHERAPPHASPRIO ((HRESULT)0x887800A0)
#define DSERR_UNINITIALIZED ((HRESULT)0x887800AA)
#define DSERR_NOINTERFACE E_NOINTERFACE
#define DSERR_ACCESSDENIED ((HRESULT)0x80070005)
#define DSERR_OBJECTNOTFOUND ((HRESULT)0x88781161)

#define DSCAPS_PRIMARYMONO 0x1
#define DSCAPS_PRIMARYSTEREO 0x2
#define DSCAPS_PRIMARY8BIT 0x4
#define DSCAPS_PRIMARY16BIT 0x8
#define DSCAPS_CONTINUOUSRATE 0x10
#define DSCAPS_EMULDRIVER 0x20
#define DSCAPS_CERTIFIED 0x40
#define DSCAPS_SECONDARYMONO 0x100
#define DSCAPS_SECONDARYSTEREO 0x200
#define DSCAPS_SECONDARY8BIT 0x400
#define DSCAPS_SECONDARY16BIT 0x800
#define DSBCAPS_PRIMARYBUFFER 0x1
#define DSBCAPS_STATIC 0x2
#define DSBCAPS_LOCHARDWARE 0x4
#define DSBCAPS_LOCSOFTWARE 0x8
#define DSBCAPS_CTRL3D 0x10
#define DSBCAPS_CTRLFREQUENCY 0x20
#define DSBCAPS_CTRLPAN 0x40
#define DSBCAPS_CTRLVOLUME 0x80
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x100
#define DSBCAPS_CTRLFX 0x200
#define DSBCAPS_STICKYFOCUS 0x4000
#define DSBCAPS_GLOBALFOCUS 0x8000
#define DSBCAPS_GETCURRENTPOSITION2 0x10000
#define DSBCAPS_MUTE3DATMAXDISTANCE 0x20000
#define DSBCAPS_LOCDEFER 0x40000
#define DSBPLAY_LOOPING 0x1
#define DSBSTATUS_PLAYING 0x1
#define DSBSTATUS_BUFFERLOST 0x2
#define DSBSTATUS_LOOPING 0x4
#define DSBLOCK_FROMWRITECURSOR 0x1
#define DSBLOCK_ENTIREBUFFER 0x2
#define DSSCL_NORMAL 1
#define DSSCL_PRIORITY 2
#define DSSCL_EXCLUSIVE 3
#define DSSCL_WRITEPRIMARY 4
#define DSSPEAKER_STEREO 4
#define DSBVOLUME_MIN (-10000)
#define DSBVOLUME_MAX 0
#define DSBPAN_LEFT (-10000)
#define DSBPAN_CENTER 0
#define DSBPAN_RIGHT 10000
#define DSBFREQUENCY_ORIGINAL 0
#define DSBFREQUENCY_MIN 100
#define DSBFREQUENCY_MAX 200000
#define DSBPN_OFFSETSTOP 0xFFFFFFFFu
#define DS3DMODE_NORMAL 0
#define DS3DMODE_HEADRELATIVE 1
#define DS3DMODE_DISABLE 2
#define DS3D_IMMEDIATE 0
#define DS3D_DEFERRED 1

typedef struct IDirectSound IDirectSound, *LPDIRECTSOUND;
typedef struct IDirectSound8 IDirectSound8, *LPDIRECTSOUND8;
typedef struct IDirectSoundBuffer IDirectSoundBuffer, *LPDIRECTSOUNDBUFFER;
typedef struct IDirectSoundBuffer8 IDirectSoundBuffer8, *LPDIRECTSOUNDBUFFER8;
typedef struct IDirectSoundNotify IDirectSoundNotify, *LPDIRECTSOUNDNOTIFY;
typedef struct IDirectSound3DListener IDirectSound3DListener, *LPDIRECTSOUND3DLISTENER;
typedef struct IDirectSound3DBuffer IDirectSound3DBuffer, *LPDIRECTSOUND3DBUFFER;

#define DS_UNKNOWN(T)                              \
    HRESULT (*QueryInterface)(T *, REFIID, void **); \
    ULONG (*AddRef)(T *);                          \
    ULONG (*Release)(T *);

#define DS_METHODS(T)                                                          \
    DS_UNKNOWN(T)                                                              \
    HRESULT (*CreateSoundBuffer)(T *, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER *, LPUNKNOWN); \
    HRESULT (*GetCaps)(T *, LPDSCAPS);                                         \
    HRESULT (*DuplicateSoundBuffer)(T *, LPDIRECTSOUNDBUFFER, LPDIRECTSOUNDBUFFER *); \
    HRESULT (*SetCooperativeLevel)(T *, HWND, DWORD);                          \
    HRESULT (*Compact)(T *);                                                   \
    HRESULT (*GetSpeakerConfig)(T *, LPDWORD);                                 \
    HRESULT (*SetSpeakerConfig)(T *, DWORD);                                   \
    HRESULT (*Initialize)(T *, LPCGUID);

typedef struct IDirectSoundVtbl { DS_METHODS(IDirectSound) } IDirectSoundVtbl;
struct IDirectSound { IDirectSoundVtbl *lpVtbl; };
typedef struct IDirectSound8Vtbl {
    DS_METHODS(IDirectSound8)
    HRESULT (*VerifyCertification)(IDirectSound8 *, LPDWORD);
} IDirectSound8Vtbl;
struct IDirectSound8 { IDirectSound8Vtbl *lpVtbl; };

#define DSB_METHODS(T)                                                                    \
    DS_UNKNOWN(T)                                                                         \
    HRESULT (*GetCaps)(T *, LPDSBCAPS);                                                   \
    HRESULT (*GetCurrentPosition)(T *, LPDWORD, LPDWORD);                                 \
    HRESULT (*GetFormat)(T *, LPWAVEFORMATEX, DWORD, LPDWORD);                            \
    HRESULT (*GetVolume)(T *, LPLONG);                                                    \
    HRESULT (*GetPan)(T *, LPLONG);                                                       \
    HRESULT (*GetFrequency)(T *, LPDWORD);                                                \
    HRESULT (*GetStatus)(T *, LPDWORD);                                                   \
    HRESULT (*Initialize)(T *, LPDIRECTSOUND, LPCDSBUFFERDESC);                           \
    HRESULT (*Lock)(T *, DWORD, DWORD, LPVOID *, LPDWORD, LPVOID *, LPDWORD, DWORD);      \
    HRESULT (*Play)(T *, DWORD, DWORD, DWORD);                                            \
    HRESULT (*SetCurrentPosition)(T *, DWORD);                                            \
    HRESULT (*SetFormat)(T *, LPCWAVEFORMATEX);                                           \
    HRESULT (*SetVolume)(T *, LONG);                                                      \
    HRESULT (*SetPan)(T *, LONG);                                                         \
    HRESULT (*SetFrequency)(T *, DWORD);                                                  \
    HRESULT (*Stop)(T *);                                                                 \
    HRESULT (*Unlock)(T *, LPVOID, DWORD, LPVOID, DWORD);                                 \
    HRESULT (*Restore)(T *);

typedef struct IDirectSoundBufferVtbl { DSB_METHODS(IDirectSoundBuffer) } IDirectSoundBufferVtbl;
struct IDirectSoundBuffer { IDirectSoundBufferVtbl *lpVtbl; };
typedef struct IDirectSoundBuffer8Vtbl {
    DSB_METHODS(IDirectSoundBuffer8)
    HRESULT (*SetFX)(IDirectSoundBuffer8 *, DWORD, LPDSEFFECTDESC, LPDWORD);
    HRESULT (*AcquireResources)(IDirectSoundBuffer8 *, DWORD, DWORD, LPDWORD);
    HRESULT (*GetObjectInPath)(IDirectSoundBuffer8 *, REFGUID, DWORD, REFGUID, LPVOID *);
} IDirectSoundBuffer8Vtbl;
struct IDirectSoundBuffer8 { IDirectSoundBuffer8Vtbl *lpVtbl; };

typedef struct IDirectSoundNotifyVtbl {
    DS_UNKNOWN(IDirectSoundNotify)
    HRESULT (*SetNotificationPositions)(IDirectSoundNotify *, DWORD, LPCDSBPOSITIONNOTIFY);
} IDirectSoundNotifyVtbl;
struct IDirectSoundNotify { IDirectSoundNotifyVtbl *lpVtbl; };

typedef struct IDirectSound3DListenerVtbl {
    DS_UNKNOWN(IDirectSound3DListener)
    HRESULT (*GetAllParameters)(IDirectSound3DListener *, LPDS3DLISTENER);
    HRESULT (*GetDistanceFactor)(IDirectSound3DListener *, D3DVALUE *);
    HRESULT (*GetDopplerFactor)(IDirectSound3DListener *, D3DVALUE *);
    HRESULT (*GetOrientation)(IDirectSound3DListener *, D3DVECTOR *, D3DVECTOR *);
    HRESULT (*GetPosition)(IDirectSound3DListener *, D3DVECTOR *);
    HRESULT (*GetRolloffFactor)(IDirectSound3DListener *, D3DVALUE *);
    HRESULT (*GetVelocity)(IDirectSound3DListener *, D3DVECTOR *);
    HRESULT (*SetAllParameters)(IDirectSound3DListener *, LPCDS3DLISTENER, DWORD);
    HRESULT (*SetDistanceFactor)(IDirectSound3DListener *, D3DVALUE, DWORD);
    HRESULT (*SetDopplerFactor)(IDirectSound3DListener *, D3DVALUE, DWORD);
    HRESULT (*SetOrientation)(IDirectSound3DListener *, D3DVALUE, D3DVALUE, D3DVALUE, D3DVALUE, D3DVALUE, D3DVALUE,
                              DWORD);
    HRESULT (*SetPosition)(IDirectSound3DListener *, D3DVALUE, D3DVALUE, D3DVALUE, DWORD);
    HRESULT (*SetRolloffFactor)(IDirectSound3DListener *, D3DVALUE, DWORD);
    HRESULT (*SetVelocity)(IDirectSound3DListener *, D3DVALUE, D3DVALUE, D3DVALUE, DWORD);
    HRESULT (*CommitDeferredSettings)(IDirectSound3DListener *);
} IDirectSound3DListenerVtbl;
struct IDirectSound3DListener { IDirectSound3DListenerVtbl *lpVtbl; };

typedef struct IDirectSound3DBufferVtbl {
    DS_UNKNOWN(IDirectSound3DBuffer)
    HRESULT (*GetAllParameters)(IDirectSound3DBuffer *, LPDS3DBUFFER);
    HRESULT (*GetConeAngles)(IDirectSound3DBuffer *, LPDWORD, LPDWORD);
    HRESULT (*GetConeOrientation)(IDirectSound3DBuffer *, D3DVECTOR *);
    HRESULT (*GetConeOutsideVolume)(IDirectSound3DBuffer *, LPLONG);
    HRESULT (*GetMaxDistance)(IDirectSound3DBuffer *, D3DVALUE *);
    HRESULT (*GetMinDistance)(IDirectSound3DBuffer *, D3DVALUE *);
    HRESULT (*GetMode)(IDirectSound3DBuffer *, LPDWORD);
    HRESULT (*GetPosition)(IDirectSound3DBuffer *, D3DVECTOR *);
    HRESULT (*GetVelocity)(IDirectSound3DBuffer *, D3DVECTOR *);
    HRESULT (*SetAllParameters)(IDirectSound3DBuffer *, LPCDS3DBUFFER, DWORD);
    HRESULT (*SetConeAngles)(IDirectSound3DBuffer *, DWORD, DWORD, DWORD);
    HRESULT (*SetConeOrientation)(IDirectSound3DBuffer *, D3DVALUE, D3DVALUE, D3DVALUE, DWORD);
    HRESULT (*SetConeOutsideVolume)(IDirectSound3DBuffer *, LONG, DWORD);
    HRESULT (*SetMaxDistance)(IDirectSound3DBuffer *, D3DVALUE, DWORD);
    HRESULT (*SetMinDistance)(IDirectSound3DBuffer *, D3DVALUE, DWORD);
    HRESULT (*SetMode)(IDirectSound3DBuffer *, DWORD, DWORD);
    HRESULT (*SetPosition)(IDirectSound3DBuffer *, D3DVALUE, D3DVALUE, D3DVALUE, DWORD);
    HRESULT (*SetVelocity)(IDirectSound3DBuffer *, D3DVALUE, D3DVALUE, D3DVALUE, DWORD);
} IDirectSound3DBufferVtbl;
struct IDirectSound3DBuffer { IDirectSound3DBufferVtbl *lpVtbl; };

HRESULT DirectSoundCreate8(LPCGUID device, LPDIRECTSOUND8 *out, LPUNKNOWN outer);
