#include <Windows.h>
#include <winternl.h>
#include <cstdint>
#include <cwchar>
#include <string>

namespace {
wchar_t marker[32768]{};
bool WriteMarker(const wchar_t* path) {
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    constexpr char value[] = "Application code executed.\n";
    DWORD written = 0;
    const bool success = WriteFile(file, value, sizeof(value) - 1, &written, nullptr) != FALSE;
    CloseHandle(file);
    return success && written == sizeof(value) - 1;
}
bool NativeLowAccessChild(const wchar_t* self, const wchar_t* report) {
    // Fixed x86 native ABI from the pinned core header. No archived libraries.
    struct alignas(8) CreateInfo { SIZE_T size; ULONG state; BYTE information[64]; };
    struct Attribute { ULONG number; SIZE_T size; void* value; SIZE_T* returned; };
    struct Attributes { SIZE_T size; Attribute values[2]; };
    struct ClientId { HANDLE process, thread; };
    static_assert(sizeof(CreateInfo) == 72 && sizeof(Attribute) == 16);
    using Parameters = NTSTATUS(NTAPI*)(void**, UNICODE_STRING*, UNICODE_STRING*, UNICODE_STRING*, UNICODE_STRING*, void*, UNICODE_STRING*, UNICODE_STRING*, UNICODE_STRING*, UNICODE_STRING*, ULONG);
    using Create = NTSTATUS(NTAPI*)(HANDLE*, HANDLE*, ACCESS_MASK, ACCESS_MASK, void*, void*, ULONG, ULONG, void*, CreateInfo*, Attributes*);
    using Destroy = void(NTAPI*)(void*);
    const HMODULE native = GetModuleHandleW(L"ntdll.dll");
    const auto parameters = reinterpret_cast<Parameters>(GetProcAddress(native, "RtlCreateProcessParametersEx"));
    const auto create = reinterpret_cast<Create>(GetProcAddress(native, "NtCreateUserProcess"));
    const auto destroy = reinterpret_cast<Destroy>(GetProcAddress(native, "RtlDestroyProcessParameters"));
    if (!parameters || !create || !destroy) return false;
    std::wstring image = L"\\??\\" + std::wstring(self);
    std::wstring command = L"\"" + std::wstring(self) + L"\" \"" + report + L".native-child\"";
    UNICODE_STRING imageName{static_cast<USHORT>(image.size()*2),static_cast<USHORT>((image.size()+1)*2),image.data()};
    UNICODE_STRING commandLine{static_cast<USHORT>(command.size()*2),static_cast<USHORT>((command.size()+1)*2),command.data()};
    void* processParameters = nullptr;
    wchar_t* environment = GetEnvironmentStringsW();
    const NTSTATUS built = parameters(&processParameters,&imageName,nullptr,nullptr,&commandLine,environment,nullptr,nullptr,nullptr,nullptr,1);
    FreeEnvironmentStringsW(environment);
    if (built < 0) return false;
    CreateInfo info{}; info.size=sizeof(info);
    ClientId id{};
    Attributes attributes{sizeof(attributes),{{0x20005,imageName.Length,imageName.Buffer,nullptr},{0x10003,sizeof(id),&id,nullptr}}};
    HANDLE process=nullptr,thread=nullptr;
    const NTSTATUS status=create(&process,&thread,PROCESS_QUERY_LIMITED_INFORMATION,THREAD_QUERY_LIMITED_INFORMATION,nullptr,nullptr,0,1,processParameters,&info,&attributes);
    destroy(processParameters);
    WriteMarker((std::wstring(report)+L".native-status-"+std::to_wstring(static_cast<ULONG>(status))).c_str());
    WriteMarker((std::wstring(report)+L".native-child-pid-"+std::to_wstring(reinterpret_cast<ULONG_PTR>(id.process))).c_str());
    const bool clean=process==nullptr && thread==nullptr;
    if (process) { TerminateProcess(process,90); CloseHandle(process); }
    if (thread) CloseHandle(thread);
    if (info.state==6) {
        const auto file=*reinterpret_cast<HANDLE*>(info.information+4),section=*reinterpret_cast<HANDLE*>(info.information+8);
        if(file) CloseHandle(file); if(section) CloseHandle(section);
    }
    return status==static_cast<NTSTATUS>(0xc0000022u) && clean;
}
bool NativeX64ChildAllowed(const wchar_t* report) {
    wchar_t windows[MAX_PATH]{};
    if (GetWindowsDirectoryW(windows,MAX_PATH)==0) return false;
    const std::wstring executable=std::wstring(windows)+L"\\Sysnative\\cmd.exe";
    std::wstring command=L"\""+executable+L"\" /d /c exit 0";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process))return false;
    BOOL wow64=TRUE;
    const bool native=IsWow64Process(process.hProcess,&wow64)!=FALSE && !wow64;
    const DWORD waited=WaitForSingleObject(process.hProcess,15000);
    DWORD code=1;GetExitCodeProcess(process.hProcess,&code);
    if(waited!=WAIT_OBJECT_0)TerminateProcess(process.hProcess,91);
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
    if(native && waited==WAIT_OBJECT_0 && code==0){WriteMarker((std::wstring(report)+L".native-x64-allowed").c_str());return true;}
    return false;
}
void NTAPI ProbeTls(PVOID, DWORD reason, PVOID) {
    if (reason != DLL_PROCESS_ATTACH) return;
    // No CRT in this pre-main sentinel. The first argument is always quoted.
    const wchar_t* line = GetCommandLineW();
    bool quote = false;
    while (*line != 0) {
        if (*line == L'"') quote = !quote;
        else if (!quote && (*line == L' ' || *line == L'\t')) break;
        ++line;
    }
    while (*line == L' ' || *line == L'\t') ++line;
    if (*line++ != L'"') return;
    DWORD count = 0;
    while (*line != 0 && *line != L'"' && count < 32760) marker[count++] = *line++;
    for (const wchar_t ch : L".tls") marker[count++] = ch;
    WriteMarker(marker);
}
}
#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK leInitializationTls = ProbeTls;
#pragma comment(linker, "/INCLUDE:__tls_used")
#pragma comment(linker, "/INCLUDE:_leInitializationTls")

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 64;
    if (!WriteMarker((std::wstring(argv[1]) + L".main").c_str())) return 65;
    // Keep both modules as ordinary imports, so each required module hook runs
    // before application TLS, including the GDI-failure fixture.
    const HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr || GetDesktopWindow() == nullptr) return 66;
    DeleteDC(dc);
    if (argc > 2 && std::wcscmp(argv[2], L"--spawn-child") == 0) {
        wchar_t self[32768]{};
        if (GetModuleFileNameW(nullptr, self, 32768) == 0) return 67;
        const bool nativeFailedCleanly=NativeLowAccessChild(self,argv[1]);
        std::wstring command = L"\"" + std::wstring(self) + L"\" \"" + argv[1] + L".child\"";
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child)) {
            const DWORD error = GetLastError();
            WriteMarker((std::wstring(argv[1]) + L".error-" + std::to_wstring(error)).c_str());
            if (child.hProcess != nullptr || child.hThread != nullptr) return 80;
            return error == ERROR_ACCESS_DENIED && nativeFailedCleanly && NativeX64ChildAllowed(argv[1]) ? 77 : 78;
        }
        WaitForSingleObject(child.hProcess, 15000);
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        return 79; // Fault injection must prevent the child from starting.
    }
    return 0;
}
