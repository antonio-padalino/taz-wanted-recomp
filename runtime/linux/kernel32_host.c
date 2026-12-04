/* Linux build: the host-side KERNEL32 subset the runtime uses, on POSIX.
 *
 * Handles are small integers (HANDLE_BASE + 4 * slot) because the runtime hands host handles to
 * the guest as 32-bit values. Waitable objects (events, mutexes, threads) share one lock and one
 * condition variable, which keeps WaitForMultipleObjects simple; the game waits rarely.
 * File names are host paths in which '\' and '/' both separate components and every component
 * matches case-insensitively, as on Windows (the game asks for "PAKS\\Foo.PAK" and so on). */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <ctype.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <windows.h>

#define HANDLE_BASE 0x1000u
#define MAX_HANDLES 4096

typedef enum { H_FREE, H_FILE, H_EVENT, H_MUTEX, H_THREAD, H_FIND } HType;

typedef struct {
    HType type;
    union {
        struct { int fd; } file;
        struct { int signaled, manual; } event;
        struct { pid_t owner; int count; } mutex;
        struct {
            pthread_t th;
            pid_t tid;
            int started, done, suspended;
            DWORD code;
            LPTHREAD_START_ROUTINE fn;
            void *param;
        } thread;
        struct { char **names; int n, next; char dir[PATH_MAX]; } find;
    };
} Obj;

static Obj objs[MAX_HANDLES];
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sync_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sync_cond;
static pthread_once_t sync_once = PTHREAD_ONCE_INIT;
static _Thread_local DWORD last_error;

static void sync_init(void) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&sync_cond, &a);
}

static HANDLE new_handle(HType type, Obj **out) {
    pthread_once(&sync_once, sync_init);
    pthread_mutex_lock(&table_lock);
    for (int i = 0; i < MAX_HANDLES; i++)
        if (objs[i].type == H_FREE) {
            memset(&objs[i], 0, sizeof objs[i]);
            objs[i].type = type;
            pthread_mutex_unlock(&table_lock);
            *out = &objs[i];
            return (HANDLE)(uintptr_t)(HANDLE_BASE + 4u * (unsigned)i);
        }
    pthread_mutex_unlock(&table_lock);
    *out = NULL;
    return NULL;
}

static Obj *obj_of(HANDLE h, HType type) {
    uintptr_t v = (uintptr_t)h;
    if (v < HANDLE_BASE || (v - HANDLE_BASE) % 4 || (v - HANDLE_BASE) / 4 >= MAX_HANDLES) return NULL;
    Obj *o = &objs[(v - HANDLE_BASE) / 4];
    return o->type != H_FREE && (type == H_FREE || o->type == type) ? o : NULL;
}

static DWORD err_from_errno(int e) {
    switch (e) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: case EISDIR: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_FILE_EXISTS;
    case EMFILE: case ENFILE: return ERROR_TOO_MANY_OPEN_FILES;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
    case EBADF: return ERROR_INVALID_HANDLE;
    default: return ERROR_INVALID_FUNCTION;
    }
}
static void set_errno_error(void) { last_error = err_from_errno(errno); }

/* ------------------------------------------------------------- processes */

DWORD GetLastError(void) { return last_error; }
void SetLastError(DWORD e) { last_error = e; }
DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
DWORD GetCurrentThreadId(void) { return (DWORD)syscall(SYS_gettid); }

/* Like Windows: the other threads just stop. exit() would run DXVK's and SDL's teardown while
 * the audio and render threads are still running, which can hang the process on quit. */
_Noreturn void ExitProcess(UINT code) {
    fflush(NULL);
    _exit((int)code);
}

DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR buf, DWORD n) {
    const char *v = getenv(name);
    if (!v) { last_error = ERROR_ENVVAR_NOT_FOUND; return 0; }
    size_t len = strlen(v);
    if (len + 1 > n) return (DWORD)len + 1;
    memcpy(buf, v, len + 1);
    return (DWORD)len;
}

BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) {
    return (value ? setenv(name, value, 1) : unsetenv(name)) == 0;
}

static void to_slashes(char *s) {
    for (; *s; s++)
        if (*s == '\\') *s = '/';
}

DWORD GetFullPathNameA(LPCSTR path, DWORD n, LPSTR buf, LPSTR *file_part) {
    char tmp[PATH_MAX * 2];
    if (path[0] == '/' || path[0] == '\\') snprintf(tmp, sizeof tmp, "%s", path);
    else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, ".");
        snprintf(tmp, sizeof tmp, "%s/%s", cwd, path);
    }
    to_slashes(tmp);
    size_t len = strlen(tmp);
    if (len + 1 > n) return (DWORD)len + 1;
    memcpy(buf, tmp, len + 1);
    if (file_part) {
        char *s = strrchr(buf, '/');
        *file_part = s ? s + 1 : buf;
    }
    return (DWORD)len;
}

/* ---------------------------------------------------------------- modules
 * "x.dll" loads DXVK-native's libdxvk_x.so (next to the requested path first); XInput DLLs are
 * the runtime's own SDL implementation (input_sdl.c). */

#define XINPUT_MODULE ((HMODULE)(uintptr_t)0x58494E50u)
DWORD host_xinput_get_state(DWORD index, void *state);

static int is_xinput(const char *name) {
    const char *b = strrchr(name, '\\');
    b = b ? b + 1 : name;
    return !strncasecmp(b, "xinput", 6);
}

