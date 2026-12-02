/* Guest memory allocation.
 *
 * guest_alloc: a size-class allocator for HeapAlloc & co. inside [HEAP_START, HEAP_END).
 * guest_reserve: 64 KB-aligned reservations for VirtualAlloc inside [VIRT_START, VIRT_END);
 * committing and decommitting pages is passed straight through to the host.
 */
#include <windows.h>

#include "runtime.h"

static CRITICAL_SECTION heap_lock;

void heap_init(void) { InitializeCriticalSection(&heap_lock); }

#define HDR 16u
#define MAGIC 0x48454150u      /* "HEAP" */
#define NUM_CLASSES 17          /* 32 B .. 2 MB, power of two */
#define COMMIT_CHUNK 0x100000u

typedef struct {
    uint32_t magic;
    uint32_t cls;               /* size class, or 0xFF for large blocks */
    uint32_t size;              /* requested size */
    uint32_t cap;               /* usable capacity */
} Hdr;

static uint32_t bump = HEAP_START, committed = HEAP_START;
static uint32_t free_lists[NUM_CLASSES];
static uint32_t large_free;     /* singly linked list of freed large blocks (next ptr in body) */

static Hdr *hdr(uint32_t a) { return (Hdr *)(RAM + a - HDR); }

static uint32_t bump_alloc(uint32_t total) {
    if (bump + total > HEAP_END || bump + total < bump) fatal(t_ctx, "guest heap exhausted");
    uint32_t a = bump;
    bump += total;
    while (committed < bump) {
        guest_commit(committed, COMMIT_CHUNK);
        committed += COMMIT_CHUNK;
    }
    return a;
}

static uint32_t guest_alloc_unlocked(uint32_t size) {
    uint32_t need = (size ? size : 1) + HDR;
    uint32_t cls = 5;
    while ((1u << cls) < need && cls < 5 + NUM_CLASSES) cls++;
    uint32_t block;
    if (cls < 5 + NUM_CLASSES) {
        uint32_t k = cls - 5;
        if (free_lists[k]) {
            block = free_lists[k];
            free_lists[k] = M32(block + HDR);
        } else {
            block = bump_alloc(1u << cls);
        }
        Hdr *h = (Hdr *)(RAM + block);
        h->cls = k;
        h->cap = (1u << cls) - HDR;
    } else {
        uint32_t total = (need + 0xFFFu) & ~0xFFFu;
        uint32_t *link = &large_free;
        block = 0;
        while (*link) {
            if (((Hdr *)(RAM + *link - HDR))->cap + HDR >= total) {
                block = *link - HDR;
                *link = M32(*link);
                break;
            }
            link = (uint32_t *)(RAM + *link);
        }
        if (!block) {
            block = bump_alloc(total);
            ((Hdr *)(RAM + block))->cap = total - HDR;
        }
        ((Hdr *)(RAM + block))->cls = 0xFF;
    }
    Hdr *h = (Hdr *)(RAM + block);
    h->magic = MAGIC;
    h->size = size;
    return block + HDR;
}

static void guest_free_unlocked(uint32_t a) {
    if (!a) return;
    Hdr *h = hdr(a);
    if (h->magic != MAGIC) fatal(t_ctx, "guest_free of invalid pointer %08X", a);
    h->magic = 0;
    if (h->cls == 0xFF) {
        M32(a) = large_free;
        large_free = a;
    } else {
        M32(a) = free_lists[h->cls];
        free_lists[h->cls] = a - HDR;
    }
}

static uint32_t guest_size_unlocked(uint32_t a) {
    Hdr *h = hdr(a);
    if (h->magic != MAGIC) fatal(t_ctx, "guest_size of invalid pointer %08X", a);
    return h->size;
}

static uint32_t guest_realloc_unlocked(uint32_t a, uint32_t size) {
    if (!a) return guest_alloc_unlocked(size);
    Hdr *h = hdr(a);
    if (h->magic != MAGIC) fatal(t_ctx, "guest_realloc of invalid pointer %08X", a);
    if (size <= h->cap) {
        h->size = size;
        return a;
    }
    uint32_t b = guest_alloc_unlocked(size);
    memcpy(RAM + b, RAM + a, h->size);
    guest_free_unlocked(a);
    return b;
}

uint32_t guest_strdup(const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t a = guest_alloc(n);
    memcpy(RAM + a, s, n);
    return a;
}

static uint32_t virt_next = VIRT_START;

static uint32_t guest_reserve_unlocked(uint32_t size) {
    size = (size + 0xFFFFu) & ~0xFFFFu;
    if (virt_next + size > VIRT_END) return 0;
    uint32_t a = virt_next;
    virt_next += size;
    return a;
}

#define LOCKED(ret, name, params, args)                                         \
    ret name params {                                                           \
        EnterCriticalSection(&heap_lock);                                       \
        ret r = name##_unlocked args;                                           \
        LeaveCriticalSection(&heap_lock);                                       \
        return r;                                                               \
    }

LOCKED(uint32_t, guest_alloc, (uint32_t size), (size))
LOCKED(uint32_t, guest_size, (uint32_t a), (a))
LOCKED(uint32_t, guest_realloc, (uint32_t a, uint32_t size), (a, size))
LOCKED(uint32_t, guest_reserve, (uint32_t size), (size))

void guest_free(uint32_t a) {
    EnterCriticalSection(&heap_lock);
    guest_free_unlocked(a);
    LeaveCriticalSection(&heap_lock);
}
