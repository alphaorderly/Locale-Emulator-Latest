#include "../RegionPatch.h"
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <initializer_list>
#include <winternl.h>

#ifdef LE_REGION_DYNAMIC_LOAD
namespace dynamic_api {
decltype(&::GetWindowThreadProcessId) getWindowProcess = nullptr;
decltype(&::PostMessageW) postMessage = nullptr;
decltype(&::GetWindowTextW) getWindowText = nullptr;
decltype(&::EnumWindows) enumWindows = nullptr;
decltype(&::MessageBoxW) messageBox = nullptr;
decltype(&::SetWindowsHookExW) setHook = nullptr;
decltype(&::CallNextHookEx) callNext = nullptr;
decltype(&::UnhookWindowsHookEx) removeHook = nullptr;
}
#define GetWindowThreadProcessId dynamic_api::getWindowProcess
#define PostMessageW dynamic_api::postMessage
#define GetWindowTextW dynamic_api::getWindowText
#define EnumWindows dynamic_api::enumWindows
#define MessageBoxW dynamic_api::messageBox
#define SetWindowsHookExW dynamic_api::setHook
#define CallNextHookEx dynamic_api::callNext
#define UnhookWindowsHookEx dynamic_api::removeHook
#endif

namespace {
int tlsResult = -1;
wchar_t markerPath[32768] = {};
int patternCases = 0;
int stdinMatch = -1;
int stdoutOk = -1;
int stderrOk = -1;
int childExit = -1;
int mockTls = -1;
int mockMain = -1;
int businessDone = 0;
HHOOK closeHook = nullptr;
int dynamicInitiallyAbsent = -1;
int payloadExit = -1;
int reloadPreserved = -1;
const wchar_t Caption[] = L"Locale Emulator isolated region integration probe";
const char AnsiCaption[] = "Locale Emulator isolated region integration probe";
const wchar_t RegionTextW[] = L"This region probe exercises the original signatures.";
const char RegionTextA[] = "This region probe exercises the original signatures.";
const wchar_t OrdinaryTextW[] = L"A normal message remains visible and returns normally.";

BOOL Contains(const wchar_t* text, const wchar_t* needle) {
    for (; *text != 0; ++text) {
        const wchar_t* left = text; const wchar_t* right = needle;
        while (*right != 0 && *left == *right) { ++left; ++right; }
        if (*right == 0) return TRUE;
    }
    return FALSE;
}
BOOL NextArgument(const wchar_t*& cursor, wchar_t* output, SIZE_T capacity) {
    while (*cursor == L' ' || *cursor == L'\t') ++cursor;
    if (*cursor == 0) return FALSE;
    SIZE_T used = 0; BOOL quoted = FALSE;
    while (*cursor != 0 && (quoted || (*cursor != L' ' && *cursor != L'\t'))) {
        SIZE_T slashes = 0;
        while (*cursor == L'\\') { ++slashes; ++cursor; }
        if (*cursor == L'"') {
            for (SIZE_T i = 0; i < slashes / 2; ++i) { if (used + 1 >= capacity) return FALSE; output[used++] = L'\\'; }
            if (slashes % 2 != 0) { if (used + 1 >= capacity) return FALSE; output[used++] = *cursor++; }
            else if (quoted && cursor[1] == L'"') { if (used + 1 >= capacity) return FALSE; output[used++] = L'"'; cursor += 2; }
            else { quoted = !quoted; ++cursor; }
        } else {
            for (SIZE_T i = 0; i < slashes; ++i) { if (used + 1 >= capacity) return FALSE; output[used++] = L'\\'; }
            if (*cursor == 0 || (!quoted && (*cursor == L' ' || *cursor == L'\t'))) break;
            if (used + 1 >= capacity) return FALSE;
            output[used++] = *cursor++;
        }
    }
    output[used] = 0;
    return !quoted;
}
BOOL MarkerArgument() {
    wchar_t token[32768] = {};
    const wchar_t* cursor = GetCommandLineW();
    while (NextArgument(cursor, token, ARRAYSIZE(token))) {
        if (lstrcmpW(token, L"--marker") == 0) {
            if (!NextArgument(cursor, markerPath, ARRAYSIZE(markerPath) - 12)) return FALSE;
#ifdef LE_REGION_PAYLOAD
            SIZE_T used = 0;
            while (markerPath[used] != 0) ++used;
            const wchar_t suffix[] = L".dll";
            for (SIZE_T i = 0; i < ARRAYSIZE(suffix); ++i) markerPath[used + i] = suffix[i];
#endif
            return TRUE;
        }
    }
    return FALSE;
}
BOOL WriteMarker() {
    if (!MarkerArgument()) return TRUE;
    wchar_t tlsPath[32768] = {};
    SIZE_T used = 0;
    while (markerPath[used] != 0) { tlsPath[used] = markerPath[used]; ++used; }
    const wchar_t suffix[] = L".tls";
    for (SIZE_T i = 0; i < ARRAYSIZE(suffix); ++i) tlsPath[used + i] = suffix[i];
    const HANDLE marker = CreateFileW(tlsPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) return FALSE;
    const char text[] = "Application TLS executed.\n";
    DWORD written = 0;
    const BOOL success = WriteFile(marker, text, static_cast<DWORD>(sizeof(text) - 1), &written, nullptr) && written == sizeof(text) - 1;
    CloseHandle(marker);
    return success;
}
int Finish(int result) {
    if (markerPath[0] != 0) {
        const HANDLE marker = CreateFileW(markerPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (marker == INVALID_HANDLE_VALUE) return 41;
        TIME_ZONE_INFORMATION timezone = {};
        const DWORD timezoneStatus = GetTimeZoneInformation(&timezone);
        char report[1024] = {};
        const int length = sprintf_s(report, "pid=%lu\nexit=%d\ntlsResult=%d\nansi=%u\noem=%u\nuserLcid=%lu\nsystemLcid=%lu\npatternCases=%d\nstdinMatch=%d\nstdoutOk=%d\nstderrOk=%d\nchildExit=%d\nmockTls=%d\nmockMain=%d\nbusinessDone=%d\ndynamicInitiallyAbsent=%d\npayloadExit=%d\nreloadPreserved=%d\ntimezoneBias=%ld\ntimezoneStatus=%lu\n",
            GetCurrentProcessId(), result, tlsResult, GetACP(), GetOEMCP(), GetUserDefaultLCID(), GetSystemDefaultLCID(), patternCases,
            stdinMatch, stdoutOk, stderrOk, childExit, mockTls, mockMain, businessDone, dynamicInitiallyAbsent, payloadExit, reloadPreserved, timezone.Bias, timezoneStatus);
        DWORD written = 0;
        const BOOL success = length > 0 && WriteFile(marker, report, static_cast<DWORD>(length), &written, nullptr) && written == static_cast<DWORD>(length);
        CloseHandle(marker);
        if (!success) return 42;
    }
    return result;
}
void Put32(BYTE* buffer, SIZE_T& used, DWORD value) {
    for (SIZE_T i = 0; i < 4; ++i) buffer[used++] = static_cast<BYTE>(value >> (i * 8));
}
// Build one isolated caller per invocation, so a previous 128-byte scan cannot
// patch a later test's signature. No source executable is ever modified on disk.
int Probe(BOOL wide, int secondOffset, BOOL matchingText) {
    auto* code = static_cast<BYTE*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (code == nullptr) return -100;
    for (SIZE_T i = 0; i < 4096; ++i) code[i] = 0x90;
    SIZE_T used = 0;
    code[used++] = 0x6a; code[used++] = 0;
    code[used++] = 0x68; Put32(code, used, reinterpret_cast<DWORD>(wide ? static_cast<const void*>(Caption) : AnsiCaption));
    code[used++] = 0x68; Put32(code, used, reinterpret_cast<DWORD>(wide ? static_cast<const void*>(matchingText ? RegionTextW : OrdinaryTextW) : RegionTextA));
    code[used++] = 0x6a; code[used++] = 0;
    code[used++] = 0xb8;
    Put32(code, used, reinterpret_cast<DWORD>(GetProcAddress(GetModuleHandleW(L"user32.dll"), wide ? "MessageBoxW" : "MessageBoxA")));
    code[used++] = 0xff; code[used++] = 0xd0;
    SIZE_T resultByte = used;
    if (secondOffset == 0) {
        code[used++] = 0x32; code[used++] = 0xc0; code[used++] = 0xe9;
        Put32(code, used, 0);
    } else {
        code[used++] = 0xeb; code[used++] = static_cast<BYTE>(secondOffset + 6);
        const SIZE_T signature = used;
        const BYTE pushes[] = {0x6a, 0, 0x6a, 0, 0x6a, 2};
        for (SIZE_T i = 0; i < ARRAYSIZE(pushes); ++i) code[used++] = pushes[i];
        while (used < signature + static_cast<SIZE_T>(secondOffset)) code[used++] = 0x90;
        code[used++] = 0xff; code[used++] = 0x15; Put32(code, used, 0);
        resultByte = signature + 5;
    }
    code[used++] = 0x0f; code[used++] = 0xb6; code[used++] = 0x05;
    Put32(code, used, reinterpret_cast<DWORD>(code + resultByte));
    code[used++] = 0xc3;
    DWORD previous = 0;
    if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(GetCurrentProcess(), code, used)) { VirtualFree(code, 0, MEM_RELEASE); return -101; }
    const int result = reinterpret_cast<int (__cdecl*)()>(code)();
    MEMORY_BASIC_INFORMATION information = {};
    const BOOL queried = VirtualQuery(code, &information, sizeof(information)) == sizeof(information);
    VirtualFree(code, 0, MEM_RELEASE);
    if (!queried || information.Protect != PAGE_EXECUTE_READ) return -102;
    return result;
}
LRESULT CALLBACK CloseMockMessage(int code, WPARAM window, LPARAM information) {
    // Same-thread CBT closure works even inside application TLS. It needs no
    // helper thread that would be blocked by the loader's initialization lock.
    if (code == HCBT_ACTIVATE) PostMessageW(reinterpret_cast<HWND>(window), WM_COMMAND, IDCANCEL, 0);
    return CallNextHookEx(closeHook, code, window, information);
}
int WINAPI MockRegionDecision(int regionCode, int, int) { return regionCode == 0 ? 1 : 0; }
using MockDecisionFunction = int (WINAPI*)(int, int, int);
MockDecisionFunction mockDecision = &MockRegionDecision;
int MockRegionCheck(BOOL wide, BOOL secondPattern) {
    auto* code = static_cast<BYTE*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (code == nullptr) return -100;
    for (SIZE_T i = 0; i < 4096; ++i) code[i] = 0x90;
    SIZE_T used = 0;
    code[used++] = 0x6a; code[used++] = 0;
    code[used++] = 0x68; Put32(code, used, reinterpret_cast<DWORD>(wide ? static_cast<const void*>(Caption) : AnsiCaption));
    code[used++] = 0x68; Put32(code, used, reinterpret_cast<DWORD>(wide ? static_cast<const void*>(RegionTextW) : RegionTextA));
    code[used++] = 0x6a; code[used++] = 0;
    code[used++] = 0xb8;
    Put32(code, used, reinterpret_cast<DWORD>(GetProcAddress(GetModuleHandleW(L"user32.dll"), wide ? "MessageBoxW" : "MessageBoxA")));
    code[used++] = 0xff; code[used++] = 0xd0;
    if (secondPattern) {
        // A region restriction calls a real decision function with region 2.
        // The original second signature changes the argument to region 0.
        const BYTE pushes[] = {0x6a, 0, 0x6a, 0, 0x6a, 2, 0x90, 0xff, 0x15};
        for (SIZE_T i = 0; i < ARRAYSIZE(pushes); ++i) code[used++] = pushes[i];
        Put32(code, used, reinterpret_cast<DWORD>(&mockDecision));
    } else {
        // An otherwise permitted work branch is reset to blocked by XOR AL,AL.
        // Removing that reset makes the function actually return allowed.
        code[used++] = 0xb8; Put32(code, used, 1);
        code[used++] = 0x32; code[used++] = 0xc0; code[used++] = 0xe9;
        Put32(code, used, 0);
    }
    code[used++] = 0xc3;
    DWORD old = 0;
    if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old) || !FlushInstructionCache(GetCurrentProcess(), code, used)) {
        VirtualFree(code, 0, MEM_RELEASE); return -101;
    }
    closeHook = SetWindowsHookExW(WH_CBT, CloseMockMessage, nullptr, GetCurrentThreadId());
    if (closeHook == nullptr) { VirtualFree(code, 0, MEM_RELEASE); return -103; }
    const int allowed = reinterpret_cast<int (__cdecl*)()>(code)();
    const BOOL unhooked = UnhookWindowsHookEx(closeHook); closeHook = nullptr;
    VirtualFree(code, 0, MEM_RELEASE);
    return unhooked ? allowed : -104;
}
BOOL CompleteMockJob() {
    if (markerPath[0] == 0) return FALSE;
    wchar_t resultPath[32768] = {};
    SIZE_T used = 0;
    while (markerPath[used] != 0) { resultPath[used] = markerPath[used]; ++used; }
    const wchar_t suffix[] = L".result";
    for (SIZE_T i = 0; i < ARRAYSIZE(suffix); ++i) resultPath[used + i] = suffix[i];
    const HANDLE result = CreateFileW(resultPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (result == INVALID_HANDLE_VALUE) return FALSE;
    int total = 0;
    for (int value = 1; value <= 100; ++value) total += value;
    char work[128] = {};
    const int length = sprintf_s(work, "region=allowed\njob=sum(1..100)\nresult=%d\n", total);
    DWORD written = 0;
    const BOOL success = length > 0 && WriteFile(result, work, static_cast<DWORD>(length), &written, nullptr) && written == static_cast<DWORD>(length);
    CloseHandle(result); return success;
}
BOOL CALLBACK CloseProbeWindow(HWND window, LPARAM) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId()) return TRUE;
    wchar_t text[128] = {};
    GetWindowTextW(window, text, ARRAYSIZE(text));
    if (lstrcmpW(text, Caption) == 0) PostMessageW(window, WM_CLOSE, 0, 0);
    return TRUE;
}
DWORD WINAPI CloseOrdinary(void*) {
    for (int attempt = 0; attempt < 200; ++attempt) {
        EnumWindows(CloseProbeWindow, 0);
        Sleep(10);
    }
    return 0;
}
void NTAPI BeforeEntry(void*, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return;
    // Integration-only marker: proves that a supposedly suspended process has
    // not executed its application TLS callbacks. Never enabled by default.
    if (!WriteMarker()) { tlsResult = 40; return; }
#ifdef LE_REGION_DYNAMIC_LOAD
    dynamicInitiallyAbsent = GetModuleHandleW(L"user32.dll") == nullptr ? 1 : 0;
    tlsResult = dynamicInitiallyAbsent == 1 ? 0 : 47;
#else
    const wchar_t* command = GetCommandLineW();
    if (Contains(command, L"--self-install")) {
        LE_REGION_ERROR error = {};
        if (!LeRegionInstall(GetModuleHandleW(L"user32.dll"), &error)) { tlsResult = 1000 + static_cast<int>(error.code); return; }
    }
    if (Contains(command, L"--expect-region") || Contains(command, L"--self-install")) {
        const auto* wide = reinterpret_cast<const BYTE*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "MessageBoxW"));
        const auto* ansi = reinterpret_cast<const BYTE*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "MessageBoxA"));
        if (wide == nullptr || ansi == nullptr || wide[0] != 0xe9 || ansi[0] != 0xe9) { tlsResult = 20; return; }
        tlsResult = Probe(TRUE, 0, TRUE) == 0x90 ? 0 : 21;
        if (tlsResult == 0) ++patternCases;
    } else tlsResult = 0;
    if (tlsResult == 0 && (Contains(command, L"--mock-allow") || Contains(command, L"--mock-block"))) {
        const int first = MockRegionCheck(TRUE, FALSE), second = MockRegionCheck(FALSE, TRUE);
        mockTls = first == 1 && second == 1 ? 1 : first == 0 && second == 0 ? 0 : -2;
        if (mockTls < 0) tlsResult = 44;
    }
