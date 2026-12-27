//#pragma comment(linker, "/ENTRY:DllMain")
// Preserve standard RX code / R constants / RW data section protection.
//#pragma comment(linker, "/EXPORT:LeCreateProcess=_LeCreateProcess@44")

#include "ml.cpp"
#include "LoaderDll.h"

EXTC ULONG WINAPI LeGetCoreCapabilities()
{
    return 3; // bit 0: optional region patch; bit 1: fail-closed core initialization.
}

static NTSTATUS LeGetLebCopySize(PLEB leb, PULONG_PTR copySize)
{
    *copySize = 0;
    if (leb == nullptr) return STATUS_SUCCESS;
    const ULONG_PTR header = FIELD_OFFSET(LEB, RegistryReplacement);
    const ULONG_PTR maximum = 1024 * 1024;
    if (leb->NumberOfRegistryRedirectionEntries > (maximum - header) / sizeof(REGISTRY_REDIRECTION_ENTRY64))
        return STATUS_INVALID_PARAMETER;
    ULONG_PTR end = header + static_cast<ULONG_PTR>(leb->NumberOfRegistryRedirectionEntries) * sizeof(REGISTRY_REDIRECTION_ENTRY64);
    const ULONG_PTR entriesEnd = end;
    auto account = [&] (ULONG64 offset, ULONG64 bytes) -> BOOL {
        if (bytes == 0) return TRUE;
        if (offset < entriesEnd || offset > maximum || bytes > maximum - offset) return FALSE;
        end = ML_MAX(end, static_cast<ULONG_PTR>(offset + bytes));
        return TRUE;
    };
    for (ULONG_PTR index = 0; index < leb->NumberOfRegistryRedirectionEntries; ++index) {
        auto* pair = &leb->RegistryReplacement[index];
        const REGISTRY_ENTRY64* entries[] = { &pair->Original, &pair->Redirected };
        for (auto* entry : entries) {
            if (entry->SubKey.Length > entry->SubKey.MaximumLength || entry->ValueName.Length > entry->ValueName.MaximumLength ||
                (entry->SubKey.MaximumLength & 1) != 0 || (entry->ValueName.MaximumLength & 1) != 0 ||
                !account(entry->SubKey.Dummy, entry->SubKey.MaximumLength) ||
                !account(entry->ValueName.Dummy, entry->ValueName.MaximumLength) ||
                !account((ULONG64)entry->Data, entry->DataSize)) return STATUS_INVALID_PARAMETER;
        }
    }
    *copySize = end;
    return STATUS_SUCCESS;
}

EXTC
NTSTATUS
NTAPI
LeCreateProcess2(
	PLEB                    Leb,
	PCWSTR                  ApplicationName,
	PWSTR                   CommandLine,
	PCWSTR                  CurrentDirectory,
	ULONG                   CreationFlags,
	LPSTARTUPINFOW          StartupInfo,
	PML_PROCESS_INFORMATION ProcessInformation,
	LPSECURITY_ATTRIBUTES   ProcessAttributes,
	LPSECURITY_ATTRIBUTES   ThreadAttributes,
	PVOID                   Environment,
	HANDLE                  Token
	)
{
	ULONG_PTR               Length, LebCopySize;
	PWSTR                   DllFullPath;
	PLDR_MODULE             Module;
	NTSTATUS                Status;
	ML_PROCESS_INFORMATION  ProcessInfo;

	static WCHAR Dll[] = L"LocaleEmulator.dll";

	Module = FindLdrModuleByHandle(nullptr);

	Length = Module->FullDllName.Length - Module->BaseDllName.Length;
	if (Length + sizeof(Dll) > sizeof(((PLEPEB)0)->LeDllFullPath)) return STATUS_NAME_TOO_LONG;
	DllFullPath = (PWSTR)AllocStack(Length + sizeof(Dll));
	CopyMemory(DllFullPath, Module->FullDllName.Buffer, Length);
	CopyStruct(PtrAdd(DllFullPath, Length), Dll, sizeof(Dll));

	Status = LeGetLebCopySize(Leb, &LebCopySize);
	if (NT_FAILED(Status)) return Status;

	Status = CreateProcessWithDll(
		CPWD_BEFORE_KERNEL32,
		DllFullPath,
		ApplicationName,
		CommandLine,
		CurrentDirectory,
		CreationFlags | CREATE_SUSPENDED,
		StartupInfo,
		&ProcessInfo,
		ProcessAttributes,
		ThreadAttributes,
		Environment,
		Token
		);

	if (NT_FAILED(Status))
		return Status;

	PLEPEB LePeb;

	LePeb = nullptr;

	LOOP_ONCE
	{
		if (Leb == nullptr)
		break;

	ULONG_PTR   ExtraSize;

	ExtraSize = LebCopySize - FIELD_OFFSET(LEB, RegistryReplacement);

	LePeb = OpenOrCreateLePeb(ProcessInfo.dwProcessId, TRUE, ExtraSize);
	if (LePeb == nullptr)
	{
		Status = STATUS_NONE_MAPPED;
		break;
	}

	CopyMemory(&LePeb->Leb, Leb, LebCopySize);

	LePeb->LdrLoadDllAddress = GetCallDestination(ProcessInfo.FirstCallLdrLoadDll);
	LePeb->LdrLoadDllBackupSize = LDR_LOAD_DLL_BACKUP_SIZE;
	ReadMemory(ProcessInfo.hProcess, LePeb->LdrLoadDllAddress, LePeb->LdrLoadDllBackup, LDR_LOAD_DLL_BACKUP_SIZE);

	ULONG_PTR Length = (StrLengthW(DllFullPath) + 1) * sizeof(WCHAR);
	CopyMemory(LePeb->LeDllFullPath, DllFullPath, ML_MIN(Length, sizeof(LePeb->LeDllFullPath)));
	}

	CloseLePeb(LePeb);

	if (NT_SUCCESS(Status) && FLAG_OFF(CreationFlags, CREATE_SUSPENDED))
		Status = NtResumeProcess(ProcessInfo.hProcess);

	if (NT_FAILED(Status))
	{
		NtTerminateProcess(ProcessInfo.hProcess, Status);
		NtClose(ProcessInfo.hProcess);
		NtClose(ProcessInfo.hThread);
	}
	else if (ProcessInformation != nullptr)
	{
		*ProcessInformation = ProcessInfo;
	}
	else
	{
		NtClose(ProcessInfo.hProcess);
		NtClose(ProcessInfo.hThread);
	}

	return Status;
}

