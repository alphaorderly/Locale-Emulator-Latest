#include "ml.h"
#include <delayimp.h>
extern "C" __declspec(dllimport) __declspec(noreturn) VOID NTAPI RtlRaiseStatus(NTSTATUS status);

// The standard delay helper imports kernel32 itself. This core is injected
// before kernel32 initialization, so resolve only through the native loader.
extern "C" FARPROC WINAPI __delayLoadHelper2(PCImgDelayDescr descriptor, FARPROC* slot)
{
    auto* base = reinterpret_cast<BYTE*>(&__ImageBase);
    if (descriptor->grAttrs != dlattrRva)
        RtlRaiseStatus(STATUS_INVALID_IMAGE_FORMAT);
    auto* moduleSlot = reinterpret_cast<PVOID*>(base + descriptor->rvaHmod);
    PVOID module = *moduleSlot;
    if (module == nullptr) {
        WCHAR path[MAX_PATH];
        ULONG length = Nt_GetSystemDirectory(path, countof(path));
        PCSTR file = reinterpret_cast<PCSTR>(base + descriptor->rvaDLLName);
        if (length == 0 || length + 2 >= countof(path))
            RtlRaiseStatus(STATUS_DLL_NOT_FOUND);
        if (path[length - 1] != L'\\') path[length++] = L'\\';
        while (*file != 0 && length + 1 < countof(path))
            path[length++] = static_cast<UCHAR>(*file++);
        if (*file != 0) RtlRaiseStatus(STATUS_NAME_TOO_LONG);
        path[length] = 0;
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, path);
        NTSTATUS status = LdrLoadDll(nullptr, nullptr, &name, &module);
        if (!NT_SUCCESS(status)) RtlRaiseStatus(status);
        PVOID existing = InterlockedCompareExchangePointer(moduleSlot, module, nullptr);
        if (existing != nullptr) {
            LdrUnloadDll(module);
            module = existing;
        }
    }
    auto* iat = reinterpret_cast<FARPROC*>(base + descriptor->rvaIAT);
    auto* names = reinterpret_cast<PIMAGE_THUNK_DATA>(base + descriptor->rvaINT);
    const ULONG_PTR index = slot - iat;
    PVOID routine = nullptr;
    NTSTATUS status;
    if (IMAGE_SNAP_BY_ORDINAL(names[index].u1.Ordinal)) {
        status = LdrGetProcedureAddress(module, nullptr, IMAGE_ORDINAL(names[index].u1.Ordinal), &routine);
    } else {
        auto* import = reinterpret_cast<PIMAGE_IMPORT_BY_NAME>(base + names[index].u1.AddressOfData);
        ANSI_STRING name;
        RtlInitAnsiString(&name, reinterpret_cast<PCSTR>(import->Name));
        status = LdrGetProcedureAddress(module, &name, 0, &routine);
    }
    if (!NT_SUCCESS(status) || routine == nullptr) RtlRaiseStatus(status);
    InterlockedExchangePointer(reinterpret_cast<PVOID*>(slot), routine);
    return reinterpret_cast<FARPROC>(routine);
}

template<class T> T KernelRoutine(PCSTR name)
{
    PVOID module = GetKernel32Handle();
    if (module == nullptr) RtlRaiseStatus(STATUS_DLL_NOT_FOUND);
    PVOID routine = nullptr;
    ANSI_STRING ansi;
    RtlInitAnsiString(&ansi, name);
    NTSTATUS status = LdrGetProcedureAddress(module, &ansi, 0, &routine);
    if (!NT_SUCCESS(status) || routine == nullptr) RtlRaiseStatus(status);
    return reinterpret_cast<T>(routine);
}

