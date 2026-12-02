/* Virtual file system and KERNEL32 file APIs.
 *
 * Guest drives:  C:\  -> RECOMP_C_ROOT  (default game/c_drive; C:\TazWanted is the install)
 *                D:\  -> RECOMP_CD_ROOT (default game/disc_files; the CD, read-only)
 * Relative paths resolve against the guest current directory. Kernel file handles are passed
 * through (they fit in 32 bits); find and mapping handles go through small tables.
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define FIND_BASE    0x00E00000u
#define MAP_BASE     0x00E10000u
#define MAX_FIND     64
#define MAX_MAP      64
#define CD_LABEL     "TazWanted"     /* the disc's Joliet label, which Windows reports (ISO 9660: TAZWANTED) */

static char guest_cwd[MAX_PATH * 2] = "D:\\";
static HANDLE finds[MAX_FIND];
static struct { HANDLE file; uint32_t size; } maps[MAX_MAP];

static const char *drive_root(char d) {
    static char c_root[MAX_PATH], cd_root[MAX_PATH];
    if (!c_root[0]) {
        const char *e = getenv("RECOMP_C_ROOT");
        snprintf(c_root, sizeof c_root, "%s", e ? e : "game\\c_drive");
        e = getenv("RECOMP_CD_ROOT");
        snprintf(cd_root, sizeof cd_root, "%s", e ? e : "game\\disc_files");
    }
    switch (d & ~0x20) {
    case 'C': return c_root;
    case 'D': return cd_root;
    default: return NULL;
    }
}

/* Normalize a guest path to "X:\a\b" (no ., .., or duplicate separators). */
static int guest_full_path(const char *in, char *out, size_t n) {
    char tmp[MAX_PATH * 2];
    if (in[0] && in[1] == ':')
        snprintf(tmp, sizeof tmp, "%c:\\%s", in[0] & ~0x20, in + 2);
    else if (in[0] == '\\' || in[0] == '/')
        snprintf(tmp, sizeof tmp, "%c:%s", guest_cwd[0], in);
    else
        snprintf(tmp, sizeof tmp, "%s\\%s", guest_cwd, in);

    char *parts[64];
    int np = 0;
    char drive = tmp[0];
    for (char *p = tmp + 2; *p; p++)
        if (*p == '/') *p = '\\';
    char *save = NULL;
    for (char *tok = strtok_r(tmp + 2, "\\", &save); tok; tok = strtok_r(NULL, "\\", &save)) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) { if (np) np--; continue; }
        if (np < 64) parts[np++] = tok;
    }
    size_t len = (size_t)snprintf(out, n, "%c:", drive);
    for (int i = 0; i < np && len < n; i++) len += (size_t)snprintf(out + len, n - len, "\\%s", parts[i]);
    if (np == 0) snprintf(out + len, n - len, "\\");
    return 1;
}

int vfs_host_path(const char *guest, char *host, size_t n);

/* Guest path -> host path. Returns the guest drive letter, or 0 if unmapped. */
static char to_host(const char *guest, char *host, size_t n) {
    char full[MAX_PATH * 2];
    guest_full_path(guest, full, sizeof full);
    const char *root = drive_root(full[0]);
    if (!root) return 0;
    snprintf(host, n, "%s%s", root, full + 2);
    return full[0];
}

static void set_error_from_host(void) { g_last_error = GetLastError(); }

/* ------------------------------------------------------------------ files */

IMPORT(KERNEL32, CreateFileA) {
    /* name, access, share, security, disposition, flags, template */
    char host[MAX_PATH * 2];
    const char *name = gstr(ARG(0));
    char drive = to_host(name, host, sizeof host);
    uint32_t access = ARG(1), disp = ARG(4);
    if (!drive) {
        logf_("[file] open \"%s\" -> unmapped path\n", name);
        g_last_error = ERROR_PATH_NOT_FOUND;
        RETURN_STDCALL(7, 0xFFFFFFFFu);
    }
    if (drive == 'D' && (access & (GENERIC_WRITE | GENERIC_ALL) || disp == CREATE_ALWAYS || disp == CREATE_NEW)) {
        logf_("[file] open \"%s\" for writing on the CD -> denied\n", name);
        g_last_error = ERROR_ACCESS_DENIED;
        RETURN_STDCALL(7, 0xFFFFFFFFu);
    }
    HANDLE h = CreateFileA(host, access, ARG(2), NULL, disp, ARG(5), NULL);
    set_error_from_host();
    logf_("[file] open \"%s\" -> %s%s\n", name, host, h == INVALID_HANDLE_VALUE ? " (failed)" : "");
    RETURN_STDCALL(7, h == INVALID_HANDLE_VALUE ? 0xFFFFFFFFu : (uint32_t)(uintptr_t)h);
}