static void *dl_for(const char *name, int flags) {
    char path[PATH_MAX], dir[PATH_MAX], stem[64];
    snprintf(path, sizeof path, "%s", name);
    to_slashes(path);
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(dir, sizeof dir, "%.*s", (int)(base - path), path);
    size_t k = 0;
    for (const char *p = base; *p && *p != '.' && k + 1 < sizeof stem; p++) stem[k++] = (char)tolower((unsigned char)*p);
    stem[k] = 0;
    if (strstr(base, ".so")) {                          /* a full path, else the library search path */
        void *h = dlopen(path, flags);
        return h ? h : dlopen(base, flags);
    }
    const char *candidates[] = {"%slibdxvk_%s.so.0", "%slibdxvk_%s.so", "%slib%s.so"};
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < sizeof candidates / sizeof *candidates; i++) {
            char p[PATH_MAX];
            snprintf(p, sizeof p, candidates[i], pass ? "" : dir, stem);
            if (!pass && !dir[0]) continue;
            void *h = dlopen(p, flags);
            if (h) return h;
        }
    return NULL;
}

HMODULE GetModuleHandleA(LPCSTR name) {
    if (!name) return (HMODULE)(uintptr_t)0x00400000u;
    return dl_for(name, RTLD_NOW | RTLD_NOLOAD);
}

HMODULE LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
    (void)file; (void)flags;
    if (is_xinput(name)) return XINPUT_MODULE;
    void *h = dl_for(name, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        fprintf(stderr, "[host] LoadLibrary(\"%s\"): %s\n", name, dlerror());
        last_error = ERROR_MOD_NOT_FOUND;
    }
    return h;
}

HMODULE LoadLibraryA(LPCSTR name) { return LoadLibraryExA(name, NULL, 0); }
BOOL FreeLibrary(HMODULE m) { (void)m; return TRUE; }

FARPROC GetProcAddress(HMODULE m, LPCSTR name) {
    if (m == XINPUT_MODULE) return !strcmp(name, "XInputGetState") ? (FARPROC)host_xinput_get_state : NULL;
    if ((uintptr_t)name < 0x10000) return NULL;     /* by ordinal */
    void *p = dlsym(m, name);
    if (!p) last_error = ERROR_PROC_NOT_FOUND;
    return p;
}

DWORD GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD n) {
    (void)m;
    ssize_t len = readlink("/proc/self/exe", buf, n ? n - 1 : 0);
    if (len < 0) len = 0;
    buf[len] = 0;
    return (DWORD)len;
}

/* ---------------------------------------------------------------- memory */

static int prot_of(DWORD p) {
    switch (p & 0xFF) {
    case PAGE_NOACCESS: return PROT_NONE;
    case PAGE_READONLY: return PROT_READ;
    case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return PROT_READ | PROT_WRITE;
    }
}

static void page_range(void *addr, SIZE_T size, uintptr_t *start, size_t *len) {
    uintptr_t ps = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a = (uintptr_t)addr & ~(ps - 1), e = ((uintptr_t)addr + size + ps - 1) & ~(ps - 1);
    *start = a;
    *len = e - a;
}

LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD protect) {
    if (!addr) {
        int prot = type & MEM_COMMIT ? prot_of(protect) : PROT_NONE;
        void *p = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) { set_errno_error(); return NULL; }
        return p;
    }
    if (type & MEM_COMMIT) {
        uintptr_t a;
        size_t len;
        page_range(addr, size, &a, &len);
        if (mprotect((void *)a, len, prot_of(protect))) { set_errno_error(); return NULL; }
    }
    return addr;
}

BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type) {
    if (type & MEM_DECOMMIT) {
        uintptr_t a;
        size_t len;
        page_range(addr, size, &a, &len);
        madvise((void *)a, len, MADV_DONTNEED);        /* recommitted pages read as zero again */
        mprotect((void *)a, len, PROT_NONE);
    }
    return TRUE;                                        /* MEM_RELEASE: the reservation stays */
}

BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD protect, PDWORD old) {
    uintptr_t a;
    size_t len;
    page_range(addr, size, &a, &len);
    if (old) *old = PAGE_READWRITE;
    return mprotect((void *)a, len, prot_of(protect)) == 0;
}

SIZE_T VirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION mi, SIZE_T n) {
    if (n < sizeof *mi) return 0;
    memset(mi, 0, sizeof *mi);
    mi->BaseAddress = mi->AllocationBase = (PVOID)addr;
    mi->State = MEM_COMMIT;
    mi->Protect = PAGE_READWRITE;
    return sizeof *mi;
}

/* --------------------------------------------- crashes: vectored handler */

static PVECTORED_EXCEPTION_HANDLER veh;

static void alt_stack(void) {
    stack_t ss = {.ss_size = 1 << 16, .ss_flags = 0};
    ss.ss_sp = malloc(ss.ss_size);
    sigaltstack(&ss, NULL);
}

/* Where in host code a fault happened: module + offset per frame (addr2line -e taz OFFSET) */
static void host_backtrace(uintptr_t rip) {
    void *frames[32];
    int n = backtrace(frames, 32);
    frames[0] = (void *)rip;                            /* the signal frame hides the faulting one */
    for (int i = 0; i < n; i++) {
        Dl_info di;
        if (dladdr(frames[i], &di) && di.dli_fname) {
            const char *base = strrchr(di.dli_fname, '/');
            fprintf(stderr, "  host #%d %s+0x%lx %s\n", i, base ? base + 1 : di.dli_fname,
                    (unsigned long)((uintptr_t)frames[i] - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "");
        } else
            fprintf(stderr, "  host #%d %p\n", i, frames[i]);
    }
}

static void on_signal(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    host_backtrace((uintptr_t)uc->uc_mcontext.gregs[REG_RIP]);
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP], fault = (uintptr_t)si->si_addr;
    EXCEPTION_RECORD er = {0};
    er.ExceptionCode = fault + 0x10000 > sp && fault < sp + 0x10000 ? EXCEPTION_STACK_OVERFLOW : EXCEPTION_ACCESS_VIOLATION;
    er.ExceptionAddress = (void *)uc->uc_mcontext.gregs[REG_RIP];
    er.NumberParameters = 2;
    er.ExceptionInformation[0] = (uc->uc_mcontext.gregs[REG_ERR] & 2) ? 1 : 0;
    er.ExceptionInformation[1] = fault;
    EXCEPTION_POINTERS ep = {&er, uc};
    if (veh && veh(&ep) == EXCEPTION_CONTINUE_EXECUTION) return;
    signal(sig, SIG_DFL);                               /* re-faults into the default action */
}

