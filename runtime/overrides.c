/* Native replacements for guest functions. tools/lift.py skips lifting any function named in
 * an OVERRIDE(address) at line start; calls and indirect dispatch reach these instead.
 * Overrides follow the guest calling convention: arguments at ARG(i), result in eax, and the
 * stack adjusted exactly as the original's `ret` would. */
#include "runtime.h"

#define OVERRIDE(addr) void f_##addr(Ctx *c)
#define RETURN_CDECL(value) do { c->eax.d = (uint32_t)(value); c->esp.d += 4; return; } while (0)

/* MSVC CRT memcpy / memmove (both copies are the same overlap-safe asm routine) */
OVERRIDE(005DD310) {
    uint32_t dst = ARG(0), src = ARG(1), n = ARG(2);
    memmove(RAM + dst, RAM + src, n);
    RETURN_CDECL(dst);
}

OVERRIDE(005E3170) {
    uint32_t dst = ARG(0), src = ARG(1), n = ARG(2);
    memmove(RAM + dst, RAM + src, n);
    RETURN_CDECL(dst);
}

/* binkw32.dll's own copies of the same CRT memcpy / memmove */
OVERRIDE(3001D400) {
    uint32_t dst = ARG(0), src = ARG(1), n = ARG(2);
    memmove(RAM + dst, RAM + src, n);
    RETURN_CDECL(dst);
}

OVERRIDE(30017AF0) {
    uint32_t dst = ARG(0), src = ARG(1), n = ARG(2);
    memmove(RAM + dst, RAM + src, n);
    RETURN_CDECL(dst);
}
