// Region-only integration derived from the user's RegionLoaderSingle behavior.
// See docs/region-integration.md for source provenance and deliberate changes.
#include "RegionPatch.h"
#include <intrin.h>
#include <stdint.h>

static_assert(sizeof(void*) == 4, "The region integration supports x86 only.");
#pragma intrinsic(_ReturnAddress)

namespace {
constexpr SIZE_T ScanPositions = 128;
constexpr SIZE_T WindowBytes = ScanPositions + 16;
const BYTE SupportedEntry[5] = {0x8b, 0xff, 0x55, 0x8b, 0xec};
volatile LONG installLock = 0;
volatile LONG patchLock = 0;
BOOL installed = FALSE;
BOOL unsafeRollback = FALSE;
BYTE* ansiEntry = nullptr;
BYTE* wideEntry = nullptr;
BYTE* trampolines = nullptr;
BYTE ansiOriginal[5] = {};
BYTE wideOriginal[5] = {};
BYTE ansiJump[5] = {};
BYTE wideJump[5] = {};
#ifdef LE_REGION_TESTING
DWORD failureStage = 0;
#endif

void Copy(BYTE* destination, const BYTE* source, SIZE_T count) {
    for (SIZE_T i = 0; i < count; ++i) destination[i] = source[i];
}
BOOL Equal(const BYTE* left, const BYTE* right, SIZE_T count) {
    for (SIZE_T i = 0; i < count; ++i) if (left[i] != right[i]) return FALSE;
    return TRUE;
}
BOOL Error(LE_REGION_ERROR* error, DWORD code, const WCHAR* text) {
    if (error != nullptr) {
        error->code = code == ERROR_SUCCESS ? ERROR_GEN_FAILURE : code;
        SIZE_T i = 0;
        for (; i + 1 < ARRAYSIZE(error->message) && text[i] != 0; ++i)
            error->message[i] = text[i];
        error->message[i] = 0;
    }
    return FALSE;
}
void ClearError(LE_REGION_ERROR* error) {
    if (error != nullptr) { error->code = ERROR_SUCCESS; error->message[0] = 0; }
}
BOOL Readable(DWORD protect) {
    if ((protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return FALSE;
    switch (protect & 0xff) {
    case PAGE_READONLY: case PAGE_READWRITE: case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ: case PAGE_EXECUTE_READWRITE: case PAGE_EXECUTE_WRITECOPY:
        return TRUE;
    default: return FALSE;
    }
}
BOOL Executable(DWORD protect) {
    if ((protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return FALSE;
    const DWORD kind = protect & 0xff;
    return kind == PAGE_EXECUTE_READ || kind == PAGE_EXECUTE_READWRITE ||
        kind == PAGE_EXECUTE_WRITECOPY;
}
SIZE_T Available(const void* address, BOOL executable) {
    MEMORY_BASIC_INFORMATION information = {};
    if (address == nullptr || VirtualQuery(address, &information, sizeof(information)) != sizeof(information) ||
        information.State != MEM_COMMIT || !Readable(information.Protect) ||
        (executable && !Executable(information.Protect))) return 0;
    const uintptr_t start = reinterpret_cast<uintptr_t>(information.BaseAddress);
    const uintptr_t current = reinterpret_cast<uintptr_t>(address);
    if (current < start || current - start >= information.RegionSize) return 0;
    return information.RegionSize - (current - start);
}
int ExceptionFilter(DWORD exception) {
    return exception == EXCEPTION_ACCESS_VIOLATION || exception == EXCEPTION_IN_PAGE_ERROR ?
        EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
BOOL MatchesText(const void* text, BOOL wide) {
    // SEH also covers concurrent unmapping/protection changes after VirtualQuery.
    __try {
        const auto* bytes = static_cast<const BYTE*>(text);
        const SIZE_T needed = wide ? 8 : 4;
        if (Available(bytes, FALSE) < needed) return FALSE;
        if (wide) return bytes[0] == 'T' && bytes[1] == 0 && bytes[2] == 'h' && bytes[3] == 0 &&
            bytes[4] == 'i' && bytes[5] == 0 && bytes[6] == 's' && bytes[7] == 0;
        return bytes[0] == 'T' && bytes[1] == 'h' && bytes[2] == 'i' && bytes[3] == 's';
    } __except (ExceptionFilter(GetExceptionCode())) { return FALSE; }
}

// 0 = no supported pattern, 1 = patched, 2 = safely rejected/failed.
DWORD PatchCallerUnlocked(BYTE* caller) {
    BYTE original[WindowBytes] = {};
    BYTE replacement[WindowBytes] = {};
    SIZE_T count = 0;
    DWORD oldProtection = 0;
    BOOL writable = FALSE;
    BOOL changed = FALSE;
    __try {
        count = Available(caller, TRUE);
        if (count > WindowBytes) count = WindowBytes;
        if (count < 7) return 0;
        Copy(original, caller, count);
        Copy(replacement, original, count);
        for (SIZE_T i = 0; i < ScanPositions && i < count; ++i) {
            if (count - i >= 7 && original[i] == 0x32 && original[i + 1] == 0xc0 && original[i + 2] == 0xe9) {
                replacement[i] = 0x90; replacement[i + 1] = 0x90; changed = TRUE;
            }
            if (count - i < 6 || original[i] != 0x6a || original[i + 1] != 0 ||
                original[i + 2] != 0x6a || original[i + 3] != 0 ||
                original[i + 4] != 0x6a || original[i + 5] != 2) continue;
            const SIZE_T offsets[3] = {7, 8, 11};
            for (SIZE_T j = 0; j < ARRAYSIZE(offsets); ++j) {
                const SIZE_T at = i + offsets[j];
                // Include the entire FF 15 + absolute address instruction.
                if (at <= count && count - at >= 6 && original[at] == 0xff && original[at + 1] == 0x15) {
                    replacement[i + 5] = 0; changed = TRUE; break;
                }
            }
        }
        if (!changed) return 0;
        if (!Equal(caller, original, count)) return 2;
#ifdef LE_REGION_TESTING
        if (failureStage == 10) return 2;
#endif
        if (!VirtualProtect(caller, count, PAGE_EXECUTE_READWRITE, &oldProtection)) return 2;
        writable = TRUE;
        // Do not rewrite unrelated bytes in the scanned window.
        for (SIZE_T i = 0; i < count; ++i)
            if (original[i] != replacement[i]) caller[i] = replacement[i];
        BOOL flushed = FlushInstructionCache(GetCurrentProcess(), caller, count);
#ifdef LE_REGION_TESTING
        if (failureStage == 11) flushed = FALSE;
#endif
        if (!flushed) {
            for (SIZE_T i = 0; i < count; ++i)
                if (original[i] != replacement[i]) caller[i] = original[i];
            FlushInstructionCache(GetCurrentProcess(), caller, count);
        }
        DWORD ignored = 0;
        BOOL restored = FALSE;
#ifdef LE_REGION_TESTING
        if (failureStage != 12)
#endif
            restored = VirtualProtect(caller, count, oldProtection, &ignored);
        writable = !restored;
        if (!restored) {
            for (SIZE_T i = 0; i < count; ++i)
                if (original[i] != replacement[i]) caller[i] = original[i];
            FlushInstructionCache(GetCurrentProcess(), caller, count);
            VirtualProtect(caller, count, oldProtection, &ignored);
            return 2;
        }
        return flushed ? 1 : 2;
    } __except (ExceptionFilter(GetExceptionCode())) {
        if (writable) {
            // Best effort under a concurrent unmap; never claim a patched call.
            __try {
                for (SIZE_T i = 0; i < count; ++i)
                    if (original[i] != replacement[i]) caller[i] = original[i];
                FlushInstructionCache(GetCurrentProcess(), caller, count);
                DWORD ignored = 0;
                VirtualProtect(caller, count, oldProtection, &ignored);
            } __except (ExceptionFilter(GetExceptionCode())) {}
        }
        return 2;
    }
}
DWORD PatchCaller(void* caller) {
    if (InterlockedCompareExchange(&patchLock, 1, 0) != 0) return 2;
    const DWORD result = PatchCallerUnlocked(static_cast<BYTE*>(caller));
    InterlockedExchange(&patchLock, 0);
    return result;
}

using MessageA = int (WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
using MessageW = int (WINAPI*)(HWND, LPCWSTR, LPCWSTR, UINT);
__declspec(noinline) int WINAPI RegionMessageA(HWND window, LPCSTR text, LPCSTR caption, UINT type) {
    if (MatchesText(text, FALSE) && PatchCaller(_ReturnAddress()) == 1) return 0;
    return reinterpret_cast<MessageA>(trampolines)(window, text, caption, type);
}
__declspec(noinline) int WINAPI RegionMessageW(HWND window, LPCWSTR text, LPCWSTR caption, UINT type) {
    if (MatchesText(text, TRUE) && PatchCaller(_ReturnAddress()) == 1) return 0;
    return reinterpret_cast<MessageW>(trampolines + 16)(window, text, caption, type);
}
void Jump(BYTE* bytes, const void* from, const void* to) {
    bytes[0] = 0xe9;
    const DWORD distance = static_cast<DWORD>(reinterpret_cast<uintptr_t>(to) -
        (reinterpret_cast<uintptr_t>(from) + 5));
    for (SIZE_T i = 0; i < 4; ++i) bytes[i + 1] = static_cast<BYTE>(distance >> (i * 8));
}
BOOL WriteEntry(BYTE* entry, const BYTE* expected, const BYTE* value, BOOL* rollbackCertain = nullptr) {
    if (rollbackCertain != nullptr) *rollbackCertain = TRUE;
    if (!Equal(entry, expected, 5)) { SetLastError(ERROR_INVALID_DATA); return FALSE; }
    DWORD previous = 0;
    if (!VirtualProtect(entry, 5, PAGE_EXECUTE_READWRITE, &previous)) return FALSE;
    Copy(entry, value, 5);
    BOOL flushed = FlushInstructionCache(GetCurrentProcess(), entry, 5);
    DWORD failure = flushed ? ERROR_SUCCESS : GetLastError();
#ifdef LE_REGION_TESTING
    if ((failureStage == 20 && entry == ansiEntry) || (failureStage == 21 && entry == wideEntry)) {
        flushed = FALSE; failure = ERROR_WRITE_FAULT;
    }
#endif
    if (!flushed) {
        Copy(entry, expected, 5);
        const BOOL rollbackFlushed = FlushInstructionCache(GetCurrentProcess(), entry, 5);
        if (rollbackCertain != nullptr) *rollbackCertain = rollbackFlushed;
    }
    DWORD ignored = 0;
    BOOL restored = FALSE;
#ifdef LE_REGION_TESTING
    if (!((failureStage == 22 && entry == ansiEntry) || (failureStage == 23 && entry == wideEntry)))
#endif
        restored = VirtualProtect(entry, 5, previous, &ignored);
    if (!restored) {
        const DWORD protectionError = GetLastError();
        Copy(entry, expected, 5);
        const BOOL rollbackFlushed = FlushInstructionCache(GetCurrentProcess(), entry, 5);
        const BOOL rollbackProtected = VirtualProtect(entry, 5, previous, &ignored);
        if (rollbackCertain != nullptr) *rollbackCertain = rollbackFlushed && rollbackProtected;
        SetLastError(failure != ERROR_SUCCESS ? failure : protectionError != ERROR_SUCCESS ? protectionError : ERROR_WRITE_FAULT);
        return FALSE;
    }
    if (!flushed) SetLastError(failure == ERROR_SUCCESS ? ERROR_WRITE_FAULT : failure);
    return flushed;
}
BOOL InstallUnlocked(HMODULE user32, LE_REGION_ERROR* error) {
    if (user32 == nullptr || user32 != GetModuleHandleW(L"user32.dll"))
        return Error(error, ERROR_INVALID_HANDLE, L"The initialized system user32 module is required for the region patch.");
    if (installed) return unsafeRollback ? Error(error, ERROR_WRITE_FAULT, L"A prior region patch rollback was not confirmed; abort target startup.") : TRUE;
    ansiEntry = reinterpret_cast<BYTE*>(GetProcAddress(user32, "MessageBoxA"));
    wideEntry = reinterpret_cast<BYTE*>(GetProcAddress(user32, "MessageBoxW"));
    if (Available(ansiEntry, TRUE) < 5 || Available(wideEntry, TRUE) < 5 ||
        !Equal(ansiEntry, SupportedEntry, 5) || !Equal(wideEntry, SupportedEntry, 5))
        return Error(error, ERROR_NOT_SUPPORTED, L"This Windows build has an unsupported MessageBox entry for the region patch.");
    // The detours and their original-code trampolines refer to this mapping.
    // Pin it for the optional feature's process lifetime so a game's dynamic
    // FreeLibrary/LoadLibrary cycle cannot leave stale entry addresses.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(ansiEntry), &pinned) || pinned != user32)
        return Error(error, GetLastError(), L"Could not preserve the system user32 mapping for the region patch.");
    Copy(ansiOriginal, ansiEntry, 5); Copy(wideOriginal, wideEntry, 5);
    trampolines = static_cast<BYTE*>(VirtualAlloc(nullptr, 32, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (trampolines == nullptr) return Error(error, GetLastError(), L"Could not allocate the region patch trampolines.");
    Copy(trampolines, ansiOriginal, 5); Copy(trampolines + 16, wideOriginal, 5);
    Jump(trampolines + 5, trampolines + 5, ansiEntry + 5);
    Jump(trampolines + 21, trampolines + 21, wideEntry + 5);
    DWORD previous = 0;
    if (!VirtualProtect(trampolines, 32, PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(GetCurrentProcess(), trampolines, 32)) {
        const DWORD failure = GetLastError(); VirtualFree(trampolines, 0, MEM_RELEASE); trampolines = nullptr;
        return Error(error, failure, L"Could not prepare executable region trampolines.");
    }
    Jump(ansiJump, ansiEntry, reinterpret_cast<const void*>(&RegionMessageA));
    Jump(wideJump, wideEntry, reinterpret_cast<const void*>(&RegionMessageW));
    BOOL ansiRollback = TRUE;
    if (!WriteEntry(ansiEntry, ansiOriginal, ansiJump, &ansiRollback)) {
        const DWORD failure = GetLastError();
        if (!ansiRollback) {
            installed = TRUE; unsafeRollback = TRUE;
            return Error(error, ERROR_WRITE_FAULT, L"Region patch rollback could not be confirmed; abort target startup.");
        }
        VirtualFree(trampolines, 0, MEM_RELEASE); trampolines = nullptr;
        return Error(error, failure, L"Could not install the ANSI region patch.");
    }
    BOOL installWide = TRUE;
#ifdef LE_REGION_TESTING
    if (failureStage == 1) { installWide = FALSE; SetLastError(ERROR_WRITE_FAULT); }
#endif
    BOOL wideRollback = TRUE;
    if (!installWide || !WriteEntry(wideEntry, wideOriginal, wideJump, &wideRollback)) {
        const DWORD failure = GetLastError();
        if (!WriteEntry(ansiEntry, ansiJump, ansiOriginal) || !wideRollback) {
            // Keep the live ANSI trampoline valid. Caller must abort startup.
            installed = TRUE; unsafeRollback = TRUE;
            return Error(error, ERROR_WRITE_FAULT, L"Region patch installation failed and rollback failed; abort target startup.");
        }
        VirtualFree(trampolines, 0, MEM_RELEASE); trampolines = nullptr;
        return Error(error, failure, L"Could not install the Unicode region patch; the ANSI patch was rolled back.");
    }
    installed = TRUE;
    return TRUE;
}
}

extern "C" BOOL __stdcall LeRegionInstall(HMODULE user32, LE_REGION_ERROR* error) {
    ClearError(error);
    if (InterlockedCompareExchange(&installLock, 1, 0) != 0)
        return Error(error, ERROR_BUSY, L"Region patch installation is already in progress.");
    const BOOL result = InstallUnlocked(user32, error);
    InterlockedExchange(&installLock, 0);
    return result;
}
extern "C" BOOL __stdcall LeRegionUninstall(LE_REGION_ERROR* error) {
    ClearError(error);
    if (InterlockedCompareExchange(&installLock, 1, 0) != 0)
        return Error(error, ERROR_BUSY, L"Region patch installation is already in progress.");
    BOOL result = TRUE;
    if (installed) {
        const BOOL wideRestored = Equal(wideEntry, wideOriginal, 5) || WriteEntry(wideEntry, wideJump, wideOriginal);
        const BOOL ansiRestored = Equal(ansiEntry, ansiOriginal, 5) || WriteEntry(ansiEntry, ansiJump, ansiOriginal);
        if (!wideRestored || !ansiRestored) result = Error(error, ERROR_WRITE_FAULT, L"Could not safely remove the region patch.");
        else if (!FlushInstructionCache(GetCurrentProcess(), ansiEntry, 5) ||
            !FlushInstructionCache(GetCurrentProcess(), wideEntry, 5)) {
            result = Error(error, GetLastError(), L"Could not confirm the restored region entries; trampolines remain allocated.");
        } else {
            // A caller must quiesce all other threads before explicit uninstall.
            VirtualFree(trampolines, 0, MEM_RELEASE); trampolines = nullptr; installed = FALSE; unsafeRollback = FALSE;
        }
    }
    InterlockedExchange(&installLock, 0);
    return result;
}
#ifdef LE_REGION_TESTING
extern "C" DWORD __stdcall LeRegionTestPatchCaller(void* caller) { return PatchCaller(caller); }
extern "C" BOOL __stdcall LeRegionTestMatchesText(const void* text, BOOL wide) { return MatchesText(text, wide); }
extern "C" void __stdcall LeRegionTestFailure(DWORD stage) { failureStage = stage; }
#endif
