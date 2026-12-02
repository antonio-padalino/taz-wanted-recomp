/* ADVAPI32: an in-memory virtual registry. The host registry is never touched.
 * Keys are full paths ("HKLM\Software\..."), compared case-insensitively. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define MAX_KEYS    256
#define MAX_VALUES  512
#define MAX_HANDLES 128
#define HANDLE_BASE 0x00C00000u

typedef struct { char path[260]; } Key;
typedef struct { int key; char name[128]; uint32_t type; uint32_t size; uint8_t data[1024]; } Value;

static Key keys[MAX_KEYS];
static int nkeys;
static Value values[MAX_VALUES];
static int nvalues;
static int handles[MAX_HANDLES];     /* handle index -> key index + 1 */

static int find_key(const char *path) {
    for (int i = 0; i < nkeys; i++)
        if (!_stricmp(keys[i].path, path)) return i;
    return -1;
}

static int add_key(const char *path) {
    int k = find_key(path);
    if (k >= 0) return k;
    if (nkeys == MAX_KEYS) return -1;
    snprintf(keys[nkeys].path, sizeof keys[nkeys].path, "%s", path);
    /* create parents so that opening an ancestor succeeds */
    char parent[260];
    snprintf(parent, sizeof parent, "%s", path);
    char *slash = strrchr(parent, '\\');
    int idx = nkeys++;
    if (slash) { *slash = 0; add_key(parent); }
    return idx;
}

static Value *find_value(int key, const char *name) {
    for (int i = 0; i < nvalues; i++)
        if (values[i].key == key && !_stricmp(values[i].name, name)) return &values[i];
    return NULL;
}

static void set_value(int key, const char *name, uint32_t type, const void *data, uint32_t size) {
    Value *v = find_value(key, name);
    if (!v) {
        if (nvalues == MAX_VALUES) return;
        v = &values[nvalues++];
        v->key = key;
        snprintf(v->name, sizeof v->name, "%s", name);
    }
    if (size > sizeof v->data) size = sizeof v->data;
    v->type = type;
    v->size = size;
    memcpy(v->data, data, size);
}

static void set_string(const char *path, const char *name, const char *s) {
    set_value(add_key(path), name, REG_SZ, s, (uint32_t)strlen(s) + 1);
}

/* registry contents a normal installation would have created */
static void seed(void) {
    static int done;
    if (done) return;
    done = 1;
    set_string("HKLM\\Software\\Infogrames\\TazWanted\\Release", "Location", "C:\\TazWanted");
}

static const char *root_name(uint32_t hkey) {
    switch (hkey) {
    case 0x80000000u: return "HKCR";
    case 0x80000001u: return "HKCU";
    case 0x80000002u: return "HKLM";
    case 0x80000003u: return "HKU";
    default: return NULL;
    }
}

/* full path of hkey\sub, or NULL for an invalid handle */
static int key_path(uint32_t hkey, uint32_t sub, char *out, size_t n) {
    const char *base;
    if ((base = root_name(hkey)) == NULL) {
        uint32_t h = hkey - HANDLE_BASE;
        if (h >= MAX_HANDLES || !handles[h]) return 0;
        base = keys[handles[h] - 1].path;
    }
    if (sub && *gstr(sub)) snprintf(out, n, "%s\\%s", base, gstr(sub));
    else snprintf(out, n, "%s", base);
    size_t len = strlen(out);
    while (len && out[len - 1] == '\\') out[--len] = 0;
    return 1;
}

static uint32_t open_handle(int key) {
    for (uint32_t h = 1; h < MAX_HANDLES; h++)
        if (!handles[h]) { handles[h] = key + 1; return HANDLE_BASE + h; }
    fatal(t_ctx, "out of registry handles");
}

static int key_of(uint32_t hkey) {
    char path[260];
    if (!key_path(hkey, 0, path, sizeof path)) return -1;
    return find_key(path);
}

static uint32_t do_open(uint32_t hkey, uint32_t sub, uint32_t phk, int create) {
    seed();
    char path[260];
    if (!key_path(hkey, sub, path, sizeof path)) return ERROR_INVALID_HANDLE;
    int k = create ? add_key(path) : find_key(path);
    logf_("[registry] %s %s -> %s\n", create ? "create" : "open", path, k >= 0 ? "ok" : "not found");
    if (k < 0) return ERROR_FILE_NOT_FOUND;
    M32(phk) = open_handle(k);
    return ERROR_SUCCESS;
}

IMPORT(ADVAPI32, RegOpenKeyExA) { RETURN_STDCALL(5, do_open(ARG(0), ARG(1), ARG(4), 0)); }
IMPORT(ADVAPI32, RegOpenKeyA)   { RETURN_STDCALL(3, do_open(ARG(0), ARG(1), ARG(2), 0)); }

IMPORT(ADVAPI32, RegCreateKeyExA) {
    /* hkey, subkey, reserved, class, options, sam, security, phkResult, disposition */
    char path[260];
    int existed = key_path(ARG(0), ARG(1), path, sizeof path) && find_key(path) >= 0;
    uint32_t r = do_open(ARG(0), ARG(1), ARG(7), 1);
    if (r == ERROR_SUCCESS && ARG(8))
        M32(ARG(8)) = existed ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
    RETURN_STDCALL(9, r);
}

IMPORT(ADVAPI32, RegCloseKey) {
    uint32_t h = ARG(0) - HANDLE_BASE;
    if (h < MAX_HANDLES) handles[h] = 0;
    RETURN_STDCALL(1, ERROR_SUCCESS);
}

IMPORT(ADVAPI32, RegQueryValueExA) {
    /* hkey, name, reserved, lpType, lpData, lpcbData */
    int k = key_of(ARG(0));
    const char *name = ARG(1) ? gstr(ARG(1)) : "";
    Value *v = k >= 0 ? find_value(k, name) : NULL;
    logf_("[registry] query %s\\%s -> %s\n", k >= 0 ? keys[k].path : "?", name, v ? "found" : "not found");
    if (!v) RETURN_STDCALL(6, ERROR_FILE_NOT_FOUND);
    if (ARG(3)) M32(ARG(3)) = v->type;
    uint32_t r = ERROR_SUCCESS;
    if (ARG(5)) {
        uint32_t cap = M32(ARG(5));
        if (ARG(4)) {
            if (cap < v->size) r = ERROR_MORE_DATA;
            else memcpy(RAM + ARG(4), v->data, v->size);
        }
        M32(ARG(5)) = v->size;
    }
    RETURN_STDCALL(6, r);
}

IMPORT(ADVAPI32, RegSetValueExA) {
    /* hkey, name, reserved, type, data, size */
    int k = key_of(ARG(0));
    if (k < 0) RETURN_STDCALL(6, ERROR_INVALID_HANDLE);
    const char *name = ARG(1) ? gstr(ARG(1)) : "";
    logf_("[registry] set %s\\%s (type %u, %u bytes)\n", keys[k].path, name, ARG(3), ARG(5));
    set_value(k, name, ARG(3), RAM + ARG(4), ARG(5));
    RETURN_STDCALL(6, ERROR_SUCCESS);
}

IMPORT(ADVAPI32, GetUserNameA) {
    const char *name = "Player";
    uint32_t cap = M32(ARG(1)), n = (uint32_t)strlen(name) + 1;
    M32(ARG(1)) = n;
    if (cap < n) RETURN_STDCALL(2, 0);
    memcpy(RAM + ARG(0), name, n);
    RETURN_STDCALL(2, 1);
}