PVOID AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER h) {
    (void)first;
    veh = h;
    alt_stack();
    struct sigaction sa = {0};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    return (PVOID)h;
}

/* --------------------------------------------------------------- threads */

static void *thread_start(void *p) {
    Obj *o = p;
    alt_stack();
    pthread_mutex_lock(&sync_lock);
    o->thread.tid = (pid_t)syscall(SYS_gettid);
    o->thread.started = 1;
    pthread_cond_broadcast(&sync_cond);
    while (o->thread.suspended) pthread_cond_wait(&sync_cond, &sync_lock);
    pthread_mutex_unlock(&sync_lock);
    DWORD code = o->thread.fn(o->thread.param);
    pthread_mutex_lock(&sync_lock);
    o->thread.code = code;
    o->thread.done = 1;
    pthread_cond_broadcast(&sync_cond);
    pthread_mutex_unlock(&sync_lock);
    return NULL;
}

HANDLE CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID param, DWORD flags,
                    LPDWORD tid) {
    (void)sa;
    Obj *o;
    HANDLE h = new_handle(H_THREAD, &o);
    if (!h) { last_error = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    o->thread.fn = fn;
    o->thread.param = param;
    o->thread.suspended = (flags & CREATE_SUSPENDED) != 0;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack > (1u << 20) ? stack : (1u << 20));
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&o->thread.th, &a, thread_start, o);
    pthread_attr_destroy(&a);
    if (r) { o->type = H_FREE; last_error = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    pthread_mutex_lock(&sync_lock);
    while (!o->thread.started) pthread_cond_wait(&sync_cond, &sync_lock);
    pthread_mutex_unlock(&sync_lock);
    if (tid) *tid = (DWORD)o->thread.tid;
    return h;
}

DWORD ResumeThread(HANDLE h) {
    Obj *o = obj_of(h, H_THREAD);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return (DWORD)-1; }
    pthread_mutex_lock(&sync_lock);
    DWORD was = (DWORD)o->thread.suspended;
    o->thread.suspended = 0;
    pthread_cond_broadcast(&sync_cond);
    pthread_mutex_unlock(&sync_lock);
    return was;
}

BOOL SetThreadPriority(HANDLE h, int prio) { (void)h; (void)prio; return TRUE; }

/* ---------------------------------------------------- events and mutexes */

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name) {
    (void)sa; (void)name;
    Obj *o;
    HANDLE h = new_handle(H_EVENT, &o);
    if (h) { o->event.manual = manual; o->event.signaled = initial; }
    return h;
}

static BOOL set_event(HANDLE h, int v) {
    Obj *o = obj_of(h, H_EVENT);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return FALSE; }
    pthread_mutex_lock(&sync_lock);
    o->event.signaled = v;
    if (v) pthread_cond_broadcast(&sync_cond);
    pthread_mutex_unlock(&sync_lock);
    return TRUE;
}
BOOL SetEvent(HANDLE h) { return set_event(h, 1); }
BOOL ResetEvent(HANDLE h) { return set_event(h, 0); }

HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCSTR name) {
    (void)sa; (void)name;
    Obj *o;
    HANDLE h = new_handle(H_MUTEX, &o);
    if (h && owned) { o->mutex.owner = (pid_t)syscall(SYS_gettid); o->mutex.count = 1; }
    return h;
}

BOOL ReleaseMutex(HANDLE h) {
    Obj *o = obj_of(h, H_MUTEX);
    pid_t me = (pid_t)syscall(SYS_gettid);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return FALSE; }
    pthread_mutex_lock(&sync_lock);
    BOOL ok = o->mutex.owner == me;
    if (ok && --o->mutex.count == 0) { o->mutex.owner = 0; pthread_cond_broadcast(&sync_cond); }
    pthread_mutex_unlock(&sync_lock);
    return ok;
}

static int is_signaled(Obj *o, pid_t me) {
    switch (o->type) {
    case H_EVENT: return o->event.signaled;
    case H_MUTEX: return o->mutex.owner == 0 || o->mutex.owner == me;
    case H_THREAD: return o->thread.done;
    default: return 1;
    }
}

static void acquire(Obj *o, pid_t me) {
    if (o->type == H_EVENT && !o->event.manual) o->event.signaled = 0;
    if (o->type == H_MUTEX) { o->mutex.owner = me; o->mutex.count++; }
}

DWORD WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms) {
    Obj *o[MAXIMUM_WAIT_OBJECTS];
    if (n == 0 || n > MAXIMUM_WAIT_OBJECTS) { last_error = ERROR_INVALID_PARAMETER; return WAIT_FAILED; }
    for (DWORD i = 0; i < n; i++)
        if (!(o[i] = obj_of(h[i], H_FREE))) { last_error = ERROR_INVALID_HANDLE; return WAIT_FAILED; }
    pid_t me = (pid_t)syscall(SYS_gettid);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    if (ms != INFINITE) {
        deadline.tv_sec += ms / 1000;
        deadline.tv_nsec += (long)(ms % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }
    }
    pthread_once(&sync_once, sync_init);
    pthread_mutex_lock(&sync_lock);
    DWORD r = WAIT_TIMEOUT;
    for (;;) {
        if (all) {
            DWORD k = 0;
            while (k < n && is_signaled(o[k], me)) k++;
            if (k == n) {
                for (k = 0; k < n; k++) acquire(o[k], me);
                r = WAIT_OBJECT_0;
                break;
            }
        } else {
            DWORD k = 0;
            while (k < n && !is_signaled(o[k], me)) k++;
            if (k < n) { acquire(o[k], me); r = WAIT_OBJECT_0 + k; break; }
        }
        if (ms == 0) break;
        int e = ms == INFINITE ? pthread_cond_wait(&sync_cond, &sync_lock)
                               : pthread_cond_timedwait(&sync_cond, &sync_lock, &deadline);
        if (e == ETIMEDOUT) ms = 0;                     /* one last check */
    }
    pthread_mutex_unlock(&sync_lock);
    return r;
}

DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return WaitForMultipleObjects(1, &h, FALSE, ms); }

void Sleep(DWORD ms) {
    if (!ms) { sched_yield(); return; }
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}

void InitializeCriticalSection(LPCRITICAL_SECTION cs) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&cs->m, &a);
    pthread_mutexattr_destroy(&a);
}
void DeleteCriticalSection(LPCRITICAL_SECTION cs) { pthread_mutex_destroy(&cs->m); }

/* ------------------------------------------------------------------ time */

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

DWORD GetTickCount(void) { return (DWORD)(mono_ns() / 1000000ull); }
ULONGLONG GetTickCount64(void) { return mono_ns() / 1000000ull; }
DWORD timeGetTime(void) { return GetTickCount(); }
UINT timeBeginPeriod(UINT ms) { (void)ms; return 0; }
UINT timeEndPeriod(UINT ms) { (void)ms; return 0; }
BOOL QueryPerformanceCounter(LARGE_INTEGER *v) { v->QuadPart = (int64_t)(mono_ns() / 100); return TRUE; }
BOOL QueryPerformanceFrequency(LARGE_INTEGER *v) { v->QuadPart = 10000000; return TRUE; }

#define EPOCH_DIFF 11644473600ull       /* 1601-01-01 to 1970-01-01, in seconds */

static void tm_to_systemtime(const struct tm *tm, int ms, LPSYSTEMTIME t) {
    t->wYear = (WORD)(tm->tm_year + 1900);
    t->wMonth = (WORD)(tm->tm_mon + 1);
    t->wDayOfWeek = (WORD)tm->tm_wday;
    t->wDay = (WORD)tm->tm_mday;
    t->wHour = (WORD)tm->tm_hour;
    t->wMinute = (WORD)tm->tm_min;
    t->wSecond = (WORD)tm->tm_sec;
    t->wMilliseconds = (WORD)ms;
}

void GetLocalTime(LPSYSTEMTIME t) {
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    tm_to_systemtime(&tm, (int)(ts.tv_nsec / 1000000), t);
}

void GetSystemTime(LPSYSTEMTIME t) {
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    tm_to_systemtime(&tm, (int)(ts.tv_nsec / 1000000), t);
}

static void unix_to_filetime(int64_t sec, long nsec, LPFILETIME ft) {
    uint64_t v = ((uint64_t)sec + EPOCH_DIFF) * 10000000ull + (uint64_t)nsec / 100;
    ft->dwLowDateTime = (DWORD)v;
    ft->dwHighDateTime = (DWORD)(v >> 32);
}

void GetSystemTimeAsFileTime(LPFILETIME t) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    unix_to_filetime(ts.tv_sec, ts.tv_nsec, t);
}

static long gmt_offset(void) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    return tm.tm_gmtoff;
}

DWORD GetTimeZoneInformation(LPTIME_ZONE_INFORMATION tz) {
    memset(tz, 0, sizeof *tz);
    tz->Bias = (LONG)(-gmt_offset() / 60);
    return TIME_ZONE_ID_UNKNOWN;
}

BOOL FileTimeToLocalFileTime(const FILETIME *in, LPFILETIME out) {
    uint64_t v = ((uint64_t)in->dwHighDateTime << 32 | in->dwLowDateTime) + (uint64_t)(gmt_offset() * 10000000LL);
    out->dwLowDateTime = (DWORD)v;
    out->dwHighDateTime = (DWORD)(v >> 32);
    return TRUE;
}

BOOL FileTimeToSystemTime(const FILETIME *in, LPSYSTEMTIME out) {
    uint64_t v = (uint64_t)in->dwHighDateTime << 32 | in->dwLowDateTime;
    time_t sec = (time_t)(v / 10000000ull - EPOCH_DIFF);
    struct tm tm;
    gmtime_r(&sec, &tm);
    tm_to_systemtime(&tm, (int)(v % 10000000ull / 10000), out);
    return TRUE;
}

/* ------------------------------------------------------------------ files */

/* Resolve a Windows-style relative or absolute host path, matching each component
 * case-insensitively. Missing components are kept as written (for files about to be created).
 * Returns 1 if the whole path exists. */
int host_resolve_path(const char *in, char *out, size_t n) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", in);
    to_slashes(tmp);
    size_t len = 0;
    out[0] = 0;
    if (tmp[0] == '/') { snprintf(out, n, "/"); len = 1; }
    int exists = 1;
    char *save = NULL;
    for (char *c = strtok_r(tmp, "/", &save); c; c = strtok_r(NULL, "/", &save)) {
        const char *dir = len ? out : ".";
        char cand[PATH_MAX];
        const char *use = c;
        if (exists && strcmp(c, ".") && strcmp(c, "..")) {
            struct stat st;
            snprintf(cand, sizeof cand, "%s%s%s", len ? out : "", len && out[len - 1] != '/' ? "/" : "", c);
            if (stat(cand, &st)) {
                DIR *d = opendir(dir);
                struct dirent *e;
                use = NULL;
                while (d && (e = readdir(d)))
                    if (!strcasecmp(e->d_name, c)) { snprintf(cand, sizeof cand, "%s", e->d_name); use = cand; break; }
                if (d) closedir(d);
                if (!use) { use = c; exists = 0; }
            }
        }
        char piece[PATH_MAX];
        snprintf(piece, sizeof piece, "%s", use);
        len += (size_t)snprintf(out + len, n - len, "%s%s", len && out[len - 1] != '/' ? "/" : "", piece);
        if (len >= n) { len = n - 1; break; }
    }
    if (!out[0]) snprintf(out, n, ".");
    return exists;
}