#define HOST(h) ((HANDLE)(uintptr_t)(h))

IMPORT(KERNEL32, ReadFile) {
    DWORD got = 0;
    BOOL ok = ReadFile(HOST(ARG(0)), RAM + ARG(1), ARG(2), &got, NULL);
    set_error_from_host();
    if (ARG(3)) M32(ARG(3)) = got;
    RETURN_STDCALL(5, ok);
}

IMPORT(KERNEL32, WriteFile) {
    DWORD put = 0;
    BOOL ok = WriteFile(HOST(ARG(0)), RAM + ARG(1), ARG(2), &put, NULL);
    set_error_from_host();
    if (ARG(3)) M32(ARG(3)) = put;
    RETURN_STDCALL(5, ok);
}

IMPORT(KERNEL32, SetFilePointer) {
    LONG high = ARG(2) ? (LONG)M32(ARG(2)) : 0;
    DWORD r = SetFilePointer(HOST(ARG(0)), (LONG)ARG(1), ARG(2) ? &high : NULL, ARG(3));
    set_error_from_host();
    if (ARG(2)) M32(ARG(2)) = (uint32_t)high;
    RETURN_STDCALL(4, r);
}

IMPORT(KERNEL32, GetFileSize) {
    DWORD high = 0;
    DWORD r = GetFileSize(HOST(ARG(0)), &high);
    set_error_from_host();
    if (ARG(1)) M32(ARG(1)) = high;
    RETURN_STDCALL(2, r);
}

IMPORT(KERNEL32, GetFileInformationByHandle) {
    BOOL ok = GetFileInformationByHandle(HOST(ARG(0)), (BY_HANDLE_FILE_INFORMATION *)(RAM + ARG(1)));
    set_error_from_host();
    RETURN_STDCALL(2, ok);
}

IMPORT(KERNEL32, FlushFileBuffers) { RETURN_STDCALL(1, FlushFileBuffers(HOST(ARG(0)))); }
IMPORT(KERNEL32, SetEndOfFile)     { RETURN_STDCALL(1, SetEndOfFile(HOST(ARG(0)))); }

IMPORT(KERNEL32, CloseHandle) {
    uint32_t h = ARG(0);
    if (h - MAP_BASE < MAX_MAP) { maps[h - MAP_BASE].file = NULL; RETURN_STDCALL(1, 1); }
    if (h < 0x100 || h >= 0x00A00000u) RETURN_STDCALL(1, 1);   /* fake std/heap/registry handles */
    RETURN_STDCALL(1, CloseHandle(HOST(h)));
}

IMPORT(KERNEL32, DeleteFileA) {
    char host[MAX_PATH * 2];
    char drive = to_host(gstr(ARG(0)), host, sizeof host);
    logf_("[file] delete \"%s\"\n", gstr(ARG(0)));
    if (drive != 'C') { g_last_error = ERROR_ACCESS_DENIED; RETURN_STDCALL(1, 0); }
    BOOL ok = DeleteFileA(host);
    set_error_from_host();
    RETURN_STDCALL(1, ok);
}

/* ---------------------------------------------------------------- directories */

IMPORT(KERNEL32, SetCurrentDirectoryA) {
    char full[MAX_PATH * 2], host[MAX_PATH * 2];
    guest_full_path(gstr(ARG(0)), full, sizeof full);
    DWORD attr = to_host(full, host, sizeof host) ? GetFileAttributesA(host) : INVALID_FILE_ATTRIBUTES;
    logf_("[file] chdir \"%s\" -> %s\n", gstr(ARG(0)), attr != INVALID_FILE_ATTRIBUTES ? host : "missing");
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        g_last_error = ERROR_PATH_NOT_FOUND;
        RETURN_STDCALL(1, 0);
    }
    snprintf(guest_cwd, sizeof guest_cwd, "%s", full);
    RETURN_STDCALL(1, 1);
}

IMPORT(KERNEL32, FindFirstFileA) {
    char host[MAX_PATH * 2];
    if (!to_host(gstr(ARG(0)), host, sizeof host)) { g_last_error = ERROR_PATH_NOT_FOUND; RETURN_STDCALL(2, 0xFFFFFFFFu); }
    HANDLE h = FindFirstFileA(host, (WIN32_FIND_DATAA *)(RAM + ARG(1)));
    set_error_from_host();
    logf_("[file] find \"%s\" -> %s\n", gstr(ARG(0)), h == INVALID_HANDLE_VALUE ? "none" : gstr(ARG(1) + 44));
    if (h == INVALID_HANDLE_VALUE) RETURN_STDCALL(2, 0xFFFFFFFFu);
    for (uint32_t i = 0; i < MAX_FIND; i++)
        if (!finds[i]) { finds[i] = h; RETURN_STDCALL(2, FIND_BASE + i); }
    FindClose(h);
    RETURN_STDCALL(2, 0xFFFFFFFFu);
}

