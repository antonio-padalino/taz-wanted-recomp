/* KERNEL32 imports. Each IMPORT(DLL, Name) is picked up by tools/lift.py. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define FAKE_HEAP        0x00A10000u
#define FAKE_KERNEL32    0x7C800000u
#define STD_HANDLE_BASE  0x00000010u

static uint64_t tls_used;

/* ------------------------------------------------------------ process info */

IMPORT(KERNEL32, GetVersion) {
    RETURN_STDCALL(0, (2600u << 16) | (1u << 8) | 5u);     /* Windows XP */
}

IMPORT(KERNEL32, GetVersionExA) {
    uint32_t vi = ARG(0);
    M32(vi + 4) = 5; M32(vi + 8) = 1; M32(vi + 12) = 2600; M32(vi + 16) = 2;  /* VER_PLATFORM_WIN32_NT */
    memset(RAM + vi + 20, 0, 128);
    RETURN_STDCALL(1, 1);
}

IMPORT(KERNEL32, GetCommandLineA) {
    static uint32_t cmdline;
    if (!cmdline) cmdline = guest_strdup(g_cmdline);
    RETURN_STDCALL(0, cmdline);
}

IMPORT(KERNEL32, GetStartupInfoA) {
    uint32_t si = ARG(0);
    memset(RAM + si, 0, 68);
    M32(si) = 68;
    RETURN_STDCALL(1, 0);
}

IMPORT(KERNEL32, GetModuleHandleA) {
    uint32_t name = ARG(0);
    if (!name) RETURN_STDCALL(1, MODULES[0].base);
    const ModuleInfo *m = module_by_name(gstr(name));
    if (m) RETURN_STDCALL(1, m->base);
    logf_("[kernel32] GetModuleHandleA(\"%s\")\n", gstr(name));
    if (!_stricmp(gstr(name), "kernel32.dll") || !_stricmp(gstr(name), "kernel32"))
        RETURN_STDCALL(1, FAKE_KERNEL32);
    RETURN_STDCALL(1, 0);
}

IMPORT(KERNEL32, GetModuleFileNameA) {
    uint32_t buf = ARG(1), size = ARG(2);
    const ModuleInfo *m = ARG(0) ? module_by_base(ARG(0)) : &MODULES[0];
    char path[MAX_PATH];                    /* installed next to its Paks folder */
    snprintf(path, sizeof path, "C:\\TazWanted\\%s", m ? m->file : MODULES[0].file);
    uint32_t n = (uint32_t)strlen(path);
    if (n >= size) n = size - 1;
    memcpy(RAM + buf, path, n);
    M8(buf + n) = 0;
    RETURN_STDCALL(3, n);
}

static uint32_t vmodule_proc(uint32_t handle, uint32_t name);

IMPORT(KERNEL32, GetProcAddress) {
    uint32_t name = ARG(1);
    const ModuleInfo *m = module_by_base(ARG(0));
    if (m && name >= 0x10000) {
        uint32_t a = module_export(m, gstr(name));
        if (a) RETURN_STDCALL(2, a);
    }
    uint32_t vp = vmodule_proc(ARG(0), name);
    if (vp) RETURN_STDCALL(2, vp);
    if (name >= 0x10000) logf_("[kernel32] GetProcAddress(%08X, \"%s\") -> not provided\n", ARG(0), gstr(name));
    else logf_("[kernel32] GetProcAddress(%08X, #%u) -> not provided\n", ARG(0), name);
    g_last_error = ERROR_PROC_NOT_FOUND;
    RETURN_STDCALL(2, 0);
}

IMPORT(KERNEL32, GetCurrentProcess)   { RETURN_STDCALL(0, 0xFFFFFFFFu); }
IMPORT(KERNEL32, GetCurrentProcessId) { RETURN_STDCALL(0, GetCurrentProcessId()); }
IMPORT(KERNEL32, GetCurrentThread)    { RETURN_STDCALL(0, 0xFFFFFFFEu); }
IMPORT(KERNEL32, GetCurrentThreadId)  { RETURN_STDCALL(0, GetCurrentThreadId()); }

IMPORT(KERNEL32, ExitProcess) {
    logf_("[recomp] ExitProcess(%u)\n", ARG(0));
#ifdef _WIN32
    exit((int)ARG(0));
#else
    ExitProcess(ARG(0));                    /* runtime/linux: no library teardown (can hang) */
#endif
}

