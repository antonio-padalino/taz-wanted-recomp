/* Services called by generated code: dispatch, error reporting, CPU identification. */
#include <intrin.h>

#include "runtime.h"

static GuestFn find_function(uint32_t addr) {
    uint32_t lo = 0, hi = NUM_FUNCS;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (FUNCS[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    return lo < NUM_FUNCS && FUNCS[lo].addr == addr ? FUNCS[lo].fn : NULL;
}

void call_import(Ctx *c, uint32_t index) {
    const ImportEntry *imp = &IMPORTS[index];
    if (g_trace_imports)
        logf_("[import] %s!%s  (from fn %08X, ret %08X)\n", imp->dll, imp->name, c->cur_fn, M32(c->esp.d));
    if (!imp->fn) fatal(c, "import not implemented: %s!%s", imp->dll, imp->name);
    uint32_t fn = c->cur_fn, blk = c->cur_block;
    imp->fn(c);
    c->cur_fn = fn;
    c->cur_block = blk;
}

/* Native methods (COM shims): fake guest code addresses NATIVE_BASE + 4 * n */
#define MAX_NATIVE 4096
static GuestFn natives[MAX_NATIVE];
static uint32_t nnatives;

uint32_t native_register(GuestFn fn) {
    if (nnatives == MAX_NATIVE) fatal(t_ctx, "too many native methods");
    natives[nnatives] = fn;
    return NATIVE_BASE + 4 * nnatives++;
}

void call_indirect(Ctx *c, uint32_t target) {
    if (target >= NATIVE_BASE && target < NATIVE_BASE + 4 * nnatives && !(target & 3)) {
        natives[(target - NATIVE_BASE) / 4](c);
        return;
    }
    if (target >= IMPORT_BASE && target < IMPORT_BASE + 4 * NUM_IMPORTS && !(target & 3)) {
        call_import(c, (target - IMPORT_BASE) / 4);
        return;
    }
    GuestFn fn = find_function(target);
    if (!fn) fatal(c, "indirect call to unknown code address %08X (add it as an analysis seed)", target);
    uint32_t cur = c->cur_fn;
    fn(c);
    c->cur_fn = cur;
}

void bad_switch(Ctx *c, uint32_t site, uint32_t target) {
    fatal(c, "switch at %08X jumped to unexpected target %08X", site, target);
}

void unresolved_jump(Ctx *c, uint32_t site, uint32_t target) {
    /* An indirect jump to a function entry is a tail call (e.g. the CRT x87 math dispatcher
     * jumping through its handler table): the return address is already on the stack. */
    GuestFn fn = find_function(target);
    if (fn) {
        fn(c);
        return;
    }
    fatal(c, "unresolved indirect jump at %08X to %08X (not a function entry)", site, target);
}

void noreturn_returned(Ctx *c, uint32_t site) {
    fatal(c, "call at %08X to a no-return function returned", site);
}

void guest_trap(Ctx *c, uint32_t site) {
    fatal(c, "guest executed a trap instruction at %08X", site);
}

void unimplemented(Ctx *c, uint32_t site, const char *text) {
    fatal(c, "unimplemented instruction at %08X: %s", site, text);
}

void missing_function(Ctx *c, uint32_t addr) {
    fatal(c, "function %08X was not lifted in this build", addr);
}

void guest_divide_error(Ctx *c) {
    fatal(c, "guest divide error (#DE)");
}

/* A Pentium III-class CPU with FPU, TSC, CX8 and CMOV, but no MMX/SSE/3DNow!, so
 * CPU-dispatched code takes its generic x87 paths. */
void guest_cpuid(Ctx *c) {
    switch (c->eax.d) {
    case 0:
        c->eax.d = 1;
        c->ebx.d = 0x756E6547; c->edx.d = 0x49656E69; c->ecx.d = 0x6C65746E;  /* GenuineIntel */
        break;
    case 1:
        c->eax.d = 0x00000683; c->ebx.d = 0; c->ecx.d = 0;
        c->edx.d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15);
        break;
    case 0x80000000u:
        c->eax.d = 0x80000000u; c->ebx.d = c->ecx.d = c->edx.d = 0;
        break;
    default:
        c->eax.d = c->ebx.d = c->ecx.d = c->edx.d = 0;
        break;
    }
}

void guest_rdtsc(Ctx *c) {
    uint64_t t = __rdtsc();
    c->eax.d = (uint32_t)t;
    c->edx.d = (uint32_t)(t >> 32);
}

/* Call guest code from the host (window procedures, callbacks). Arguments are pushed
 * right to left; the guest register state is fully restored afterwards, so this works for
 * stdcall and cdecl callees and when nested inside an import. `extra` bytes of scratch space
 * are reserved on the guest stack first; *scratch receives their guest address. */
uint32_t guest_call_ex(Ctx *c, uint32_t fn, int nargs, const uint32_t *args, uint32_t extra, uint32_t *scratch,
                       void *data) {
    Ctx saved = *c;
    c->esp.d -= (extra + 15) & ~15u;
    uint32_t area = c->esp.d;
    if (scratch) *scratch = area;
    if (data) memcpy(RAM + area, data, extra);
    for (int i = nargs - 1; i >= 0; i--) PUSH32(c, args[i]);
    PUSH32(c, 0xFFFFFFF4u);                 /* fake return address */
    call_indirect(c, fn);
    uint32_t r = c->eax.d;
    if (data) memcpy(data, RAM + area, extra);      /* the callee may have modified it */
    *c = saved;
    return r;
}

uint32_t guest_call(Ctx *c, uint32_t fn, int nargs, const uint32_t *args) {
    return guest_call_ex(c, fn, nargs, args, 0, NULL, NULL);
}