FILE *host_fopen(const char *name, const char *mode) {
    char path[PATH_MAX];
    host_resolve_path(name, path, sizeof path);
#undef fopen
    return fopen(path, mode);
#define fopen host_fopen
}

HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition, DWORD flags,
                   HANDLE tmpl) {
    (void)share; (void)sa; (void)tmpl;
    char path[PATH_MAX];
    int existed = host_resolve_path(name, path, sizeof path);
    int write = (access & (GENERIC_WRITE | GENERIC_ALL)) != 0, read = (access & (GENERIC_READ | GENERIC_ALL)) != 0;
    int oflags = write ? (read ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disposition) {
    case CREATE_NEW: oflags |= O_CREAT | O_EXCL; break;
    case CREATE_ALWAYS: oflags |= O_CREAT | O_TRUNC; break;
    case OPEN_ALWAYS: oflags |= O_CREAT; break;
    case TRUNCATE_EXISTING: oflags |= O_TRUNC; break;
    default: break;
    }
    int fd = open(path, oflags | O_CLOEXEC, 0644);
    if (fd < 0) {
        set_errno_error();
        if (errno == ENOENT && !existed) {
            char parent[PATH_MAX];
            snprintf(parent, sizeof parent, "%s", path);
            char *s = strrchr(parent, '/');
            struct stat st;
            if (s && (*s = 0, stat(parent, &st))) last_error = ERROR_PATH_NOT_FOUND;
        }
        return INVALID_HANDLE_VALUE;
    }
    struct stat st;
    if (!fstat(fd, &st) && S_ISDIR(st.st_mode) && !(flags & 0x02000000)) {     /* FILE_FLAG_BACKUP_SEMANTICS */
        close(fd);
        last_error = ERROR_ACCESS_DENIED;
        return INVALID_HANDLE_VALUE;
    }
    Obj *o;
    HANDLE h = new_handle(H_FILE, &o);
    if (!h) { close(fd); last_error = ERROR_TOO_MANY_OPEN_FILES; return INVALID_HANDLE_VALUE; }
    o->file.fd = fd;
    last_error = existed && (disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS) ? ERROR_ALREADY_EXISTS : 0;
    return h;
}

static int fd_of(HANDLE h) {
    Obj *o = obj_of(h, H_FILE);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return -1; }
    return o->file.fd;
}

BOOL ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
    (void)ov;
    int fd = fd_of(h);
    if (got) *got = 0;
    if (fd < 0) return FALSE;
    size_t done = 0;
    while (done < n) {
        ssize_t r = read(fd, (char *)buf + done, n - done);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { set_errno_error(); if (got) *got = (DWORD)done; return FALSE; }
        if (r == 0) break;
        done += (size_t)r;
    }
    if (got) *got = (DWORD)done;
    return TRUE;
}

BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD put, LPOVERLAPPED ov) {
    (void)ov;
    int fd = fd_of(h);
    if (put) *put = 0;
    if (fd < 0) return FALSE;
    size_t done = 0;
    while (done < n) {
        ssize_t r = write(fd, (const char *)buf + done, n - done);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { set_errno_error(); if (put) *put = (DWORD)done; return FALSE; }
        done += (size_t)r;
    }
    if (put) *put = (DWORD)done;
    return TRUE;
}

static int whence_of(DWORD method) { return method == FILE_CURRENT ? SEEK_CUR : method == FILE_END ? SEEK_END : SEEK_SET; }

DWORD SetFilePointer(HANDLE h, LONG lo, PLONG hi, DWORD method) {
    int fd = fd_of(h);
    if (fd < 0) return INVALID_SET_FILE_POINTER;
    int64_t off = hi ? (int64_t)((uint64_t)(uint32_t)*hi << 32 | (uint32_t)lo) : (int64_t)lo;
    off_t pos = lseek(fd, off, whence_of(method));
    if (pos < 0) { last_error = ERROR_INVALID_PARAMETER; return INVALID_SET_FILE_POINTER; }
    if (hi) *hi = (LONG)((uint64_t)pos >> 32);
    last_error = 0;
    return (DWORD)pos;
}

BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER pos, LARGE_INTEGER *out, DWORD method) {
    int fd = fd_of(h);
    if (fd < 0) return FALSE;
    off_t p = lseek(fd, pos.QuadPart, whence_of(method));
    if (p < 0) { last_error = ERROR_INVALID_PARAMETER; return FALSE; }
    if (out) out->QuadPart = p;
    return TRUE;
}

DWORD GetFileSize(HANDLE h, LPDWORD hi) {
    struct stat st;
    int fd = fd_of(h);
    if (fd < 0 || fstat(fd, &st)) return INVALID_FILE_SIZE;
    if (hi) *hi = (DWORD)((uint64_t)st.st_size >> 32);
    return (DWORD)st.st_size;
}

static DWORD attributes_of(const struct stat *st) {
    DWORD a = S_ISDIR(st->st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    if (!(st->st_mode & S_IWUSR)) a |= FILE_ATTRIBUTE_READONLY;
    return a;
}

BOOL GetFileInformationByHandle(HANDLE h, LPBY_HANDLE_FILE_INFORMATION info) {
    struct stat st;
    int fd = fd_of(h);
    if (fd < 0 || fstat(fd, &st)) return FALSE;
    memset(info, 0, sizeof *info);
    info->dwFileAttributes = attributes_of(&st);
    unix_to_filetime(st.st_ctim.tv_sec, st.st_ctim.tv_nsec, &info->ftCreationTime);
    unix_to_filetime(st.st_atim.tv_sec, st.st_atim.tv_nsec, &info->ftLastAccessTime);
    unix_to_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec, &info->ftLastWriteTime);
    info->dwVolumeSerialNumber = (DWORD)st.st_dev;
    info->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
    info->nFileSizeLow = (DWORD)st.st_size;
    info->nNumberOfLinks = (DWORD)st.st_nlink;
    info->nFileIndexHigh = (DWORD)((uint64_t)st.st_ino >> 32);
    info->nFileIndexLow = (DWORD)st.st_ino;
    return TRUE;
}