#endif
}
#ifdef LE_REGION_DYNAMIC_LOAD
struct RegionDllNotice {
    ULONG flags;
    const UNICODE_STRING* fullName;
    const UNICODE_STRING* baseName;
    void* base;
    ULONG imageBytes;
};
using ProtectNative = LONG (NTAPI*)(HANDLE, void**, SIZE_T*, ULONG, ULONG*);
using FlushNative = LONG (NTAPI*)(HANDLE, void*, ULONG);
ProtectNative faultProtect = nullptr;
FlushNative faultFlush = nullptr;
void* faultCookie = nullptr;
BYTE* FindMessageBoxA(void* module, ULONG imageBytes) {
    auto* base = static_cast<BYTE*>(module);
    if (imageBytes < sizeof(IMAGE_DOS_HEADER)) return nullptr;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        static_cast<ULONG>(dos->e_lfanew) > imageBytes - sizeof(IMAGE_NT_HEADERS32)) return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const auto directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (directory.VirtualAddress == 0 || directory.VirtualAddress > imageBytes - sizeof(IMAGE_EXPORT_DIRECTORY)) return nullptr;
    const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
    if (exports->NumberOfNames > imageBytes / 4 || exports->NumberOfFunctions > imageBytes / 4 ||
        exports->AddressOfNames > imageBytes - exports->NumberOfNames * 4 ||
        exports->AddressOfNameOrdinals > imageBytes - exports->NumberOfNames * 2 ||
        exports->AddressOfFunctions > imageBytes - exports->NumberOfFunctions * 4) return nullptr;
    const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
    const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
    const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
    const char wanted[] = "MessageBoxA";
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        if (names[i] > imageBytes - sizeof(wanted)) continue;
        BOOL same = TRUE;
        for (SIZE_T j = 0; j < sizeof(wanted); ++j) if (base[names[i] + j] != static_cast<BYTE>(wanted[j])) { same = FALSE; break; }
        if (!same || ordinals[i] >= exports->NumberOfFunctions) continue;
        const DWORD rva = functions[ordinals[i]];
        if (rva < imageBytes && (rva < directory.VirtualAddress || rva >= directory.VirtualAddress + directory.Size)) return base + rva;
    }
    return nullptr;
}
void NTAPI UnsupportedUser32Entry(ULONG reason, const RegionDllNotice* notice, void*) {
    if (reason != 1 || notice == nullptr || notice->baseName == nullptr || notice->baseName->Length != 20) return;
    const wchar_t expected[] = L"user32.dll";
    for (SIZE_T i = 0; i < ARRAYSIZE(expected) - 1; ++i) {
        wchar_t value = notice->baseName->Buffer[i];
        if (value >= L'A' && value <= L'Z') value += L'a' - L'A';
        if (value != expected[i]) return;
    }
    BYTE* entry = FindMessageBoxA(notice->base, notice->imageBytes);
    if (entry == nullptr) return;
    void* page = entry; SIZE_T bytes = 1; ULONG previous = 0;
    if (faultProtect(reinterpret_cast<HANDLE>(-1), &page, &bytes, PAGE_EXECUTE_READWRITE, &previous) < 0) return;
    *entry = 0xcc; // Test process copy only: deliberately unsupported prologue.
    faultFlush(reinterpret_cast<HANDLE>(-1), entry, 1);
    ULONG ignored = 0;
    faultProtect(reinterpret_cast<HANDLE>(-1), &page, &bytes, previous, &ignored);
}
BOOL EnableUnsupportedEntryTest() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) return FALSE;
    faultProtect = reinterpret_cast<ProtectNative>(GetProcAddress(ntdll, "NtProtectVirtualMemory"));
    faultFlush = reinterpret_cast<FlushNative>(GetProcAddress(ntdll, "NtFlushInstructionCache"));
    using RegisterNotice = LONG (NTAPI*)(ULONG, void (NTAPI*)(ULONG, const RegionDllNotice*, void*), void*, void**);
    const auto registerNotice = reinterpret_cast<RegisterNotice>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    return faultProtect != nullptr && faultFlush != nullptr && registerNotice != nullptr &&
        registerNotice(0, UnsupportedUser32Entry, nullptr, &faultCookie) >= 0;
}
BOOL InitializeDynamicUser32() {
    const HMODULE user32 = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (user32 == nullptr) return FALSE;
#define RESOLVE_REGION_API(variable, name) dynamic_api::variable = reinterpret_cast<decltype(dynamic_api::variable)>(GetProcAddress(user32, name)); if (dynamic_api::variable == nullptr) return FALSE
    RESOLVE_REGION_API(getWindowProcess, "GetWindowThreadProcessId");
    RESOLVE_REGION_API(postMessage, "PostMessageW");
    RESOLVE_REGION_API(getWindowText, "GetWindowTextW");
    RESOLVE_REGION_API(enumWindows, "EnumWindows");
    RESOLVE_REGION_API(messageBox, "MessageBoxW");
    RESOLVE_REGION_API(setHook, "SetWindowsHookExW");
    RESOLVE_REGION_API(callNext, "CallNextHookEx");
    RESOLVE_REGION_API(removeHook, "UnhookWindowsHookEx");
#undef RESOLVE_REGION_API
    if (Contains(GetCommandLineW(), L"--self-install")) {
        LE_REGION_ERROR error = {};
        if (!LeRegionInstall(user32, &error)) return FALSE;
    }
    if (Contains(GetCommandLineW(), L"--reload-user32")) {
        if (!FreeLibrary(user32) || GetModuleHandleW(L"user32.dll") != user32) return FALSE;
        const HMODULE reloaded = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (reloaded != user32 || GetProcAddress(reloaded, "MessageBoxW") != reinterpret_cast<FARPROC>(dynamic_api::messageBox)) return FALSE;
        reloadPreserved = 1;
    }
    return TRUE;
}
BOOL RunPayload() {
    wchar_t payload[32768] = {};
    const DWORD length = GetModuleFileNameW(nullptr, payload, ARRAYSIZE(payload));
    if (length == 0 || length >= ARRAYSIZE(payload)) return FALSE;
    SIZE_T directory = length;
    while (directory != 0 && payload[directory - 1] != L'\\' && payload[directory - 1] != L'/') --directory;
    const wchar_t name[] = L"LERegion.Payload.dll";
    if (directory + ARRAYSIZE(name) > ARRAYSIZE(payload)) return FALSE;
    for (SIZE_T i = 0; i < ARRAYSIZE(name); ++i) payload[directory + i] = name[i];
    const HMODULE module = LoadLibraryExW(payload, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) return FALSE;
    const auto run = reinterpret_cast<int (__stdcall*)()>(GetProcAddress(module, "RegionPayloadRun"));
    if (run == nullptr) return FALSE;
    payloadExit = run();
    // Keep the module alive until process exit; its region callbacks are active.
    return payloadExit == 0 || payloadExit == 77;
}
#endif
}
#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) PIMAGE_TLS_CALLBACK regionTlsCallback = BeforeEntry;
#pragma comment(linker, "/INCLUDE:__tls_used")
#pragma comment(linker, "/INCLUDE:_regionTlsCallback")

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { fprintf(stderr, "Use --expect-region, --expect-no-region, or --self-install.\n"); return Finish(2); }
    if (tlsResult != 0) { printf("Region TLS probe failed: %d\n", tlsResult); return Finish(tlsResult); }