IMPORT(KERNEL32, TerminateProcess) {
    logf_("[recomp] TerminateProcess(%08X, %u)\n", ARG(0), ARG(1));
#ifdef _WIN32
    exit((int)ARG(1));
#else
    ExitProcess(ARG(1));
#endif
}

IMPORT(KERNEL32, IsProcessorFeaturePresent) { RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, SetErrorMode)              { RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, SetUnhandledExceptionFilter) { RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, GetLastError)              { RETURN_STDCALL(0, g_last_error); }
IMPORT(KERNEL32, SetLastError)              { g_last_error = ARG(0); RETURN_STDCALL(1, 0); }

IMPORT(KERNEL32, OutputDebugStringA) {
    logf_("[debug] %s", gstr(ARG(0)));
    RETURN_STDCALL(1, 0);
}

/* ---------------------------------------------------------------- environment */

IMPORT(KERNEL32, GetEnvironmentStrings) {
    uint32_t a = guest_alloc(2);
    M16(a) = 0;
    RETURN_STDCALL(0, a);
}

IMPORT(KERNEL32, GetEnvironmentStringsW) {
    uint32_t a = guest_alloc(4);
    M32(a) = 0;
    RETURN_STDCALL(0, a);
}

IMPORT(KERNEL32, FreeEnvironmentStringsA) { guest_free(ARG(0)); RETURN_STDCALL(1, 1); }
IMPORT(KERNEL32, FreeEnvironmentStringsW) { guest_free(ARG(0)); RETURN_STDCALL(1, 1); }

IMPORT(KERNEL32, GetEnvironmentVariableA) {
    logf_("[kernel32] GetEnvironmentVariableA(\"%s\") -> not set\n", gstr(ARG(0)));
    g_last_error = ERROR_ENVVAR_NOT_FOUND;
    RETURN_STDCALL(3, 0);
}

/* --------------------------------------------------------------- std handles */

IMPORT(KERNEL32, GetStdHandle) {
    int32_t which = (int32_t)ARG(0);   /* -10, -11, -12 */
    RETURN_STDCALL(1, STD_HANDLE_BASE + (uint32_t)(-10 - which));
}

IMPORT(KERNEL32, GetFileType) {
    uint32_t h = ARG(0);
    if (h >= STD_HANDLE_BASE && h < STD_HANDLE_BASE + 3) RETURN_STDCALL(1, FILE_TYPE_UNKNOWN);  /* no console */
    RETURN_STDCALL(1, GetFileType((HANDLE)(uintptr_t)h));    /* real files must report FILE_TYPE_DISK */
}
IMPORT(KERNEL32, SetHandleCount) { RETURN_STDCALL(1, ARG(0)); }

/* -------------------------------------------------------------------- locale */

IMPORT(KERNEL32, GetACP)  { RETURN_STDCALL(0, 1252); }
IMPORT(KERNEL32, GetOEMCP) { RETURN_STDCALL(0, 850); }

IMPORT(KERNEL32, GetCPInfo) {
    uint32_t info = ARG(1);
    memset(RAM + info, 0, 20);
    M32(info) = 1;          /* MaxCharSize: single-byte code page */
    M8(info + 4) = '?';
    RETURN_STDCALL(2, 1);
}

IMPORT(KERNEL32, MultiByteToWideChar) {
    /* code page, flags, src, srclen, dst, dstlen: treat the code page as Latin-1 */
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t srclen = (int32_t)ARG(3), dstlen = (int32_t)ARG(5);
    if (srclen < 0) srclen = (int32_t)strlen(gstr(src)) + 1;
    if (dstlen == 0) RETURN_STDCALL(6, srclen);
    int32_t n = srclen < dstlen ? srclen : dstlen;
    for (int32_t i = 0; i < n; i++) M16(dst + 2 * i) = M8(src + i);
    RETURN_STDCALL(6, n);
}

IMPORT(KERNEL32, WideCharToMultiByte) {
    uint32_t src = ARG(2), dst = ARG(4);
    int32_t srclen = (int32_t)ARG(3), dstlen = (int32_t)ARG(5);
    if (srclen < 0) {
        srclen = 0;
        while (M16(src + 2 * srclen)) srclen++;
        srclen++;
    }
    if (dstlen == 0) RETURN_STDCALL(8, srclen);
    int32_t n = srclen < dstlen ? srclen : dstlen;
    for (int32_t i = 0; i < n; i++) {
        uint16_t ch = M16(src + 2 * i);
        M8(dst + i) = ch < 256 ? (uint8_t)ch : '?';
    }
    RETURN_STDCALL(8, n);
}