DWORD GetFileType(HANDLE h) { return obj_of(h, H_FILE) ? FILE_TYPE_DISK : FILE_TYPE_UNKNOWN; }
BOOL FlushFileBuffers(HANDLE h) { int fd = fd_of(h); return fd >= 0 && fsync(fd) == 0; }

BOOL SetEndOfFile(HANDLE h) {
    int fd = fd_of(h);
    if (fd < 0) return FALSE;
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || ftruncate(fd, pos)) { set_errno_error(); return FALSE; }
    return TRUE;
}

BOOL DeleteFileA(LPCSTR name) {
    char path[PATH_MAX];
    if (!host_resolve_path(name, path, sizeof path)) { last_error = ERROR_FILE_NOT_FOUND; return FALSE; }
    if (unlink(path)) { set_errno_error(); return FALSE; }
    return TRUE;
}

DWORD GetFileAttributesA(LPCSTR name) {
    char path[PATH_MAX];
    struct stat st;
    if (!host_resolve_path(name, path, sizeof path) || stat(path, &st)) {
        last_error = ERROR_FILE_NOT_FOUND;
        return INVALID_FILE_ATTRIBUTES;
    }
    return attributes_of(&st);
}

BOOL CreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    (void)sa;
    char path[PATH_MAX];
    if (host_resolve_path(name, path, sizeof path)) { last_error = ERROR_ALREADY_EXISTS; return FALSE; }
    if (mkdir(path, 0755)) { set_errno_error(); if (errno == ENOENT) last_error = ERROR_PATH_NOT_FOUND; return FALSE; }
    return TRUE;
}

/* FindFirstFile: the directory is listed and sorted once (NTFS lists names in order) */
static int fill_find(Obj *o, LPWIN32_FIND_DATAA d) {
    if (o->find.next >= o->find.n) { last_error = ERROR_NO_MORE_FILES; return 0; }
    const char *name = o->find.names[o->find.next++];
    char full[PATH_MAX * 2];
    struct stat st;
    snprintf(full, sizeof full, "%s/%s", o->find.dir, name);
    memset(d, 0, sizeof *d);
    if (!stat(full, &st)) {
        d->dwFileAttributes = attributes_of(&st);
        unix_to_filetime(st.st_ctim.tv_sec, st.st_ctim.tv_nsec, &d->ftCreationTime);
        unix_to_filetime(st.st_atim.tv_sec, st.st_atim.tv_nsec, &d->ftLastAccessTime);
        unix_to_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec, &d->ftLastWriteTime);
        d->nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32);
        d->nFileSizeLow = (DWORD)st.st_size;
    }
    snprintf(d->cFileName, sizeof d->cFileName, "%s", name);
    return 1;
}

static int name_cmp(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }

static void free_find(Obj *o) {
    for (int i = 0; i < o->find.n; i++) free(o->find.names[i]);
    free(o->find.names);
}

HANDLE FindFirstFileA(LPCSTR pattern, LPWIN32_FIND_DATAA d) {
    char tmp[PATH_MAX], dir[PATH_MAX], pat[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", pattern);
    to_slashes(tmp);
    char *slash = strrchr(tmp, '/');
    snprintf(pat, sizeof pat, "%s", slash ? slash + 1 : tmp);
    if (slash) { *slash = 0; if (!host_resolve_path(tmp[0] ? tmp : "/", dir, sizeof dir)) { last_error = ERROR_PATH_NOT_FOUND; return INVALID_HANDLE_VALUE; } }
    else snprintf(dir, sizeof dir, ".");
    if (!strcmp(pat, "*.*")) strcpy(pat, "*");
    DIR *dd = opendir(dir);
    if (!dd) { last_error = ERROR_PATH_NOT_FOUND; return INVALID_HANDLE_VALUE; }
    Obj *o;
    HANDLE h = new_handle(H_FIND, &o);
    if (!h) { closedir(dd); last_error = ERROR_NOT_ENOUGH_MEMORY; return INVALID_HANDLE_VALUE; }
    snprintf(o->find.dir, sizeof o->find.dir, "%s", dir);
    int cap = 0;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (fnmatch(pat, e->d_name, FNM_CASEFOLD)) continue;
        if (o->find.n == cap) {
            cap = cap ? cap * 2 : 32;
            o->find.names = realloc(o->find.names, (size_t)cap * sizeof *o->find.names);
        }
        o->find.names[o->find.n++] = strdup(e->d_name);
    }
    closedir(dd);
    qsort(o->find.names, (size_t)o->find.n, sizeof *o->find.names, name_cmp);
    if (!fill_find(o, d)) {
        free_find(o);
        o->type = H_FREE;
        last_error = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

BOOL FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA d) {
    Obj *o = obj_of(h, H_FIND);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return FALSE; }
    return fill_find(o, d);
}

BOOL FindClose(HANDLE h) { return CloseHandle(h); }

BOOL CloseHandle(HANDLE h) {
    Obj *o = obj_of(h, H_FREE);
    if (!o) { last_error = ERROR_INVALID_HANDLE; return FALSE; }
    switch (o->type) {
    case H_FILE: close(o->file.fd); break;
    case H_FIND: free_find(o); break;
    case H_THREAD: return TRUE;         /* the thread object stays: it may still be running */
    default: break;
    }
    pthread_mutex_lock(&table_lock);
    o->type = H_FREE;
    pthread_mutex_unlock(&table_lock);
    return TRUE;
}

/* ---------------------------------------------------------- .ini profiles */

