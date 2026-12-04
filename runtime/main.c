/* Process setup: guest address space, image loading, TEB/PEB, entry. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "funcs.h"
#include "runtime.h"

uint8_t *RAM;
Ctx *g_main_ctx;
_Thread_local Ctx *t_ctx;
int g_trace_imports;
_Thread_local uint32_t g_last_error;
char g_cmdline[512];

void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

static void dump_ctx(Ctx *c) {
    if (!c) return;
    logf_("  guest fn %08X block %08X\n", c->cur_fn, c->cur_block);
    logf_("  eax %08X ecx %08X edx %08X ebx %08X\n", c->eax.d, c->ecx.d, c->edx.d, c->ebx.d);
    logf_("  esp %08X ebp %08X esi %08X edi %08X\n", c->esp.d, c->ebp.d, c->esi.d, c->edi.d);
    logf_("  stack:");
    for (int i = 0; i < 8; i++) logf_(" %08X", M32(c->esp.d + 4 * i));
    logf_("\n");
}

_Noreturn void fatal(Ctx *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FATAL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    dump_ctx(c);
    fflush(stderr);
    exit(70);
}

void guest_commit(uint32_t addr, uint32_t size) {
    if (!VirtualAlloc(RAM + addr, size, MEM_COMMIT, PAGE_READWRITE))
        fatal(NULL, "commit %08X+%X failed (%lu)", addr, size, GetLastError());
}

void guest_decommit(uint32_t addr, uint32_t size) {
    VirtualFree(RAM + addr, size, MEM_DECOMMIT);
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uint8_t *p = (uint8_t *)er->ExceptionInformation[1];
        if (p >= RAM && p < RAM + 0x100010000ull)
            fatal(t_ctx, "guest memory %s at %08llX (unmapped)",
                  er->ExceptionInformation[0] ? "write" : "read", (unsigned long long)(p - RAM));
        fatal(t_ctx, "host access violation at %p", (void *)p);
    }
    if (er->ExceptionCode == EXCEPTION_STACK_OVERFLOW)
        fatal(t_ctx, "host stack overflow (guest recursion too deep?)");
    return EXCEPTION_CONTINUE_SEARCH;
}

/* ------------------------------------------------------------------ modules */

const ModuleInfo *module_by_base(uint32_t base) {
    for (uint32_t i = 0; i < NUM_MODULES; i++)
        if (MODULES[i].base == base) return &MODULES[i];
    return NULL;
}

const ModuleInfo *module_by_name(const char *name) {
    const char *slash = strrchr(name, '\\');
    if (slash) name = slash + 1;
    for (uint32_t i = 0; i < NUM_MODULES; i++) {
        const char *f = MODULES[i].file;
        size_t n = strlen(name);
        if (!_stricmp(f, name) || (!_strnicmp(f, name, n) && f[n] == '.')) return &MODULES[i];
    }
    return NULL;
}

uint32_t module_export(const ModuleInfo *m, const char *name) {
    for (uint32_t i = 0; i < m->nexports; i++)
        if (!strcmp(m->exports[i].name, name)) return m->exports[i].addr;
    return 0;
}

static void load_module(const ModuleInfo *m, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) fatal(NULL, "cannot open %s (needed for %s)", path, m->file);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *raw = malloc(n);
    if (fread(raw, 1, n, f) != (size_t)n) fatal(NULL, "short read on %s", path);
    fclose(f);

    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)raw;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(raw + dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != m->timestamp || nt->OptionalHeader.ImageBase != m->base)
        fatal(NULL, "%s is not the %s this build was generated from", path, m->file);
    if (m->base < HEAP_END && m->base + m->size > HEAP_START)
        fatal(NULL, "%s at %08X overlaps the guest heap", m->file, m->base);

    uint32_t base = nt->OptionalHeader.ImageBase;
    guest_commit(base, nt->OptionalHeader.SizeOfImage);
    memcpy(RAM + base, raw, nt->OptionalHeader.SizeOfHeaders);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        uint32_t len = s->SizeOfRawData;
        if (s->Misc.VirtualSize && s->Misc.VirtualSize < len) len = s->Misc.VirtualSize;
        memcpy(RAM + base + s->VirtualAddress, raw + s->PointerToRawData, len);
    }
    free(raw);
    logf_("[recomp] loaded %s at %08X\n", m->file, m->base);
}

void setup_teb(Ctx *c, uint32_t teb, uint32_t stack_top, uint32_t stack_limit) {
    guest_commit(teb, 0x2000);
    memset(RAM + teb, 0, 0x2000);
    M32(teb + 0x00) = 0xFFFFFFFFu;          /* SEH chain terminator */
    M32(teb + 0x04) = stack_top;
    M32(teb + 0x08) = stack_limit;
    M32(teb + 0x18) = teb;                  /* self */
    M32(teb + 0x20) = GetCurrentProcessId();
    M32(teb + 0x24) = GetCurrentThreadId();
    M32(teb + 0x30) = PEB_ADDR;             /* TLS slots live at teb + 0xE10, as on Windows */
    c->fs_base = teb;
}