IMPORT(KERNEL32, FindNextFileA) {
    uint32_t i = ARG(0) - FIND_BASE;
    if (i >= MAX_FIND || !finds[i]) RETURN_STDCALL(2, 0);
    BOOL ok = FindNextFileA(finds[i], (WIN32_FIND_DATAA *)(RAM + ARG(1)));
    set_error_from_host();
    RETURN_STDCALL(2, ok);
}

IMPORT(KERNEL32, FindClose) {
    uint32_t i = ARG(0) - FIND_BASE;
    if (i < MAX_FIND && finds[i]) { FindClose(finds[i]); finds[i] = NULL; }
    RETURN_STDCALL(1, 1);
}

/* ------------------------------------------------------------------- drives */

IMPORT(KERNEL32, GetLogicalDriveStringsA) {
    static const char drives[] = "C:\\\0D:\\\0";      /* + implicit final NUL */
    uint32_t n = ARG(0), buf = ARG(1);
    if (n < sizeof drives) RETURN_STDCALL(2, sizeof drives);
    memcpy(RAM + buf, drives, sizeof drives);
    RETURN_STDCALL(2, sizeof drives - 1);
}

IMPORT(KERNEL32, GetDriveTypeA) {
    char d = ARG(0) ? (gstr(ARG(0))[0] & ~0x20) : (guest_cwd[0] & ~0x20);
    RETURN_STDCALL(1, d == 'C' ? DRIVE_FIXED : d == 'D' ? DRIVE_CDROM : DRIVE_NO_ROOT_DIR);
}

IMPORT(KERNEL32, GetVolumeInformationA) {
    /* root, label, labelSize, serial*, maxComponent*, flags*, fsName, fsNameSize */
    char d = ARG(0) ? (gstr(ARG(0))[0] & ~0x20) : (guest_cwd[0] & ~0x20);
    if (d != 'C' && d != 'D') { g_last_error = ERROR_PATH_NOT_FOUND; RETURN_STDCALL(8, 0); }
    const char *label = d == 'D' ? CD_LABEL : "SYSTEM", *fs = d == 'D' ? "CDFS" : "NTFS";
    if (ARG(1) && ARG(2)) snprintf(gstr(ARG(1)), ARG(2), "%s", label);
    if (ARG(3)) M32(ARG(3)) = d == 'D' ? 0x2002A7E1u : 0x1C0FFEE5u;
    if (ARG(4)) M32(ARG(4)) = 255;
    if (ARG(5)) M32(ARG(5)) = d == 'D' ? 0x00080000u /* FILE_READ_ONLY_VOLUME */ : 0x0000000Fu;
    if (ARG(6) && ARG(7)) snprintf(gstr(ARG(6)), ARG(7), "%s", fs);
    RETURN_STDCALL(8, 1);
}

IMPORT(KERNEL32, GetDiskFreeSpaceExA) {
    uint64_t free_bytes = 10ull << 30, total = 100ull << 30;
    if (ARG(1)) M64(ARG(1)) = free_bytes;
    if (ARG(2)) M64(ARG(2)) = total;
    if (ARG(3)) M64(ARG(3)) = free_bytes;
    RETURN_STDCALL(4, 1);
}

/* ------------------------------------------------- file mapping (read-only) */

IMPORT(KERNEL32, CreateFileMappingA) {
    /* file, security, protect, sizeHigh, sizeLow, name */
    for (uint32_t i = 0; i < MAX_MAP; i++)
        if (!maps[i].file) {
            maps[i].file = HOST(ARG(0));
            maps[i].size = ARG(4) ? ARG(4) : GetFileSize(HOST(ARG(0)), NULL);
            RETURN_STDCALL(6, MAP_BASE + i);
        }
    RETURN_STDCALL(6, 0);
}

IMPORT(KERNEL32, MapViewOfFile) {
    /* mapping, access, offHigh, offLow, bytes */
    uint32_t i = ARG(0) - MAP_BASE;
    if (i >= MAX_MAP || !maps[i].file) RETURN_STDCALL(5, 0);
    uint32_t off = ARG(3), n = ARG(4) ? ARG(4) : maps[i].size - off;
    uint32_t a = guest_alloc(n);
    LARGE_INTEGER pos = {.QuadPart = off};
    DWORD got = 0;
    SetFilePointerEx(maps[i].file, pos, NULL, FILE_BEGIN);
    ReadFile(maps[i].file, RAM + a, n, &got, NULL);
    RETURN_STDCALL(5, a);
}

IMPORT(KERNEL32, UnmapViewOfFile) { guest_free(ARG(0)); RETURN_STDCALL(1, 1); }

int vfs_host_path(const char *guest, char *host, size_t n) { return to_host(guest, host, n) != 0; }