static char *read_all(const char *file) {
    char path[PATH_MAX];
    if (!host_resolve_path(file, path, sizeof path)) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    s[fread(s, 1, (size_t)n, f)] = 0;
    fclose(f);
    return s;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

/* walks the file line by line; returns the value of section/key (malloc'd) or NULL */
static char *ini_lookup(const char *file, const char *section, const char *key) {
    char *text = read_all(file), *result = NULL, *save = NULL;
    if (!text) return NULL;
    int in = 0;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *l = trim(line);
        if (*l == '[') {
            char *e = strchr(l, ']');
            if (e) *e = 0;
            in = !strcasecmp(trim(l + 1), section);
        } else if (in && *l && *l != ';') {
            char *eq = strchr(l, '=');
            if (!eq) continue;
            *eq = 0;
            if (strcasecmp(trim(l), key)) continue;
            char *v = trim(eq + 1);
            size_t n = strlen(v);
            if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) { v[n - 1] = 0; v++; }
            result = strdup(v);
            break;
        }
    }
    free(text);
    return result;
}

DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file) {
    if (!n) return 0;
    char *v = section && key ? ini_lookup(file, section, key) : NULL;
    const char *s = v ? v : def ? def : "";
    size_t len = strlen(s);
    if (len >= n) len = n - 1;
    memcpy(out, s, len);
    out[len] = 0;
    free(v);
    return (DWORD)len;
}

UINT GetPrivateProfileIntA(LPCSTR section, LPCSTR key, INT def, LPCSTR file) {
    char *v = ini_lookup(file, section, key);
    if (!v) return (UINT)def;
    UINT r = (UINT)strtol(v, NULL, 10);
    free(v);
    return r;
}

BOOL WritePrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR value, LPCSTR file) {
    char path[PATH_MAX];
    host_resolve_path(file, path, sizeof path);
    char *text = read_all(file);
    size_t cap = (text ? strlen(text) : 0) + strlen(section) + (key ? strlen(key) : 0) + (value ? strlen(value) : 0) + 64;
    char *out = malloc(cap);
    size_t len = 0;
    int in = 0, done = !key, found_section = 0;
    char *save = NULL;
    for (char *line = text ? strtok_r(text, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        char copy[1024];
        snprintf(copy, sizeof copy, "%s", line);
        char *l = trim(copy);
        if (*l == '[') {
            if (in && !done && value) { len += (size_t)sprintf(out + len, "%s=%s\n", key, value); done = 1; }
            char *e = strchr(l, ']');
            if (e) *e = 0;
            in = !strcasecmp(trim(l + 1), section);
            found_section |= in;
            if (in && !key) continue;               /* deleting the whole section */
        } else if (in && !key) {
            continue;
        } else if (in && !done) {
            char *eq = strchr(l, '=');
            if (eq) {
                *eq = 0;
                if (!strcasecmp(trim(l), key)) {
                    if (value) len += (size_t)sprintf(out + len, "%s=%s\n", key, value);
                    done = 1;
                    continue;
                }
            }
        }
        char *raw = trim(line);
        len += (size_t)sprintf(out + len, "%s\n", raw);
    }
    if (!done && value) {
        if (!in) len += (size_t)sprintf(out + len, "%s[%s]\n", len ? "\n" : "", section);
        len += (size_t)sprintf(out + len, "%s=%s\n", key, value);
    }
    (void)found_section;
    FILE *f = fopen(path, "wb");
    BOOL ok = f && fwrite(out, 1, len, f) == len;
    if (f) fclose(f);
    free(out);
    free(text);
    return ok;
}

/* ----------------------------------------------------------------- locale
 * The game's C runtime sees a US English Windows with code page 1252; text is Latin-1. */

LCID GetUserDefaultLCID(void) { return 0x0409; }
BOOL IsValidCodePage(UINT cp) { return cp == 1252 || cp == 437 || cp == 850 || cp == 65001 || cp == 20127; }
BOOL IsValidLocale(LCID lcid, DWORD flags) { (void)lcid; (void)flags; return TRUE; }

static const char *locale_info(LCTYPE type) {
    switch (type & 0xFFFF) {
    case 0x0001: return "0409";            /* LOCALE_ILANGUAGE */
    case 0x0003: return "ENU";             /* LOCALE_SABBREVLANGNAME */
    case 0x0005: return "1";               /* LOCALE_ICOUNTRY */
    case 0x0007: return "USA";             /* LOCALE_SABBREVCTRYNAME */
    case 0x000B: return "437";             /* LOCALE_IDEFAULTCODEPAGE */
    case 0x000C: return ",";               /* LOCALE_SLIST */
    case 0x000E: return ".";               /* LOCALE_SDECIMAL */
    case 0x000F: return ",";               /* LOCALE_STHOUSAND */
    case 0x0010: return "3;0";             /* LOCALE_SGROUPING */
    case 0x0014: return "$";               /* LOCALE_SCURRENCY */
    case 0x0015: return ".";               /* LOCALE_SMONDECIMALSEP */
    case 0x0016: return ",";               /* LOCALE_SMONTHOUSANDSEP */
    case 0x0017: return "3;0";             /* LOCALE_SMONGROUPING */
    case 0x0018: return "2";               /* LOCALE_ICURRDIGITS */
    case 0x001B: return "0";               /* LOCALE_ICURRENCY */
    case 0x001C: return "0";               /* LOCALE_INEGCURR */
    case 0x001D: return "/";               /* LOCALE_SDATE */
    case 0x001E: return ":";               /* LOCALE_STIME */
    case 0x001F: return "M/d/yyyy";        /* LOCALE_SSHORTDATE */
    case 0x0020: return "dddd, MMMM dd, yyyy";
    case 0x0021: return "0";               /* LOCALE_IDATE */
    case 0x0023: return "0";               /* LOCALE_ITIME */
    case 0x0028: return "AM";
    case 0x0029: return "PM";
    case 0x0050: return "";                /* LOCALE_SPOSITIVESIGN */
    case 0x0051: return "-";               /* LOCALE_SNEGATIVESIGN */
    case 0x1001: return "English";         /* LOCALE_SENGLANGUAGE */
    case 0x1002: return "United States";   /* LOCALE_SENGCOUNTRY */
    case 0x1004: return "1252";            /* LOCALE_IDEFAULTANSICODEPAGE */
    case 0x1005: return "0";               /* LOCALE_ITIMEMARKPOSN */
    default: return NULL;
    }
}

int GetLocaleInfoA(LCID lcid, LCTYPE type, LPSTR out, int n) {
    (void)lcid;
    const char *s = locale_info(type);
    if (!s) { last_error = ERROR_INVALID_PARAMETER; return 0; }
    int len = (int)strlen(s) + 1;
    if (!n) return len;
    if (n < len) { last_error = ERROR_INSUFFICIENT_BUFFER; return 0; }
    memcpy(out, s, (size_t)len);
    return len;
}

int GetLocaleInfoW(LCID lcid, LCTYPE type, uint16_t *out, int n) {
    (void)lcid;
    const char *s = locale_info(type);
    if (!s) { last_error = ERROR_INVALID_PARAMETER; return 0; }
    int len = (int)strlen(s) + 1;
    if (!n) return len;
    if (n < len) { last_error = ERROR_INSUFFICIENT_BUFFER; return 0; }
    for (int i = 0; i < len; i++) out[i] = (uint8_t)s[i];
    return len;
}

static int l1_upper(unsigned c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7); }
static int l1_lower(unsigned c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c <= 0xFF && c != 0xF7); }
static unsigned l1_toupper(unsigned c) { return (l1_lower(c) && c != 0xDF && c != 0xFF) ? c - 0x20 : c; }
static unsigned l1_tolower(unsigned c) { return (l1_upper(c)) ? c + 0x20 : c; }