#ifdef LE_REGION_DYNAMIC_LOAD
    if (Contains(GetCommandLineW(), L"--unsupported-entry") && !EnableUnsupportedEntryTest()) return Finish(50);
    if (Contains(GetCommandLineW(), L"--load-payload") && !RunPayload()) return Finish(48);
    if (!InitializeDynamicUser32()) return Finish(49);
#endif
    const BOOL expectOff = argc >= 2 && lstrcmpW(argv[1], L"--expect-no-region") == 0;
    if (expectOff) {
        const auto* entry = reinterpret_cast<const BYTE*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "MessageBoxW"));
        if (entry == nullptr || entry[0] == 0xe9) return Finish(30);
    }
    if (!expectOff) for (const BOOL wide : {TRUE, FALSE}) {
        if (Probe(wide, 0, TRUE) != 0x90) return Finish(31);
        ++patternCases;
        for (const int offset : {7, 8, 11}) {
            if (Probe(wide, offset, TRUE) != 0) return Finish(32);
            ++patternCases;
        }
    }
    if (Contains(GetCommandLineW(), L"--ordinary")) {
        const HANDLE closer = CreateThread(nullptr, 0, CloseOrdinary, nullptr, 0, nullptr);
        if (closer == nullptr) return Finish(33);
        const int normal = MessageBoxW(nullptr, OrdinaryTextW, Caption, MB_OKCANCEL);
        const int unmatched = Probe(TRUE, 0, FALSE);
        WaitForSingleObject(closer, 5000); CloseHandle(closer);
        if (normal != IDCANCEL || unmatched != 0x32) return Finish(34);
    }