/* ---------------------------------------------------------------- watchdog
 * When no frame has been presented for 3 s (after the first one), log where every guest
 * thread is, once per second: tells a long load from a hang. */

#define MAX_CTX 64
static Ctx *all_ctx[MAX_CTX];
static DWORD all_tid[MAX_CTX];
static volatile LONG nctx;

void register_ctx(Ctx *c) {
    LONG i = InterlockedIncrement(&nctx) - 1;
    if (i < MAX_CTX) { all_ctx[i] = c; all_tid[i] = GetCurrentThreadId(); }
}

static DWORD WINAPI watchdog(void *unused) {
    uint32_t last = 0, stalled = 0;
    for (;;) {
        Sleep(1000);
        uint32_t f = g_frame;
        if (f != last || f == 0) { last = f; stalled = 0; continue; }
        if (++stalled < 3) continue;
        logf_("[watchdog] no frame for %u s (frame %u):\n", stalled, f);
        for (LONG i = 0; i < nctx && i < MAX_CTX; i++)
            logf_("    thread %lu: fn %08X block %08X esp %08X\n", all_tid[i], all_ctx[i]->cur_fn,
                  all_ctx[i]->cur_block, all_ctx[i]->esp.d);
    }
    return 0;
}

#ifndef _WIN32
#include <sys/resource.h>
#include <unistd.h>
/* Guest call depth maps onto the host C stack (64 MB on Windows via the linker): raise the
 * main thread's limit and restart, since it only applies to a new process image. */
static void ensure_big_stack(char **argv) {
    const rlim_t want = 64u << 20;
    struct rlimit rl;
    if (getrlimit(RLIMIT_STACK, &rl) || rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur >= want) return;
    if (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < want) return;
    rl.rlim_cur = want;
    if (setrlimit(RLIMIT_STACK, &rl) == 0) execv("/proc/self/exe", argv);
}
#endif

int main(int argc, char **argv) {
#ifndef _WIN32
    ensure_big_stack(argv);
#endif
    const char *exe = argc > 1 ? argv[1] : "game/disc_files/TAZ.EXE";
    /* TazLauncher.exe starts the game with "Launched"; extra host arguments are appended */
    snprintf(g_cmdline, sizeof g_cmdline, "C:\\TazWanted\\TAZ.EXE Launched");
    for (int i = 2; i < argc; i++) {
        strncat(g_cmdline, " ", sizeof g_cmdline - strlen(g_cmdline) - 1);
        strncat(g_cmdline, argv[i], sizeof g_cmdline - strlen(g_cmdline) - 1);
    }
    g_trace_imports = getenv("RECOMP_TRACE_IMPORTS") != NULL;

    RAM = VirtualAlloc(NULL, 0x100010000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!RAM) fatal(NULL, "cannot reserve the 4 GB guest address space");
    AddVectoredExceptionHandler(1, on_exception);

    load_module(&MODULES[0], exe);
    for (uint32_t i = 1; i < NUM_MODULES; i++) {         /* DLLs live next to the exe */
        char guest[MAX_PATH], host[MAX_PATH * 2];
        snprintf(guest, sizeof guest, "C:\\TazWanted\\%s", MODULES[i].file);
        if (!vfs_host_path(guest, host, sizeof host)) fatal(NULL, "cannot map %s", guest);
        load_module(&MODULES[i], host);
    }
    for (uint32_t i = 0; i < NUM_IMPORTS; i++)
        M32(IMPORTS[i].iat) = IMPORTS[i].target ? IMPORTS[i].target : IMPORT_BASE + 4 * i;

    static Ctx ctx;
    Ctx *c = &ctx;
    g_main_ctx = t_ctx = c;
    register_ctx(c);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    heap_init();
    guest_commit(STACK_LIMIT, STACK_TOP - STACK_LIMIT);
    c->esp.d = STACK_TOP - 16;
    guest_commit(PEB_ADDR, 0x1000);
    M32(PEB_ADDR + 0x08) = MODULES[0].base;
    setup_teb(c, TEB_ADDR, STACK_TOP, STACK_LIMIT);
    fpu_init(c);
    flags_set(c, 0x202);

    for (uint32_t i = 1; i < NUM_MODULES; i++) {         /* DllMain(hinst, DLL_PROCESS_ATTACH, 0) */
        uint32_t args[3] = {MODULES[i].base, 1, 0};
        uint32_t ok = guest_call(c, MODULES[i].entry, 3, args);
        logf_("[recomp] %s DllMain -> %u\n", MODULES[i].file, ok);
        if (!ok) fatal(c, "%s failed to initialize", MODULES[i].file);
    }

    game_options_apply();                   /* [game] patches to the loaded image */
    logf_("[recomp] entering guest at %08X\n", MODULES[0].entry);
    PUSH32(c, 0xFFFFFFF0u);                 /* return address of the entry point */
    MODULES[0].entry_fn(c);
    logf_("[recomp] guest entry returned, eax=%08X\n", c->eax.d);
    return (int)c->eax.d;
}
