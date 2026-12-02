/* VERSION.dll: only used by the engine's diagnostics report to log DirectX DLL versions.
 * Report "no version information" - the report notes it and carries on. */
#include <windows.h>

#include "runtime.h"

IMPORT(VERSION, GetFileVersionInfoSizeA) {
    if (ARG(1)) M32(ARG(1)) = 0;
    g_last_error = ERROR_RESOURCE_DATA_NOT_FOUND;
    RETURN_STDCALL(2, 0);
}
IMPORT(VERSION, GetFileVersionInfoA) { g_last_error = ERROR_RESOURCE_DATA_NOT_FOUND; RETURN_STDCALL(4, 0); }
IMPORT(VERSION, VerQueryValueA)      { RETURN_STDCALL(4, 0); }