EXTC
NTSTATUS
NTAPI
LeCreateProcess(
	PLEB                    Leb,
	PCWSTR                  ApplicationName,
	PWSTR                   CommandLine,
	PCWSTR                  CurrentDirectory,
	ULONG                   CreationFlags,
	LPSTARTUPINFOW          StartupInfo,
	PML_PROCESS_INFORMATION ProcessInformation,
	LPSECURITY_ATTRIBUTES   ProcessAttributes,
	LPSECURITY_ATTRIBUTES   ThreadAttributes,
	PVOID                   Environment,
	HANDLE                  Token
	)
{
	NTSTATUS                Status;
	PVOID                   LeDllHandle;
	ULONG_PTR               Length, LebCopySize;
	PWSTR                   DllFullPath;
	PLDR_MODULE             Module;
	PLEPEB                  LePeb;

	static WCHAR Dll[] = L"LocaleEmulator.dll";

	Module = FindLdrModuleByHandle(nullptr);

	Length = Module->FullDllName.Length - Module->BaseDllName.Length;
	if (Length + sizeof(Dll) > sizeof(((PLEPEB)0)->LeDllFullPath)) return STATUS_NAME_TOO_LONG;
	DllFullPath = (PWSTR)AllocStack(Length + sizeof(Dll));
	CopyMemory(DllFullPath, Module->FullDllName.Buffer, Length);
	CopyStruct(PtrAdd(DllFullPath, Length), Dll, sizeof(Dll));

	Status = LeGetLebCopySize(Leb, &LebCopySize);
	if (NT_FAILED(Status)) return Status;

	LePeb = nullptr;

	LOOP_ONCE
	{
		if (Leb == nullptr)
		break;

	ULONG_PTR   ExtraSize;

	ExtraSize = LebCopySize - FIELD_OFFSET(LEB, RegistryReplacement);

	LePeb = OpenOrCreateLePeb((ULONG_PTR)CurrentTeb()->ClientId.UniqueProcess, TRUE, ExtraSize);
	if (LePeb == nullptr)
	{
		Status = STATUS_NONE_MAPPED;
		break;
	}

	CopyMemory(&LePeb->Leb, Leb, LebCopySize);

	LePeb->LdrLoadDllAddress = LookupExportTable(GetNtdllHandle(), NTDLL_LdrLoadDll);
	LePeb->LdrLoadDllBackupSize = LDR_LOAD_DLL_BACKUP_SIZE;
	CopyMemory(LePeb->LdrLoadDllBackup, LePeb->LdrLoadDllAddress, LDR_LOAD_DLL_BACKUP_SIZE);

	ULONG_PTR Length = (StrLengthW(DllFullPath) + 1) * sizeof(WCHAR);
	CopyMemory(LePeb->LeDllFullPath, DllFullPath, ML_MIN(Length, sizeof(LePeb->LeDllFullPath)));

  Length = Module->FullDllName.Length + sizeof(WCHAR) - Module->BaseDllName.Length;

  Length = ML_MIN(Length, sizeof(LePeb->LeDllFullPath));
  CopyMemory(LePeb->LeDllDirPath, Module->FullDllName.Buffer, Length);
  LePeb->LeDllDirPath[Length / sizeof(WCHAR) - 1] = 0;
	}

	UNICODE_STRING DllFullPathString;
	TEB_ACTIVE_FRAME frame(LE_LOADER_PROCESS);

	frame.Data = (ULONG_PTR)LePeb;
	frame.Push();

	RtlInitUnicodeString(&DllFullPathString, DllFullPath);

	Status = LdrLoadDll(nullptr, nullptr, &DllFullPathString, &LeDllHandle);
	CloseLePeb(LePeb);

	FAIL_RETURN(Status);

	Status = Ps::CreateProcess(
		ApplicationName,
		CommandLine,
		CurrentDirectory,
		CreationFlags,
		StartupInfo,
		ProcessInformation,
		ProcessAttributes,
		ThreadAttributes,
		Environment,
		Token
		);

	return Status;
}