extern "C" HGLOBAL WINAPI LeGlobalAlloc(UINT flags, SIZE_T bytes) { return KernelRoutine<decltype(&GlobalAlloc)>("GlobalAlloc")(flags, bytes); }
extern "C" HGLOBAL WINAPI LeGlobalFree(HGLOBAL memory) { return KernelRoutine<decltype(&GlobalFree)>("GlobalFree")(memory); }
extern "C" LPVOID WINAPI LeGlobalLock(HGLOBAL memory) { return KernelRoutine<decltype(&GlobalLock)>("GlobalLock")(memory); }
extern "C" BOOL WINAPI LeGlobalUnlock(HGLOBAL memory) { return KernelRoutine<decltype(&GlobalUnlock)>("GlobalUnlock")(memory); }
extern "C" UINT WINAPI LeGlobalFlags(HGLOBAL memory) { return KernelRoutine<decltype(&GlobalFlags)>("GlobalFlags")(memory); }
extern "C" SIZE_T WINAPI LeVirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION information, SIZE_T bytes)
{
    SIZE_T returned = 0;
    NTSTATUS status = NtQueryVirtualMemory(CurrentProcess, const_cast<PVOID>(address), MemoryBasicInformation, information, bytes, &returned);
    return NT_SUCCESS(status) ? returned : 0;
}

extern "C" {
decltype(&GlobalAlloc) LeImportGlobalAlloc = LeGlobalAlloc;
decltype(&GlobalFree) LeImportGlobalFree = LeGlobalFree;
decltype(&GlobalLock) LeImportGlobalLock = LeGlobalLock;
decltype(&GlobalUnlock) LeImportGlobalUnlock = LeGlobalUnlock;
decltype(&GlobalFlags) LeImportGlobalFlags = LeGlobalFlags;
decltype(&VirtualQuery) LeImportVirtualQuery = LeVirtualQuery;
}
#pragma comment(linker, "/alternatename:__imp__GlobalAlloc@8=_LeImportGlobalAlloc")
#pragma comment(linker, "/alternatename:__imp__GlobalFree@4=_LeImportGlobalFree")
#pragma comment(linker, "/alternatename:__imp__GlobalLock@4=_LeImportGlobalLock")
#pragma comment(linker, "/alternatename:__imp__GlobalUnlock@4=_LeImportGlobalUnlock")
#pragma comment(linker, "/alternatename:__imp__GlobalFlags@4=_LeImportGlobalFlags")
#pragma comment(linker, "/alternatename:__imp__VirtualQuery@12=_LeImportVirtualQuery")
#pragma comment(linker, "/include:_LeImportVirtualQuery")

