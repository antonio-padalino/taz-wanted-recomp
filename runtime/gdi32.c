/* GDI32: handle-based calls pass through (GDI handles are 32-bit safe). */
#include <windows.h>

#include "runtime.h"

#define HG(i) ((HGDIOBJ)(uintptr_t)ARG(i))
#define HDCA(i) ((HDC)(uintptr_t)ARG(i))
#define U(x) ((uint32_t)(uintptr_t)(x))

IMPORT(GDI32, GetStockObject)     { RETURN_STDCALL(1, U(GetStockObject((int)ARG(0)))); }
IMPORT(GDI32, DeleteObject)       { RETURN_STDCALL(1, DeleteObject(HG(0))); }
IMPORT(GDI32, SelectObject)       { RETURN_STDCALL(2, U(SelectObject(HDCA(0), HG(1)))); }
IMPORT(GDI32, SetBkColor)         { RETURN_STDCALL(2, SetBkColor(HDCA(0), ARG(1))); }
IMPORT(GDI32, SetBkMode)          { RETURN_STDCALL(2, (uint32_t)SetBkMode(HDCA(0), (int)ARG(1))); }
IMPORT(GDI32, SetTextColor)       { RETURN_STDCALL(2, SetTextColor(HDCA(0), ARG(1))); }
IMPORT(GDI32, CreateCompatibleDC) { RETURN_STDCALL(1, U(CreateCompatibleDC(HDCA(0)))); }
IMPORT(GDI32, DeleteDC)           { RETURN_STDCALL(1, DeleteDC(HDCA(0))); }

IMPORT(GDI32, CreateFontIndirectA) {
    /* LOGFONTA has no pointers: identical layout on 32 and 64 bit */
    RETURN_STDCALL(1, U(CreateFontIndirectA((const LOGFONTA *)(RAM + ARG(0)))));
}