#ifndef LE_REGION_PAYLOAD
    if (Contains(GetCommandLineW(), L"--io-probe")) {
        char input[64] = {}; DWORD received = 0;
        const char expected[] = "region stdin marker";
        stdinMatch = ReadFile(GetStdHandle(STD_INPUT_HANDLE), input, ARRAYSIZE(input), &received, nullptr) && received == sizeof(expected) - 1;
        for (DWORD i = 0; stdinMatch && i < received; ++i) if (input[i] != expected[i]) stdinMatch = FALSE;
        const char out[] = "region stdout marker\n", err[] = "region stderr marker\n";
        DWORD written = 0;
        stdoutOk = WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out, static_cast<DWORD>(sizeof(out) - 1), &written, nullptr) && written == sizeof(out) - 1;
        stderrOk = WriteFile(GetStdHandle(STD_ERROR_HANDLE), err, static_cast<DWORD>(sizeof(err) - 1), &written, nullptr) && written == sizeof(err) - 1;
        if (!stdinMatch || !stdoutOk || !stderrOk) return Finish(43);
    }
    if (Contains(GetCommandLineW(), L"--spawn-child")) {
        wchar_t path[32768] = {};
        if (GetModuleFileNameW(nullptr, path, ARRAYSIZE(path)) == 0) return Finish(35);
        wchar_t command[32768] = {};
        if (swprintf_s(command, L"\"%s\" --expect-region", path) < 0) return Finish(36);
        STARTUPINFOW startup = {}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION child = {};
        if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) return Finish(37);
        const DWORD waited = WaitForSingleObject(child.hProcess, 10000);
        DWORD exitCode = 0;
        const BOOL read = GetExitCodeProcess(child.hProcess, &exitCode);
        if (waited != WAIT_OBJECT_0) TerminateProcess(child.hProcess, 38);
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        childExit = static_cast<int>(exitCode);
        if (!read || waited != WAIT_OBJECT_0 || exitCode != 0) return Finish(39);
    }
