#include "../RegionPatch.h"
#include <stdio.h>
#include <stdexcept>
#include <string>
#include <initializer_list>

namespace {
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
struct Memory {
    BYTE* data;
    explicit Memory(SIZE_T bytes = 4096) : data(static_cast<BYTE*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) {
        Require(data != nullptr, "VirtualAlloc failed");
        for (SIZE_T i = 0; i < bytes; ++i) data[i] = 0x90;
    }
    ~Memory() { VirtualFree(data, 0, MEM_RELEASE); }
    void Protect(DWORD value, SIZE_T bytes = 4096) { DWORD old = 0; Require(VirtualProtect(data, bytes, value, &old) != FALSE, "VirtualProtect failed"); }
};
void First(BYTE* at) { const BYTE signature[] = {0x32, 0xc0, 0xe9, 0, 0, 0, 0}; for (SIZE_T i = 0; i < sizeof(signature); ++i) at[i] = signature[i]; }
void Second(BYTE* at, SIZE_T offset) {
    const BYTE signature[] = {0x6a, 0, 0x6a, 0, 0x6a, 2};
    for (SIZE_T i = 0; i < sizeof(signature); ++i) at[i] = signature[i];
    at[offset] = 0xff; at[offset + 1] = 0x15;
    for (SIZE_T i = 2; i < 6; ++i) at[offset + i] = 0;
}
DWORD Protection(BYTE* address) { MEMORY_BASIC_INFORMATION information = {}; Require(VirtualQuery(address, &information, sizeof(information)) == sizeof(information), "VirtualQuery failed"); return information.Protect; }
void PatternTests() {
    for (const SIZE_T position : {0u, 127u}) {
        Memory memory; First(memory.data + position); memory.Protect(PAGE_EXECUTE_READ);
        Require(LeRegionTestPatchCaller(memory.data) == 1, "First pattern was not patched");
        Require(memory.data[position] == 0x90 && memory.data[position + 1] == 0x90, "First pattern patch bytes differ");
        Require(Protection(memory.data) == PAGE_EXECUTE_READ, "Code protection changed");
    }
    for (const SIZE_T position : {0u, 127u}) for (const SIZE_T offset : {7u, 8u, 11u}) {
        Memory memory; Second(memory.data + position, offset); memory.Protect(PAGE_EXECUTE_READ);
        Require(LeRegionTestPatchCaller(memory.data) == 1 && memory.data[position + 5] == 0, "Second pattern variant failed");
        Require(Protection(memory.data) == PAGE_EXECUTE_READ, "Second pattern code protection changed");
    }
    { Memory memory; First(memory.data + 128); memory.Protect(PAGE_EXECUTE_READ);
      Require(LeRegionTestPatchCaller(memory.data) == 0 && memory.data[128] == 0x32, "Out-of-window pattern changed"); }
    { Memory memory; First(memory.data); Require(LeRegionTestPatchCaller(memory.data) == 0, "Data memory was patched"); }
    { Memory memory; Second(memory.data, 9); memory.Protect(PAGE_EXECUTE_READ);
      Require(LeRegionTestPatchCaller(memory.data) == 0 && memory.data[5] == 2, "Unsupported signature changed"); }
    { Memory memory(8192); First(memory.data + 4096 - 7);
      memory.Protect(PAGE_EXECUTE_READ, 4096); DWORD old = 0;
      Require(VirtualProtect(memory.data + 4096, 4096, PAGE_NOACCESS, &old) != FALSE, "Boundary setup failed");
      Require(LeRegionTestPatchCaller(memory.data + 4096 - 7) == 1, "Complete page-boundary signature failed");
      Require(LeRegionTestPatchCaller(memory.data + 4096 - 2) == 0, "Truncated page-boundary scan did not stop");
      Require(LeRegionTestPatchCaller(memory.data + 4096) == 0, "No-access memory was read"); }
    { Memory memory; First(memory.data); memory.Protect(PAGE_EXECUTE_READ | PAGE_GUARD);
      Require(LeRegionTestPatchCaller(memory.data) == 0, "Guard page was scanned");
      Require(Protection(memory.data) == (PAGE_EXECUTE_READ | PAGE_GUARD), "Guard page protection was consumed"); }
    for (const DWORD stage : {10u, 11u, 12u}) {
        Memory memory; First(memory.data); memory.Protect(PAGE_EXECUTE_READ); LeRegionTestFailure(stage);
        Require(LeRegionTestPatchCaller(memory.data) == 2 && memory.data[0] == 0x32 && memory.data[1] == 0xc0, "Failed patch did not roll back");
        Require(Protection(memory.data) == PAGE_EXECUTE_READ, "Failed patch left writable code"); LeRegionTestFailure(0);
    }
    printf("PASS region signatures, bounds, guard pages, protection, patch rollback\n");
}
void TextTests() {
    Require(LeRegionTestMatchesText("This test", FALSE) != FALSE, "ANSI prefix failed");
    Require(LeRegionTestMatchesText(L"This test", TRUE) != FALSE, "Unicode prefix failed");
    Require(!LeRegionTestMatchesText("Other", FALSE) && !LeRegionTestMatchesText(L"Other", TRUE), "Ordinary prefix matched");
    Require(!LeRegionTestMatchesText(nullptr, FALSE), "Null text matched");
    Memory memory(8192); memory.data[4094] = 'T'; memory.data[4095] = 'h'; DWORD old = 0;
    Require(VirtualProtect(memory.data + 4096, 4096, PAGE_NOACCESS, &old) != FALSE, "Text boundary setup failed");
    Require(!LeRegionTestMatchesText(memory.data + 4094, FALSE), "Truncated text crossed the page boundary");
    Require(!LeRegionTestMatchesText(memory.data + 4096, TRUE), "Unreadable Unicode text was scanned");
    printf("PASS region text prefix and unreadable input boundaries\n");
}
void InstallTests() {
    LE_REGION_ERROR error = {};
    Require(!LeRegionInstall(nullptr, &error) && error.code == ERROR_INVALID_HANDLE, "Null module accepted");
    const HMODULE user32 = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Require(user32 != nullptr, "System user32 load failed");
    auto* ansi = reinterpret_cast<BYTE*>(GetProcAddress(user32, "MessageBoxA"));
    auto* wide = reinterpret_cast<BYTE*>(GetProcAddress(user32, "MessageBoxW"));
    Require(ansi != nullptr && wide != nullptr, "MessageBox lookup failed");
    BYTE beforeA[5] = {}, beforeW[5] = {};
    for (SIZE_T i = 0; i < 5; ++i) { beforeA[i] = ansi[i]; beforeW[i] = wide[i]; }
    const DWORD ansiProtection = Protection(ansi), wideProtection = Protection(wide);
    for (BYTE* changed : {ansi, wide}) {
        const BYTE original = changed[0];
        DWORD old = 0; Require(VirtualProtect(changed, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE, "Prologue test setup failed");
        changed[0] = 0xcc; DWORD ignored = 0;
        Require(VirtualProtect(changed, 5, old, &ignored) != FALSE && FlushInstructionCache(GetCurrentProcess(), changed, 5), "Prologue setup protection restore failed");
        Require(!LeRegionInstall(user32, &error) && error.code == ERROR_NOT_SUPPORTED, "Unsupported prologue accepted");
        Require(changed[0] == 0xcc && (changed == ansi ? wide[0] == beforeW[0] : ansi[0] == beforeA[0]), "Rejected installation modified an entry");
        Require(VirtualProtect(changed, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE, "Prologue restore failed");
        changed[0] = original;
        Require(VirtualProtect(changed, 5, old, &ignored) != FALSE && FlushInstructionCache(GetCurrentProcess(), changed, 5), "Prologue final restore failed");
    }
    LeRegionTestFailure(1);
    Require(!LeRegionInstall(user32, &error), "Injected second-hook failure was accepted"); LeRegionTestFailure(0);
    for (SIZE_T i = 0; i < 5; ++i) Require(ansi[i] == beforeA[i] && wide[i] == beforeW[i], "Partial installation did not roll back");
    for (const DWORD stage : {20u, 21u, 22u, 23u}) {
        LeRegionTestFailure(stage);
        Require(!LeRegionInstall(user32, &error) && error.code != ERROR_SUCCESS, "Injected entry flush/protection failure was accepted");
        LeRegionTestFailure(0);
        for (SIZE_T i = 0; i < 5; ++i) Require(ansi[i] == beforeA[i] && wide[i] == beforeW[i], "Failed entry write did not restore both prologues");
        Require(Protection(ansi) == ansiProtection && Protection(wide) == wideProtection, "Failed entry write changed protection");
    }
    const UINT acp = GetACP(); const LCID lcid = GetUserDefaultLCID();
    Require(LeRegionInstall(user32, &error) != FALSE, "Region install failed");
    Require(ansi[0] == 0xe9 && wide[0] == 0xe9, "Both MessageBox hooks were not installed");
    Require(Protection(ansi) == ansiProtection && Protection(wide) == wideProtection, "MessageBox protection changed");
    Require(GetACP() == acp && GetUserDefaultLCID() == lcid, "Region module changed locale");
    Require(LeRegionInstall(user32, &error) != FALSE, "Repeated install failed");
    Require(LeRegionUninstall(&error) != FALSE, "Uninstall failed");
    for (SIZE_T i = 0; i < 5; ++i) Require(ansi[i] == beforeA[i] && wide[i] == beforeW[i], "Uninstall did not restore entry bytes");
    FreeLibrary(user32);
    printf("PASS region installation, unsupported prologue, transactional rollback, locale isolation, uninstall\n");
}
void RunProbe(const wchar_t* probe) {
    std::wstring command = L"\"" + std::wstring(probe) + L"\" --self-install --ordinary";
    STARTUPINFOW startup = {}; startup.cb = sizeof(startup); PROCESS_INFORMATION process = {};
    Require(CreateProcessW(probe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE, "Probe process creation failed");
    const DWORD waited = WaitForSingleObject(process.hProcess, 15000);
    DWORD exitCode = 0; const BOOL read = GetExitCodeProcess(process.hProcess, &exitCode);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 100);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    if (read && waited == WAIT_OBJECT_0 && exitCode != 0) printf("Probe exit code: %lu\n", exitCode);
    Require(waited == WAIT_OBJECT_0 && read && exitCode == 0, "TLS/A/W/forwarding probe failed");
    printf("PASS region TLS caller, A/W signatures, ordinary MessageBox forwarding\n");
}
}
int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 2) { fprintf(stderr, "Usage: LERegion.Tests.exe absolute-probe-path\n"); return 2; }
        PatternTests(); TextTests(); InstallTests(); RunProbe(argv[1]);
        printf("LERegion tests passed.\n"); return 0;
    } catch (const std::exception& error) { fprintf(stderr, "LERegion tests failed: %s\n", error.what()); return 1; }
}