#define LE_KERNEL_WRAPPER(result, name, bytes, parameters, arguments) \
    extern "C" result WINAPI Le##name parameters { return KernelRoutine<decltype(&::name)>(#name) arguments; } \
    extern "C" { decltype(&::name) LeImport##name = Le##name; } \
    __pragma(comment(linker, "/alternatename:__imp__" #name "@" #bytes "=_LeImport" #name))

LE_KERNEL_WRAPPER(BOOL, AllocConsole, 0, (), ())
LE_KERNEL_WRAPPER(BOOL, GetConsoleScreenBufferInfo, 8, (HANDLE handle, PCONSOLE_SCREEN_BUFFER_INFO info), (handle, info))
LE_KERNEL_WRAPPER(BOOL, WriteConsoleA, 20, (HANDLE h, const VOID* b, DWORD n, LPDWORD out, LPVOID reserved), (h,b,n,out,reserved))
LE_KERNEL_WRAPPER(BOOL, WriteConsoleW, 20, (HANDLE h, const VOID* b, DWORD n, LPDWORD out, LPVOID reserved), (h,b,n,out,reserved))
LE_KERNEL_WRAPPER(BOOL, FillConsoleOutputCharacterW, 20, (HANDLE h, WCHAR c, DWORD n, COORD at, LPDWORD out), (h,c,n,at,out))
LE_KERNEL_WRAPPER(BOOL, ReadConsoleInputW, 16, (HANDLE h, PINPUT_RECORD b, DWORD n, LPDWORD out), (h,b,n,out))
LE_KERNEL_WRAPPER(BOOL, SetConsoleCursorPosition, 8, (HANDLE h, COORD at), (h,at))
LE_KERNEL_WRAPPER(DWORD, GetModuleFileNameW, 12, (HMODULE h, LPWSTR b, DWORD n), (h,b,n))
LE_KERNEL_WRAPPER(BOOL, CreateProcessInternalW, 48, (HANDLE t, LPCWSTR a, LPWSTR c, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env, LPCWSTR cwd, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi, PHANDLE newToken), (t,a,c,pa,ta,inherit,flags,env,cwd,si,pi,newToken))
LE_KERNEL_WRAPPER(HANDLE, CreateFileW, 28, (LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD create, DWORD flags, HANDLE templ), (path,access,share,sa,create,flags,templ))
LE_KERNEL_WRAPPER(DWORD, GetFileAttributesW, 4, (LPCWSTR path), (path))
LE_KERNEL_WRAPPER(int, MultiByteToWideChar, 24, (UINT cp, DWORD flags, LPCCH src, int ns, LPWSTR dest, int nd), (cp,flags,src,ns,dest,nd))
LE_KERNEL_WRAPPER(int, WideCharToMultiByte, 32, (UINT cp, DWORD flags, LPCWCH src, int ns, LPSTR dest, int nd, LPCCH def, LPBOOL used), (cp,flags,src,ns,dest,nd,def,used))
LE_KERNEL_WRAPPER(BOOL, CloseHandle, 4, (HANDLE handle), (handle))
LE_KERNEL_WRAPPER(BOOL, IsProcessorFeaturePresent, 4, (DWORD feature), (feature))

extern "C" DWORD WINAPI LeGetLastError() { return RtlGetLastWin32Error(); }
extern "C" { decltype(&GetLastError) LeImportGetLastError = LeGetLastError; }
#pragma comment(linker, "/alternatename:__imp__GetLastError@0=_LeImportGetLastError")

LE_KERNEL_WRAPPER(HMODULE, GetModuleHandleW, 4, (LPCWSTR name), (name))
LE_KERNEL_WRAPPER(BOOL, GetModuleHandleExW, 12, (DWORD flags, LPCWSTR nameOrAddress, HMODULE* module), (flags,nameOrAddress,module))
LE_KERNEL_WRAPPER(FARPROC, GetProcAddress, 8, (HMODULE module, LPCSTR name), (module,name))
LE_KERNEL_WRAPPER(LPVOID, VirtualAlloc, 16, (LPVOID address, SIZE_T bytes, DWORD flags, DWORD protect), (address,bytes,flags,protect))
LE_KERNEL_WRAPPER(BOOL, VirtualFree, 12, (LPVOID address, SIZE_T bytes, DWORD flags), (address,bytes,flags))
LE_KERNEL_WRAPPER(BOOL, VirtualProtect, 16, (LPVOID address, SIZE_T bytes, DWORD protect, PDWORD old), (address,bytes,protect,old))
LE_KERNEL_WRAPPER(BOOL, FlushInstructionCache, 12, (HANDLE process, LPCVOID address, SIZE_T bytes), (process,address,bytes))
extern "C" HANDLE WINAPI LeGetCurrentProcess() { return CurrentProcess; }
extern "C" VOID WINAPI LeSetLastError(DWORD error) { RtlSetLastWin32Error(error); }
extern "C" {
decltype(&GetCurrentProcess) LeImportGetCurrentProcess = LeGetCurrentProcess;
decltype(&SetLastError) LeImportSetLastError = LeSetLastError;
}
#pragma comment(linker, "/alternatename:__imp__GetCurrentProcess@0=_LeImportGetCurrentProcess")
#pragma comment(linker, "/alternatename:__imp__SetLastError@4=_LeImportSetLastError")
