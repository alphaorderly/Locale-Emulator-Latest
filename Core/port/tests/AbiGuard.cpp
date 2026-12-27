#include "../../../LEWorker/CoreAbi.h"
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) return 64;
    const int mode = _wtoi(argv[4]);
    const wchar_t subKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Nls\\CodePage";
    const wchar_t value[] = L"ACP", data[] = L"932";
    const bool records = mode != 0;
    const SIZE_T header = sizeof(le::core::EnvironmentHeader);
    const SIZE_T strings = sizeof(subKey) + sizeof(value) + sizeof(data);
    const SIZE_T bytes = header + (records ? sizeof(le::core::RegistryRedirection64) + strings : 0);
    SYSTEM_INFO system{}; GetSystemInfo(&system);
    auto* pages = static_cast<BYTE*>(VirtualAlloc(nullptr, 2 * system.dwPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (pages == nullptr) return 65;
    DWORD old;
    if (!VirtualProtect(pages + system.dwPageSize, system.dwPageSize, PAGE_NOACCESS, &old)) return 66;
    auto* leb = reinterpret_cast<le::core::EnvironmentHeader*>(pages + system.dwPageSize - bytes);
    ZeroMemory(leb, bytes);
    leb->ansiCodePage = leb->oemCodePage = 932;
    leb->localeId = 1041; leb->defaultCharset = 128; leb->hookUiLanguageApi = 1;
    leb->timeZone.bias = -540;
    if (records) {
        leb->numberOfRegistryRedirectionEntries = 1;
        auto* pair = reinterpret_cast<le::core::RegistryRedirection64*>(reinterpret_cast<BYTE*>(leb) + header);
        const SIZE_T subOffset = header + sizeof(*pair), valueOffset = subOffset + sizeof(subKey), dataOffset = valueOffset + sizeof(value);
        CopyMemory(reinterpret_cast<BYTE*>(leb) + subOffset, subKey, sizeof(subKey));
        CopyMemory(reinterpret_cast<BYTE*>(leb) + valueOffset, value, sizeof(value));
        CopyMemory(reinterpret_cast<BYTE*>(leb) + dataOffset, data, sizeof(data));
        pair->original.root = static_cast<std::uint64_t>(reinterpret_cast<std::intptr_t>(HKEY_LOCAL_MACHINE));
        pair->original.subKey = {sizeof(subKey)-2, sizeof(subKey), subOffset};
        pair->original.valueName = {sizeof(value)-2, sizeof(value), valueOffset};
        pair->original.dataType = REG_SZ;
        pair->redirected = pair->original;
        pair->redirected.data = dataOffset; pair->redirected.dataSize = sizeof(data);
        if (mode == 2) pair->redirected.data = 1024 * 1024;
        if (mode == 3) leb->numberOfRegistryRedirectionEntries = 8192;
    }
    HMODULE loader = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (loader == nullptr) { std::printf("LoadLibrary failed=%lu\n", GetLastError()); return 67; }
    auto create = reinterpret_cast<le::core::CreateProcessFunction>(GetProcAddress(loader, "LeCreateProcess"));
    if (create == nullptr) return 68;
    std::wstring command = L"\"" + std::wstring(argv[2]) + L"\" \"" + argv[3] + L"\" \"path with spaces\" \"\" \"한국어\"";
    std::vector<wchar_t> mutableCommand(command.begin(), command.end()); mutableCommand.push_back(0);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    le::core::ProcessInformation process{};
    const LONG status = create(leb, argv[2], mutableCommand.data(), nullptr, CREATE_SUSPENDED, &startup, &process, nullptr, nullptr, nullptr, nullptr);
    // The exact end of LEB is followed by PAGE_NOACCESS. The old oversized
    // copy faults here for registry records; a correct core never reads it.
    VirtualFree(pages, 0, MEM_RELEASE);
    if (mode >= 2) {
        if (status != static_cast<LONG>(0xC000000D) || process.process != nullptr) return 69;
        std::printf("PASS bounded LEB rejected before target creation: mode=%d status=%08lx\n", mode, status);
        return 0;
    }
    if (status < 0 || process.process == nullptr) { std::printf("Create failed=%08lx\n", status); return 70; }
    if (ResumeThread(process.thread) == static_cast<DWORD>(-1)) return 71;
    DWORD exitCode = 0;
    if (WaitForSingleObject(process.process, 15000) != WAIT_OBJECT_0) { TerminateProcess(process.process, 72); return 72; }
    GetExitCodeProcess(process.process, &exitCode);
    CloseHandle(process.thread); CloseHandle(process.process);
    std::printf("PASS bounded LEB copy: mode=%d bytes=%zu targetExit=%lu\n", mode, bytes, exitCode);
    return static_cast<int>(exitCode);
}
