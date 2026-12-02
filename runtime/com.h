/* Generic bridge between guest code and host COM objects (Direct3D, DirectInput, DirectSound).
 *
 * A wrapped host object appears to the guest as a 16-byte guest-memory object
 *     +0 guest vtable   +4 'COMW'   +8 wrapper index
 * whose vtable entries are native method addresses (see native_register). Wrapping the same
 * host pointer twice returns the same guest object, so COM identity is preserved.
 */
#pragma once

#include <windows.h>

#include "runtime.h"

typedef struct {
    void *host;         /* host interface pointer */
    int type;           /* com_register_type id */
    uint32_t guest;     /* guest object address */
    void *state;        /* per-object shim state (e.g. lock staging), freed with the wrapper */
    void (*state_free)(void *state);    /* optional cleanup for state (default: free()) */
    IUnknown *alt;      /* optional stand-in host object (an HD texture replacement), released with the wrapper */
} ComObj;

#define GP(i) (ARG(i) ? (void *)(RAM + ARG(i)) : NULL)    /* guest pointer argument, NULL-safe */

static inline float u2f(uint32_t v) {
    float f;
    memcpy(&f, &v, 4);
    return f;
}

int com_register_type(const char *name, const GUID *iid, int nmethods, const GuestFn *methods);
const char *com_type_name(int type);

uint32_t com_wrap(void *host, int type);          /* 0 for NULL */
ComObj *com_obj(Ctx *c, uint32_t guest);          /* fatal if not a wrapper */
void *com_host(Ctx *c, uint32_t guest);           /* NULL for guest NULL */
ComObj *com_find_host(void *host);                /* the wrapper of a host object, or NULL */
int com_type_for_iid(const GUID *iid);            /* -1 if unknown */

/* IUnknown methods shared by every wrapped interface */
void com_QueryInterface(Ctx *c);
void com_AddRef(Ctx *c);
void com_Release(Ctx *c);
