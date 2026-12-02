/* 64-bit runner for lifted test cases: same inputs as native_runner, executed through the
 * C emitted by tools/recomp/lift.py and the helpers in runtime/recomp.h.
 * Usage: lifted_runner cases.bin lifted.bin
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "recomp.h"

#define DATA  0x20000000u
#define MEMSZ 0x200u

uint8_t *RAM;
extern const GuestFn TESTS[];
static uint32_t fault;

/* runtime services referenced by generated code */
void call_indirect(Ctx *c, uint32_t t) { fault = 1; }
void call_import(Ctx *c, uint32_t i) { fault = 1; }
void bad_switch(Ctx *c, uint32_t s, uint32_t t) { fault = 1; }
void unresolved_jump(Ctx *c, uint32_t s, uint32_t t) { fault = 1; }
void noreturn_returned(Ctx *c, uint32_t s) { fault = 1; }
void guest_trap(Ctx *c, uint32_t s) { fault = 1; }
void unimplemented(Ctx *c, uint32_t s, const char *t) { fault = 1; }
void missing_function(Ctx *c, uint32_t a) { fault = 1; }
void guest_divide_error(Ctx *c) { fault = 1; }
void guest_cpuid(Ctx *c) { fault = 1; }
void guest_rdtsc(Ctx *c) { fault = 1; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: lifted_runner cases.bin out.bin\n"); return 2; }
    RAM = VirtualAlloc(NULL, 0x100010000ull, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(RAM + DATA, 0x2000, MEM_COMMIT, PAGE_READWRITE);

    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    if (!f || !o) { fprintf(stderr, "cannot open files\n"); return 1; }
    uint32_t magic, count;
    fread(&magic, 4, 1, f);
    fread(&count, 4, 1, f);

    static uint8_t stub[4096], in[0x80];
    for (uint32_t n = 0; n < count; n++) {
        uint32_t id;
        uint16_t len, rec;
        fread(&id, 4, 1, f);
        fread(&len, 2, 1, f);
        fread(&rec, 2, 1, f);
        fread(stub, 1, len, f);
        fread(in, 1, 0x80, f);
        fread(RAM + DATA, 1, MEMSZ, f);

        Ctx ctx = {0}, *c = &ctx;
        uint32_t *r = (uint32_t *)in;
        c->eax.d = r[0]; c->ecx.d = r[1]; c->edx.d = r[2]; c->ebx.d = r[3];
        c->esp.d = r[4]; c->ebp.d = r[5]; c->esi.d = r[6]; c->edi.d = r[7];
        flags_set(c, r[8]);
        fpu_init(c);
        c->fpu_cw = *(uint16_t *)(in + 0x70);
        double *vals = (double *)(in + 0x28);
        for (int j = (int)r[9] - 1; j >= 0; j--) fpush(c, vals[j]);
        fault = 0;

        TESTS[id](c);

        uint32_t out[10] = {c->eax.d, c->ecx.d, c->edx.d, c->ebx.d, c->esp.d, c->ebp.d, c->esi.d, c->edi.d,
                            flags_get(c), fault};
        fwrite(out, 4, 10, o);
        uint16_t sw = (uint16_t)((c->fpu_sw & ~0x3800u) | ((c->top & 7u) << 11));
        fwrite(&c->fpu_cw, 2, 1, o);
        fwrite(&sw, 2, 1, o);
        fwrite(&c->top, 4, 1, o);
        double st[8];
        for (int i = 0; i < 8; i++) st[i] = ST(i);
        fwrite(st, 8, 8, o);
        fwrite(RAM + DATA, 1, MEMSZ, o);
    }
    fclose(o);
    return 0;
}
