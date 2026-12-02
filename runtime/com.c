#include <stdlib.h>

#include "com.h"

#define MAX_TYPES 64
#define MAGIC     0x574D4F43u   /* "COMW" */

static struct { const char *name; GUID iid; uint32_t vtable; } types[MAX_TYPES];
static int ntypes;

/* Fixed storage: com_obj() reads wrappers without the lock from any thread (game and Bink audio
 * threads call methods while the main thread creates objects), so the table must never move.
 * (A growable, realloc'd table caused intermittent garbage host pointers during level loads.) */
#define MAX_OBJS 32768          /* half the hash buckets */
static ComObj objs[MAX_OBJS];
static uint32_t nobjs, free_head = 0xFFFFFFFFu;
static uint32_t *buckets;       /* open addressing: host pointer -> obj index + 1 */
static uint32_t nbuckets = 1u << 16;
static SRWLOCK lock = SRWLOCK_INIT;

int com_register_type(const char *name, const GUID *iid, int nmethods, const GuestFn *methods) {
    if (ntypes == MAX_TYPES) fatal(t_ctx, "too many COM types");
    uint32_t vt = guest_alloc(4u * (uint32_t)nmethods);
    for (int i = 0; i < nmethods; i++) M32(vt + 4u * i) = native_register(methods[i]);
    types[ntypes].name = name;
    types[ntypes].iid = *iid;
    types[ntypes].vtable = vt;
    return ntypes++;
}

const char *com_type_name(int type) { return type >= 0 && type < ntypes ? types[type].name : "?"; }

int com_type_for_iid(const GUID *iid) {
    for (int i = 0; i < ntypes; i++)
        if (IsEqualGUID(&types[i].iid, iid)) return i;
    return -1;
}

static uint32_t hash(void *p) {
    uint64_t v = (uint64_t)(uintptr_t)p;
    v ^= v >> 33; v *= 0xff51afd7ed558ccdull; v ^= v >> 33;
    return (uint32_t)v & (nbuckets - 1);
}

/* index of the wrapper for host pointer p, or -1 (lock held) */
static int64_t find(void *p, uint32_t *slot) {
    if (!buckets) buckets = calloc(nbuckets, sizeof *buckets);
    uint32_t h = hash(p);
    for (;;) {
        uint32_t v = buckets[h];
        if (!v) { if (slot) *slot = h; return -1; }
        if (v != 0xFFFFFFFFu && objs[v - 1].host == p) { if (slot) *slot = h; return v - 1; }
        h = (h + 1) & (nbuckets - 1);
    }
}

uint32_t com_wrap(void *host, int type) {
    if (!host) return 0;
    AcquireSRWLockExclusive(&lock);
    uint32_t slot;
    int64_t i = find(host, &slot);
    if (i >= 0 && types[objs[i].type].vtable == types[type].vtable) {
        uint32_t g = objs[i].guest;
        ReleaseSRWLockExclusive(&lock);
        return g;
    }
    /* A wrapper of another type at this address is stale: COM reference counts are per object,
     * so when one interface's Release frees it (e.g. a DirectSound buffer), the wrappers of its
     * other interfaces (its IDirectSoundNotify) stay behind with a dangling host pointer, and the
     * allocator later hands that address to a new interface. Map the address to a new wrapper;
     * the old one keeps its own index, so its guest object is still valid if anything uses it. */
    if (i >= 0)
        logf_("[com] %p: stale %s wrapper replaced by %s\n", host, types[objs[i].type].name, types[type].name);
    uint32_t idx;
    if (free_head != 0xFFFFFFFFu) {
        idx = free_head;
        free_head = (uint32_t)(uintptr_t)objs[idx].state;
    } else {
        if (nobjs == MAX_OBJS) fatal(t_ctx, "COM wrapper table full");
        idx = nobjs++;
    }
    uint32_t g = guest_alloc(16);
    M32(g) = types[type].vtable;
    M32(g + 4) = MAGIC;
    M32(g + 8) = idx;
    M32(g + 12) = 0;
    objs[idx] = (ComObj){host, type, g, NULL, NULL, NULL};
    buckets[slot] = idx + 1;
    ReleaseSRWLockExclusive(&lock);
    return g;
}

ComObj *com_obj(Ctx *c, uint32_t guest) {
    if (!guest || M32(guest + 4) != MAGIC || M32(guest + 8) >= nobjs)
        fatal(c, "guest passed %08X where a COM object was expected", guest);
    return &objs[M32(guest + 8)];
}

void *com_host(Ctx *c, uint32_t guest) { return guest ? com_obj(c, guest)->host : NULL; }

ComObj *com_find_host(void *host) {
    AcquireSRWLockExclusive(&lock);
    int64_t i = host ? find(host, NULL) : -1;
    ReleaseSRWLockExclusive(&lock);
    return i >= 0 ? &objs[i] : NULL;
}

static void forget(uint32_t guest) {
    AcquireSRWLockExclusive(&lock);
    uint32_t idx = M32(guest + 8), slot;
    if (find(objs[idx].host, &slot) == (int64_t)idx) buckets[slot] = 0xFFFFFFFFu;   /* tombstone */
    if (objs[idx].state) (objs[idx].state_free ? objs[idx].state_free : free)(objs[idx].state);
    if (objs[idx].alt) objs[idx].alt->lpVtbl->Release(objs[idx].alt);
    objs[idx] = (ComObj){NULL, -1, 0, (void *)(uintptr_t)free_head, NULL, NULL};
    free_head = idx;
    M32(guest + 4) = 0;
    ReleaseSRWLockExclusive(&lock);
    guest_free(guest);
}

/* --------------------------------------------------------------- IUnknown */

void com_QueryInterface(Ctx *c) {
    ComObj *o = com_obj(c, ARG(0));
    const GUID *iid = (const GUID *)(RAM + ARG(1));
    IUnknown *self = o->host;
    if (IsEqualGUID(iid, &IID_IUnknown)) {
        self->lpVtbl->AddRef(self);
        M32(ARG(2)) = ARG(0);
        RETURN_STDCALL(3, S_OK);
    }
    void *out = NULL;
    HRESULT r = self->lpVtbl->QueryInterface(self, iid, &out);
    int type = com_type_for_iid(iid);
    if (SUCCEEDED(r) && type < 0) {
        logf_("[com] QueryInterface on %s for an unknown interface: refused\n", com_type_name(o->type));
        ((IUnknown *)out)->lpVtbl->Release(out);
        out = NULL;
        r = E_NOINTERFACE;
    }
    M32(ARG(2)) = SUCCEEDED(r) ? com_wrap(out, type) : 0;
    RETURN_STDCALL(3, (uint32_t)r);
}

void com_AddRef(Ctx *c) {
    IUnknown *self = com_obj(c, ARG(0))->host;
    RETURN_STDCALL(1, self->lpVtbl->AddRef(self));
}

void com_Release(Ctx *c) {
    uint32_t g = ARG(0);
    IUnknown *self = com_obj(c, g)->host;
    ULONG n = self->lpVtbl->Release(self);
    if (n == 0) forget(g);
    RETURN_STDCALL(1, n);
}