#endif
    if (Contains(GetCommandLineW(), L"--mock-allow") || Contains(GetCommandLineW(), L"--mock-block")) {
        const int first = MockRegionCheck(FALSE, FALSE), second = MockRegionCheck(TRUE, TRUE);
        mockMain = first == 1 && second == 1 ? 1 : first == 0 && second == 0 ? 0 : -2;
        if (mockMain < 0) return Finish(45);
#ifndef LE_REGION_DYNAMIC_LOAD
        if (mockMain != mockTls) return Finish(45);
#endif
        if (mockMain == 0) { printf("Mock application: regional restriction blocked the job.\n"); return Finish(77); }
        businessDone = CompleteMockJob();
        if (!businessDone) return Finish(46);
        printf("Mock application: regional restriction passed; job result 5050 was written.\n");
    }
    printf("Region TLS/A/W/signatures/protection passed, ACP=%u LCID=%lu\n", GetACP(), GetUserDefaultLCID());
    return Finish(0);
}
#ifdef LE_REGION_PAYLOAD
extern "C" int __stdcall RegionPayloadRun() {
    wchar_t name[] = L"LERegion.Payload.dll";
    wchar_t expected[] = L"--expect-region";
    wchar_t expectedOff[] = L"--expect-no-region";
    wchar_t* arguments[] = {name, Contains(GetCommandLineW(), L"--expect-no-region") ? expectedOff : expected};
    return wmain(2, arguments);
}
#endif