static WORD ctype1(unsigned c) {
    WORD t = 0;
    if (l1_upper(c)) t |= C1_UPPER | C1_ALPHA;
    if (l1_lower(c)) t |= C1_LOWER | C1_ALPHA;
    if (c >= '0' && c <= '9') t |= C1_DIGIT;
    if (c == ' ' || (c >= 9 && c <= 13) || c == 0xA0) t |= C1_SPACE;
    if (c == ' ' || c == '\t' || c == 0xA0) t |= C1_BLANK;
    if (c < 32 || c == 127) t |= C1_CNTRL;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= C1_XDIGIT;
    if (!(t & (C1_ALPHA | C1_DIGIT | C1_SPACE | C1_CNTRL)) && c > 32 && c != 127 && c != 0xA0 && c < 256) t |= C1_PUNCT;
    return t;
}

BOOL GetStringTypeA(LCID lcid, DWORD type, LPCSTR s, int n, LPWORD out) {
    (void)lcid;
    if (n < 0) n = (int)strlen(s) + 1;
    for (int i = 0; i < n; i++) out[i] = type == CT_CTYPE1 ? ctype1((uint8_t)s[i]) : 0;
    return TRUE;
}

BOOL GetStringTypeW(DWORD type, const uint16_t *s, int n, LPWORD out) {
    if (n < 0) { n = 0; while (s[n]) n++; n++; }
    for (int i = 0; i < n; i++) out[i] = type == CT_CTYPE1 && s[i] < 256 ? ctype1(s[i]) : 0;
    return TRUE;
}

int LCMapStringA(LCID lcid, DWORD flags, LPCSTR s, int n, LPSTR out, int outn) {
    (void)lcid;
    if (n < 0) n = (int)strlen(s) + 1;
    if (!outn) return n;
    if (outn < n) { last_error = ERROR_INSUFFICIENT_BUFFER; return 0; }
    for (int i = 0; i < n; i++) {
        unsigned c = (uint8_t)s[i];
        if (flags & (LCMAP_UPPERCASE | LCMAP_SORTKEY)) c = l1_toupper(c);
        else if (flags & LCMAP_LOWERCASE) c = l1_tolower(c);
        out[i] = (char)c;
    }
    return n;
}

int LCMapStringW(LCID lcid, DWORD flags, const uint16_t *s, int n, uint16_t *out, int outn) {
    (void)lcid;
    if (n < 0) { n = 0; while (s[n]) n++; n++; }
    if (!outn) return n;
    if (outn < n) { last_error = ERROR_INSUFFICIENT_BUFFER; return 0; }
    for (int i = 0; i < n; i++) {
        unsigned c = s[i];
        if (c < 256 && (flags & LCMAP_UPPERCASE)) c = l1_toupper(c);
        else if (c < 256 && (flags & LCMAP_LOWERCASE)) c = l1_tolower(c);
        out[i] = (uint16_t)c;
    }
    return n;
}

static int compare(DWORD flags, int (*at)(const void *, int), const void *a, int na, const void *b, int nb) {
    for (int i = 0;; i++) {
        if (i >= na || i >= nb) return na < nb ? CSTR_LESS_THAN : na > nb ? CSTR_GREATER_THAN : CSTR_EQUAL;
        unsigned x = (unsigned)at(a, i), y = (unsigned)at(b, i);
        if (flags & NORM_IGNORECASE) { x = l1_toupper(x); y = l1_toupper(y); }
        if (x != y) return x < y ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
    }
}
static int at_a(const void *s, int i) { return ((const uint8_t *)s)[i]; }
static int at_w(const void *s, int i) { return ((const uint16_t *)s)[i]; }

int CompareStringA(LCID lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb) {
    (void)lcid;
    if (na < 0) na = (int)strlen(a);
    if (nb < 0) nb = (int)strlen(b);
    return compare(flags, at_a, a, na, b, nb);
}

int CompareStringW(LCID lcid, DWORD flags, const uint16_t *a, int na, const uint16_t *b, int nb) {
    (void)lcid;
    if (na < 0) { na = 0; while (a[na]) na++; }
    if (nb < 0) { nb = 0; while (b[nb]) nb++; }
    return compare(flags, at_w, a, na, b, nb);
}