/* --------------------------------------------------------------------- heap */

IMPORT(KERNEL32, HeapCreate)     { RETURN_STDCALL(3, FAKE_HEAP); }
IMPORT(KERNEL32, HeapDestroy)    { RETURN_STDCALL(1, 1); }
IMPORT(KERNEL32, GetProcessHeap) { RETURN_STDCALL(0, FAKE_HEAP); }

IMPORT(KERNEL32, HeapAlloc) {
    uint32_t flags = ARG(1), size = ARG(2);
    uint32_t a = guest_alloc(size);
    if (flags & HEAP_ZERO_MEMORY) memset(RAM + a, 0, size);
    RETURN_STDCALL(3, a);
}

IMPORT(KERNEL32, HeapFree) { guest_free(ARG(2)); RETURN_STDCALL(3, 1); }

IMPORT(KERNEL32, HeapReAlloc) {
    uint32_t flags = ARG(1), a = ARG(2), size = ARG(3);
    uint32_t old = guest_size(a);
    if ((flags & HEAP_REALLOC_IN_PLACE_ONLY) && size > old) RETURN_STDCALL(4, 0);
    uint32_t b = guest_realloc(a, size);
    if ((flags & HEAP_ZERO_MEMORY) && size > old) memset(RAM + b + old, 0, size - old);
    RETURN_STDCALL(4, b);
}

IMPORT(KERNEL32, HeapSize) { RETURN_STDCALL(3, guest_size(ARG(2))); }

IMPORT(KERNEL32, VirtualAlloc) {
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    if (!addr) {
        addr = guest_reserve(size);
        if (!addr) RETURN_STDCALL(4, 0);
    }
    if (type & MEM_COMMIT) guest_commit(addr, size);
    RETURN_STDCALL(4, addr);
}

IMPORT(KERNEL32, VirtualFree) {
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    if (type & MEM_DECOMMIT) guest_decommit(addr, size);
    /* MEM_RELEASE: the reservation is simply abandoned */
    RETURN_STDCALL(3, 1);
}

/* ------------------------------------------------------------- threads/sync */

/* TLS slots live in each thread's TEB (fs_base + 0xE10), as on Windows */
#define TLS_SLOT(c, i) M32((c)->fs_base + 0xE10 + 4 * ((i) & 63))

