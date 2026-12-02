/* Guest threads: each runs on a host thread with its own Ctx, guest stack and TEB. */
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define THREAD_TEB_BASE 0x7FF00000u     /* TEBs for extra threads, 8 KB apart below the main TEB */
#define MAX_THREADS     64
#define HOST_STACK      (32u << 20)     /* guest call depth maps onto the host stack */

static volatile LONG nthreads;

typedef struct { uint32_t start, param, stack_size; } Start;

static DWORD WINAPI thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);

    Ctx *c = _aligned_malloc(sizeof(Ctx), 64);
    memset(c, 0, sizeof *c);
    t_ctx = c;
    register_ctx(c);

    uint32_t size = s.stack_size ? (s.stack_size + 0xFFFFu) & ~0xFFFFu : 0x100000u;
    uint32_t stack = guest_reserve(size);
    if (!stack) fatal(c, "no guest address space for a thread stack");
    guest_commit(stack, size);
    c->esp.d = stack + size - 16;

    LONG n = InterlockedIncrement(&nthreads);
    if (n >= MAX_THREADS) fatal(c, "too many guest threads");
    setup_teb(c, THREAD_TEB_BASE + 0x2000u * (uint32_t)n, stack + size, stack);
    fpu_init(c);
    flags_set(c, 0x202);

    logf_("[thread] %lu started at %08X(param %08X)\n", GetCurrentThreadId(), s.start, s.param);
    PUSH32(c, s.param);
    PUSH32(c, 0xFFFFFFF8u);                 /* returning from the start routine ends the thread */
    call_indirect(c, s.start);
    logf_("[thread] %lu exited with %u\n", GetCurrentThreadId(), c->eax.d);
    return c->eax.d;
}

IMPORT(KERNEL32, CreateThread) {
    /* security, stackSize, start, param, flags, threadId* */
    Start *s = malloc(sizeof *s);
    s->start = ARG(2);
    s->param = ARG(3);
    s->stack_size = ARG(1);
    DWORD tid = 0;
    HANDLE h = CreateThread(NULL, HOST_STACK, thread_main, s,
                            (ARG(4) & CREATE_SUSPENDED) | STACK_SIZE_PARAM_IS_A_RESERVATION, &tid);
    if (!h) { free(s); g_last_error = GetLastError(); RETURN_STDCALL(6, 0); }
    if (ARG(5)) M32(ARG(5)) = tid;
    RETURN_STDCALL(6, (uint32_t)(uintptr_t)h);
}
