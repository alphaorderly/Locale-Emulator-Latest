#pragma once
#include <windows.h>

// POD-only C ABI: safe for the core's early loader initialization path.
typedef struct LE_REGION_ERROR {
    DWORD code;
    WCHAR message[256];
} LE_REGION_ERROR;

#ifdef __cplusplus
extern "C" {
#endif
// user32 must already be loaded and initialized. This function never loads it.
BOOL __stdcall LeRegionInstall(HMODULE user32, LE_REGION_ERROR* error);
// Explicit uninstall is restricted to a process with all other threads quiesced.
BOOL __stdcall LeRegionUninstall(LE_REGION_ERROR* error);
#ifdef LE_REGION_TESTING
DWORD __stdcall LeRegionTestPatchCaller(void* caller);
BOOL __stdcall LeRegionTestMatchesText(const void* text, BOOL wide);
void __stdcall LeRegionTestFailure(DWORD stage);
#endif
#ifdef __cplusplus
}
#endif