IMPORT(KERNEL32, TlsAlloc) {
    for (;;) {
        uint64_t used = __atomic_load_n(&tls_used, __ATOMIC_ACQUIRE);
        if (used == ~0ull) RETURN_STDCALL(0, 0xFFFFFFFFu);
        uint32_t i = (uint32_t)__builtin_ctzll(~used);
        if (__atomic_compare_exchange_n(&tls_used, &used, used | (1ull << i), 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            TLS_SLOT(c, i) = 0;
            RETURN_STDCALL(0, i);
        }
    }
}
IMPORT(KERNEL32, TlsFree) {
    __atomic_fetch_and(&tls_used, ~(1ull << (ARG(0) & 63)), __ATOMIC_ACQ_REL);
    RETURN_STDCALL(1, 1);
}
IMPORT(KERNEL32, TlsGetValue) { g_last_error = 0; RETURN_STDCALL(1, TLS_SLOT(c, ARG(0))); }
IMPORT(KERNEL32, TlsSetValue) { TLS_SLOT(c, ARG(0)) = ARG(1); RETURN_STDCALL(2, 1); }

/* Critical sections: the guest CRITICAL_SECTION's first field (DebugInfo) holds an index into a
 * table of host critical sections. */
#define MAX_CS 1024
static CRITICAL_SECTION *host_cs[MAX_CS];
static volatile LONG ncs;

static CRITICAL_SECTION *cs_of(Ctx *c, uint32_t g) {
    uint32_t i = M32(g);
    if (!i || i >= MAX_CS || !host_cs[i]) fatal(c, "guest critical section %08X was not initialized", g);
    return host_cs[i];
}

IMPORT(KERNEL32, InitializeCriticalSection) {
    LONG i = InterlockedIncrement(&ncs);
    if (i >= MAX_CS) fatal(c, "too many critical sections");
    host_cs[i] = malloc(sizeof(CRITICAL_SECTION));
    InitializeCriticalSection(host_cs[i]);
    memset(RAM + ARG(0), 0, 24);
    M32(ARG(0)) = (uint32_t)i;
    RETURN_STDCALL(1, 0);
}
IMPORT(KERNEL32, DeleteCriticalSection) { DeleteCriticalSection(cs_of(c, ARG(0))); RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, EnterCriticalSection)  { EnterCriticalSection(cs_of(c, ARG(0))); RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, LeaveCriticalSection)  { LeaveCriticalSection(cs_of(c, ARG(0))); RETURN_STDCALL(1, 0); }

IMPORT(KERNEL32, InterlockedIncrement) {
    RETURN_STDCALL(1, __atomic_add_fetch((uint32_t *)(RAM + ARG(0)), 1, __ATOMIC_SEQ_CST));
}
IMPORT(KERNEL32, InterlockedDecrement) {
    RETURN_STDCALL(1, __atomic_sub_fetch((uint32_t *)(RAM + ARG(0)), 1, __ATOMIC_SEQ_CST));
}

/* --------------------------------------------------------------------- time */

IMPORT(KERNEL32, GetTickCount) { RETURN_STDCALL(0, GetTickCount()); }

IMPORT(KERNEL32, QueryPerformanceCounter) {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    M64(ARG(0)) = (uint64_t)v.QuadPart;
    RETURN_STDCALL(1, 1);
}

IMPORT(KERNEL32, QueryPerformanceFrequency) {
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    M64(ARG(0)) = (uint64_t)v.QuadPart;
    RETURN_STDCALL(1, 1);
}

/* ------------------------------------------- locale services (host passthrough)
 * Guest pointers are host pointers (RAM + addr), so these forward directly. */

#define GP(i) (ARG(i) ? (void *)(RAM + ARG(i)) : NULL)

IMPORT(KERNEL32, GetStringTypeW) {
    RETURN_STDCALL(4, GetStringTypeW(ARG(0), GP(1), (int)ARG(2), GP(3)));
}

IMPORT(KERNEL32, GetStringTypeA) {
    RETURN_STDCALL(5, GetStringTypeA(ARG(0), ARG(1), GP(2), (int)ARG(3), GP(4)));
}

IMPORT(KERNEL32, LCMapStringW) {
    RETURN_STDCALL(6, LCMapStringW(ARG(0), ARG(1), GP(2), (int)ARG(3), GP(4), (int)ARG(5)));
}

IMPORT(KERNEL32, LCMapStringA) {
    RETURN_STDCALL(6, LCMapStringA(ARG(0), ARG(1), GP(2), (int)ARG(3), GP(4), (int)ARG(5)));
}

IMPORT(KERNEL32, CompareStringW) {
    RETURN_STDCALL(6, CompareStringW(ARG(0), ARG(1), GP(2), (int)ARG(3), GP(4), (int)ARG(5)));
}

IMPORT(KERNEL32, CompareStringA) {
    RETURN_STDCALL(6, CompareStringA(ARG(0), ARG(1), GP(2), (int)ARG(3), GP(4), (int)ARG(5)));
}

IMPORT(KERNEL32, GetLocaleInfoA) {
    RETURN_STDCALL(4, GetLocaleInfoA(ARG(0), ARG(1), GP(2), (int)ARG(3)));
}

IMPORT(KERNEL32, GetLocaleInfoW) {
    RETURN_STDCALL(4, GetLocaleInfoW(ARG(0), ARG(1), GP(2), (int)ARG(3)));
}

IMPORT(KERNEL32, GetUserDefaultLCID) { RETURN_STDCALL(0, GetUserDefaultLCID()); }
IMPORT(KERNEL32, IsValidCodePage)    { RETURN_STDCALL(1, IsValidCodePage(ARG(0))); }
IMPORT(KERNEL32, IsValidLocale)      { RETURN_STDCALL(2, IsValidLocale(ARG(0), ARG(1))); }

IMPORT(KERNEL32, GetLocalTime) { GetLocalTime(GP(0)); RETURN_STDCALL(1, 0); }

/* ------------------------------------------------------------ sync objects */

IMPORT(KERNEL32, CreateMutexA) {
    /* named mutexes are made process-local so two recompiled copies can't interfere */
    HANDLE h = CreateMutexA(NULL, ARG(1), NULL);
    g_last_error = 0;
    RETURN_STDCALL(3, (uint32_t)(uintptr_t)h);
}

IMPORT(KERNEL32, ReleaseMutex) { RETURN_STDCALL(1, ReleaseMutex((HANDLE)(uintptr_t)ARG(0))); }

#define KH(i) ((HANDLE)(uintptr_t)ARG(i))

IMPORT(KERNEL32, WaitForSingleObject) {
    DWORD r = WaitForSingleObject(KH(0), ARG(1));
    if (r == WAIT_FAILED) g_last_error = GetLastError();
    RETURN_STDCALL(2, r);
}

IMPORT(KERNEL32, CreateEventA) {
    /* security, manualReset, initialState, name: names dropped (process-local) */
    HANDLE h = CreateEventA(NULL, ARG(1), ARG(2), NULL);
    g_last_error = 0;
    RETURN_STDCALL(4, (uint32_t)(uintptr_t)h);
}

IMPORT(KERNEL32, SetEvent)   { RETURN_STDCALL(1, SetEvent(KH(0))); }
IMPORT(KERNEL32, ResetEvent) { RETURN_STDCALL(1, ResetEvent(KH(0))); }
IMPORT(KERNEL32, Sleep)      { Sleep(ARG(0)); RETURN_STDCALL(1, 0); }

/* -------------------------------------------------------------- system info */

IMPORT(KERNEL32, GetComputerNameA) {
    const char *name = "TAZPC";
    uint32_t cap = M32(ARG(1)), n = (uint32_t)strlen(name);
    if (cap <= n) { M32(ARG(1)) = n + 1; g_last_error = ERROR_BUFFER_OVERFLOW; RETURN_STDCALL(2, 0); }
    memcpy(RAM + ARG(0), name, n + 1);
    M32(ARG(1)) = n;
    RETURN_STDCALL(2, 1);
}

IMPORT(KERNEL32, GlobalMemoryStatus) {
    /* 32-bit MEMORYSTATUS: length, load, then six 32-bit sizes; report a 2002-sized machine */
    uint32_t p = ARG(0);
    M32(p) = 32; M32(p + 4) = 30;
    M32(p + 8) = 512u << 20;  M32(p + 12) = 384u << 20;     /* physical total / available */
    M32(p + 16) = 1024u << 20; M32(p + 20) = 900u << 20;    /* page file */
    M32(p + 24) = 2047u << 20; M32(p + 28) = 1900u << 20;   /* virtual */
    RETURN_STDCALL(1, 0);
}

IMPORT(KERNEL32, GetTimeZoneInformation) {
    RETURN_STDCALL(1, GetTimeZoneInformation((TIME_ZONE_INFORMATION *)(RAM + ARG(0))));
}
IMPORT(KERNEL32, FileTimeToLocalFileTime) {
    RETURN_STDCALL(2, FileTimeToLocalFileTime((const FILETIME *)(RAM + ARG(0)), (FILETIME *)(RAM + ARG(1))));
}
IMPORT(KERNEL32, FileTimeToSystemTime) {
    RETURN_STDCALL(2, FileTimeToSystemTime((const FILETIME *)(RAM + ARG(0)), (SYSTEMTIME *)(RAM + ARG(1))));
}

/* ------------------------------------------------------------------ memory */

IMPORT(KERNEL32, LocalAlloc) {
    uint32_t a = guest_alloc(ARG(1));
    if (ARG(0) & LMEM_ZEROINIT) memset(RAM + a, 0, ARG(1));
    RETURN_STDCALL(2, a);
}
IMPORT(KERNEL32, LocalFree)   { guest_free(ARG(0)); RETURN_STDCALL(1, 0); }
IMPORT(KERNEL32, LocalLock)   { RETURN_STDCALL(1, ARG(0)); }
IMPORT(KERNEL32, LocalUnlock) { RETURN_STDCALL(1, 1); }

IMPORT(KERNEL32, IsBadReadPtr)  { RETURN_STDCALL(2, ARG(0) == 0); }
IMPORT(KERNEL32, IsBadWritePtr) { RETURN_STDCALL(2, ARG(0) == 0); }
IMPORT(KERNEL32, IsBadCodePtr)  { RETURN_STDCALL(1, ARG(0) == 0); }

/* ----------------------------------------------------------------- modules */

/* Virtual modules: DLLs the runtime emulates can be loaded dynamically too (Bink loads
 * DSOUND.DLL itself). LoadLibrary returns a fake handle; GetProcAddress returns native-method
 * addresses of the runtime's implementations. */

void imp_DSOUND__11(Ctx *c);
void imp_DSOUND_DirectSoundCreate(Ctx *c);

static const struct VFunc { const char *name; uint16_t ordinal; GuestFn fn; } DSOUND_FUNCS[] = {
    {"DirectSoundCreate", 1, imp_DSOUND_DirectSoundCreate},
    {"DirectSoundCreate8", 11, imp_DSOUND__11},
    {0, 0, 0},
};

static const struct { const char *name; uint32_t handle; const struct VFunc *funcs; } VMODULES[] = {
    {"dsound", 0x7D000000u, DSOUND_FUNCS},
};

static int vmodule_by_name(const char *name) {
    const char *slash = strrchr(name, '\\');
    if (slash) name = slash + 1;
    for (int i = 0; i < (int)(sizeof VMODULES / sizeof *VMODULES); i++) {
        size_t n = strlen(VMODULES[i].name);
        if (!_strnicmp(name, VMODULES[i].name, n) && (!name[n] || !_stricmp(name + n, ".dll"))) return i;
    }
    return -1;
}

static uint32_t vmodule_proc(uint32_t handle, uint32_t name) {
    static uint32_t cache[64];
    for (int i = 0; i < (int)(sizeof VMODULES / sizeof *VMODULES); i++) {
        if (VMODULES[i].handle != handle) continue;
        const struct VFunc *f = VMODULES[i].funcs;
        for (int k = 0; f[k].name; k++)
            if (name < 0x10000 ? f[k].ordinal == name : !strcmp(f[k].name, gstr(name))) {
                uint32_t slot = (uint32_t)(i * 8 + k) & 63;
                if (!cache[slot]) cache[slot] = native_register(f[k].fn);
                return cache[slot];
            }
    }
    return 0;
}

IMPORT(KERNEL32, LoadLibraryA) {
    const char *name = gstr(ARG(0));
    const ModuleInfo *m = module_by_name(name);
    if (m) RETURN_STDCALL(1, m->base);
    int v = vmodule_by_name(name);
    if (v >= 0) {
        logf_("[kernel32] LoadLibraryA(\"%s\") -> runtime's emulation\n", name);
        RETURN_STDCALL(1, VMODULES[v].handle);
    }
    logf_("[kernel32] LoadLibraryA(\"%s\") -> not provided\n", name);
    g_last_error = ERROR_MOD_NOT_FOUND;
    RETURN_STDCALL(1, 0);
}
IMPORT(KERNEL32, FreeLibrary) { RETURN_STDCALL(1, 1); }

/* ---------------------------------------------------------------- harmless */

IMPORT(KERNEL32, SetStdHandle)            { RETURN_STDCALL(2, 1); }
IMPORT(KERNEL32, SetEnvironmentVariableA) { RETURN_STDCALL(2, 1); }
IMPORT(KERNEL32, SetConsoleCtrlHandler)   { RETURN_STDCALL(2, 1); }
IMPORT(KERNEL32, SetThreadPriority)       { RETURN_STDCALL(2, 1); }
IMPORT(KERNEL32, EnumSystemLocalesA)      { RETURN_STDCALL(2, 1); }

IMPORT(KERNEL32, OutputDebugStringW) {
    logf_("[debug] %ls", (const wchar_t *)(RAM + ARG(0)));
    RETURN_STDCALL(1, 0);
}

IMPORT(KERNEL32, FormatMessageA) {
    logf_("[kernel32] FormatMessageA(flags %08X, id %08X) -> not provided\n", ARG(0), ARG(2));
    RETURN_STDCALL(7, 0);
}

/* -------------------------------------------- exceptions (not supported yet) */

IMPORT(KERNEL32, RaiseException) {
    fatal(c, "guest RaiseException(code %08X, flags %X, %u args) - SEH is not implemented yet",
          ARG(0), ARG(1), ARG(2));
}
IMPORT(KERNEL32, RtlUnwind)                 { fatal(c, "guest RtlUnwind - SEH is not implemented yet"); }
IMPORT(KERNEL32, UnhandledExceptionFilter)  { fatal(c, "guest UnhandledExceptionFilter called"); }
IMPORT(KERNEL32, FatalAppExitA)             { fatal(c, "guest FatalAppExitA: %s", gstr(ARG(1))); }
