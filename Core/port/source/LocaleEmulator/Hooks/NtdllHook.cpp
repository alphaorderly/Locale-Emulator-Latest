#include "stdafx.h"
#include "NativeSecurity.h"


typedef struct
{
    USHORT  Size;
    USHORT  Unknown;
    WCHAR   Version16Name[1];

} IMAGE_VERSION_INFO_DATA_ENTRY, *PIMAGE_VERSION_INFO_DATA_ENTRY;

PVOID SearchLdrInitNtContinue()
{
    return WalkOpCodeT(LdrInitializeThunk, 0x5B,
                WalkOpCodeM(Buffer, OpLength, Ret)
                {
                    if (Buffer[0] == CALL && (PVOID)GetCallDestination(Buffer) == NtContinue)
                    {
                        Ret = Buffer;
                        return STATUS_SUCCESS;
                    }

                    return STATUS_NOT_FOUND;
                }
            );
}

NTSTATUS ReplaceMUIVersionLocaleInfo(PVOID& VersionData, ULONG& VersionSize)
{
    PVOID       TlbBuffer;
    PBYTE       Buffer;
    LONG_PTR    Size;
    PUSHORT     LangID, CharsetID;
    PIMAGE_VERSION_INFO_DATA_ENTRY Entry;

    static WCHAR VarFileInfo[] = L"VarFileInfo";
    static WCHAR Translation[] = L"Translation";

    TlbBuffer = (PBYTE)THREAD_LOCAL_BUFFER::GetTlb(TRUE)->GetBuffer();
    if (TlbBuffer == nullptr)
        return STATUS_NO_MEMORY;

    CopyMemory(TlbBuffer, VersionData, VersionSize);

    Entry = (PIMAGE_VERSION_INFO_DATA_ENTRY)TlbBuffer;
    Size = Entry->Size;

    if (Size < 8 || Size > 0x8000)
        return STATUS_DATA_NOT_ACCEPTED;

    // ansi version
    if (Entry->Version16Name[0] == TAG2('VS'))
        return STATUS_DATA_NOT_ACCEPTED;

    Buffer = (PBYTE)KMP(Entry, Size, VarFileInfo, sizeof(VarFileInfo));
    if (Buffer == nullptr)
        return STATUS_RESOURCE_DATA_NOT_FOUND;

    Size = Entry->Size - PtrOffset(Buffer, Entry) - sizeof(VarFileInfo);
    if (Size <= 0)
        return STATUS_RESOURCE_DATA_NOT_FOUND;

    Buffer += sizeof(VarFileInfo);

    Buffer = (PBYTE)KMP(Buffer, Size, Translation, sizeof(Translation));
    if (Buffer == nullptr)
        return STATUS_RESOURCE_DATA_NOT_FOUND;

    Size = Entry->Size - PtrOffset(Buffer, Entry) - sizeof(Translation);
    if (Size <= 0)
        return STATUS_RESOURCE_DATA_NOT_FOUND;

    Entry = (PIMAGE_VERSION_INFO_DATA_ENTRY)PtrSub(Buffer, 6);

    LangID = (PUSHORT)PtrAdd(Entry, ROUND_DOWN(CONST_STRSIZE(Translation) + 11, 4));
    CharsetID = LangID + 1;

    *LangID = LeGetGlobalData()->GetLeb()->LocaleID;

    VersionData = TlbBuffer;

    return STATUS_SUCCESS;
}

NTSTATUS QueryRegKeyFullPath(HANDLE Key, PUNICODE_STRING KeyFullPath)
{
    NTSTATUS                    Status;
    PKEY_NAME_INFORMATION       KeyFullName;
    ULONG_PTR                   MaxLength;
    ULONG                       ReturnedLength;

    KeyFullName = nullptr;
    MaxLength   = 0;

    LOOP_FOREVER
    {
        Status = NtQueryKey(Key, KeyNameInformation, KeyFullName, MaxLength, &ReturnedLength);
        if (Status != STATUS_BUFFER_TOO_SMALL)
            break;

        KeyFullName = (PKEY_NAME_INFORMATION)ReAllocateMemoryP(KeyFullName, ReturnedLength + sizeof(WCHAR));
        if (KeyFullName == nullptr)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }

        MaxLength = ReturnedLength;
    }

    if (NT_SUCCESS(Status))
    {
        PtrAdd(KeyFullName->Name, KeyFullName->NameLength)[0] = 0;
        Status = RtlCreateUnicodeString(KeyFullPath, KeyFullName->Name) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }

    FreeMemoryP(KeyFullName);
    return Status;
}

NoInline PVOID FASTCALL LoadSelfAsFirstDll(PVOID ReturnAddress)
{
    PVOID   BaseToFree;
    PLEPEB  LePeb;

    BaseToFree = nullptr;

    LOOP_ONCE
    {
        PVOID DllHandle;

        LePeb = OpenOrCreateLePeb();
        if (LePeb == nullptr)
            LeFailCoreInitialization(STATUS_NO_MEMORY);


        NTSTATUS Status = WriteProtectMemory(CurrentProcess, LePeb->LdrLoadDllAddress, LePeb->LdrLoadDllBackup, LePeb->LdrLoadDllBackupSize);
        if (NT_FAILED(Status)) LeFailCoreInitialization(Status);

        Status = LeInitializeCore(&__ImageBase);
        if (NT_FAILED(Status)) LeFailCoreInitialization(Status);

        // UNICODE_STRING DllPath;

        // RtlInitUnicodeString(&DllPath, LePeb->LeDllFullPath);

        // if (NT_FAILED(LdrLoadDll(nullptr, nullptr, &DllPath, &DllHandle)))
        // {
            // CloseLePeb(LePeb);
            // break;
        // }

        // *(PULONG_PTR)_AddressOfReturnAddress() += PtrOffset(DllHandle, &__ImageBase);

        CloseLePeb(LePeb);

        // BaseToFree = &__ImageBase;
    }

    return BaseToFree;
}

NTSTATUS
NTAPI
LoadFirstDll(
    PWCHAR              PathToFile OPTIONAL,
    PULONG              DllCharacteristics OPTIONAL,
    PCUNICODE_STRING    ModuleFileName,
    PVOID*              DllHandle
)
{
    LeInitializeSecurityCookie();
    PVOID BaseToFree;

    // ExceptionBox(L"inject");

    BaseToFree = LoadSelfAsFirstDll(_ReturnAddress());
    // if (BaseToFree != nullptr)
        // Mm::FreeVirtualMemory(BaseToFree);

    return LdrLoadDll(PathToFile, DllCharacteristics, ModuleFileName, DllHandle);
}

NTSTATUS
HPCALL
LeNtQuerySystemInformation(
    HPARGS
    SYSTEM_INFORMATION_CLASS    SystemInformationClass,
    PVOID                       SystemInformation,
    ULONG_PTR                   SystemInformationLength,
    PULONG                      ReturnLength OPTIONAL
)
{
    NTSTATUS Status = 0;
    PLeGlobalData GlobalData = (PLeGlobalData)HpGetFilterContext();

    switch (SystemInformationClass)
    {
        case SystemCurrentTimeZoneInformation:
            if (SystemInformation == nullptr)
                break;

            if (SystemInformationLength < sizeof(GlobalData->GetLeb()->Timezone))
                break;

            *((PRTL_TIME_ZONE_INFORMATION)SystemInformation) = GlobalData->GetLeb()->Timezone;

            if (ReturnLength != nullptr)
                *ReturnLength = sizeof(GlobalData->GetLeb()->Timezone);

            HpSetFilterAction(BlockSystemCall);

            return STATUS_SUCCESS;
    }

    return Status;
}

NTSTATUS
HPCALL
LeNtQueryInformationThread(
    HPARGS
    HANDLE          ThreadHandle,
    THREADINFOCLASS ThreadInformationClass,
    PVOID           ThreadInformation,
    ULONG           ThreadInformationLength,
    PULONG          ReturnLength
)
{
    NTSTATUS Status;

    switch (ThreadInformationClass)
    {
        case ThreadTimes:
            break;

        default:
            return 0;
    }

    HpSetFilterAction(BlockSystemCall);

    Status = HpCallSysCall(NtQueryInformationThread, ThreadHandle, ThreadInformationClass, ThreadInformation, ThreadInformationLength, ReturnLength);
    FAIL_RETURN(Status);

    PKERNEL_USER_TIMES Times;

    Times = (PKERNEL_USER_TIMES)ThreadInformation;

    //Times->CreateTime.QuadPart = 0;
    Times->KernelTime.QuadPart = 0x26161;
    Times->UserTime.QuadPart = 0x26161;

    AllocConsole();
    PrintConsoleW(L"%I64X, %I64X\n", Times->KernelTime, Times->UserTime);

    return Status;
}

static NTSTATUS ProtectShadowImage(HANDLE process, PVOID shadow, PVOID localImage)
{
    auto* nt = RtlImageNtHeader(localImage);
    if (nt == nullptr) return STATUS_INVALID_IMAGE_FORMAT;
    PVOID address = shadow;
    SIZE_T size = nt->OptionalHeader.SizeOfImage;
    ULONG oldProtection;
    NTSTATUS status = NtProtectVirtualMemory(process, &address, &size, PAGE_NOACCESS, &oldProtection);
    FAIL_RETURN(status);
    address = shadow;
    size = nt->OptionalHeader.SizeOfHeaders;
    status = NtProtectVirtualMemory(process, &address, &size, PAGE_READONLY, &oldProtection);
    FAIL_RETURN(status);
    auto* section = IMAGE_FIRST_SECTION(nt);
    for (USHORT index = 0; index < nt->FileHeader.NumberOfSections; ++index, ++section) {
        size = ML_MAX(section->Misc.VirtualSize, section->SizeOfRawData);
        if (size == 0) continue;
        if (section->VirtualAddress > nt->OptionalHeader.SizeOfImage || size > nt->OptionalHeader.SizeOfImage - section->VirtualAddress)
            return STATUS_INVALID_IMAGE_FORMAT;
        const ULONG flags = section->Characteristics;
        const BOOL executable = (flags & IMAGE_SCN_MEM_EXECUTE) != 0;
        const BOOL writable = (flags & IMAGE_SCN_MEM_WRITE) != 0;
        const BOOL readable = (flags & IMAGE_SCN_MEM_READ) != 0;
        // The port's linker emits no permanent writable/executable sections.
        if (executable && writable) return STATUS_INVALID_IMAGE_FORMAT;
        const ULONG protect = executable ? (readable ? PAGE_EXECUTE_READ : PAGE_EXECUTE) :
            (writable ? PAGE_READWRITE : (readable ? PAGE_READONLY : PAGE_NOACCESS));
        address = PtrAdd(shadow, section->VirtualAddress);
        status = NtProtectVirtualMemory(process, &address, &size, protect, &oldProtection);
        FAIL_RETURN(status);
    }
    return NtFlushInstructionCache(process, shadow, nt->OptionalHeader.SizeOfImage);
}

NTSTATUS LeGlobalData::InjectSelfToChildProcess(HANDLE Process, PCLIENT_ID Cid)
{
    NTSTATUS    Status;
    PVOID       SelfShadow, LocalSelfShadow, ShadowLoadFirstDll;
    ULONG_PTR   SizeOfImage, ExtraSize;
    LONG        Offset;
    PLEPEB      TargetLePeb, LePeb;
    HANDLE      Section;
    BYTE        Backup[LDR_LOAD_DLL_BACKUP_SIZE];

    // Process = CurrentProcess;

    if (this->Wow64 && !Ps::IsWow64Process(Process))
        return STATUS_NOT_SUPPORTED;

    if (LeCoreTestFailure(7)) return STATUS_ACCESS_DENIED;

    LePeb = GetLePeb();

    SizeOfImage = ImageGetSizeOfImage(&__ImageBase);

    SelfShadow = nullptr;
    Status = AllocVirtualMemoryEx(Process, &SelfShadow, SizeOfImage);
    WriteLog(L"AllocVirtualMemoryEx: %p", Status);
    if (NT_FAILED(Status))
        return Status;

    Status = LoadPeImage(LePeb->LeDllFullPath, &LocalSelfShadow, nullptr, 0);
    WriteLog(L"LocalSelfShadow: %p", Status);
    if (NT_FAILED(Status))
        return Status;

    RelocPeImage(LocalSelfShadow, LocalSelfShadow, nullptr, SelfShadow);

    Status = WriteMemory(Process, SelfShadow, LocalSelfShadow, SizeOfImage);
    if (NT_SUCCESS(Status)) Status = ProtectShadowImage(Process, SelfShadow, LocalSelfShadow);
    UnloadPeImage(LocalSelfShadow);

    WriteLog(L"WriteMemory: %p", Status);

    if (NT_FAILED(Status))
    {
        Mm::FreeVirtualMemory(SelfShadow, Process);
        return Status;
    }

    PVOID ooxxAddress = LePeb->LdrLoadDllAddress;
    BYTE ooxxBuffer[16];

    Status = ReadMemory(Process, ooxxAddress, Backup, LDR_LOAD_DLL_BACKUP_SIZE);
    WriteLog(L"ReadMemory: %p", Status);
    WriteLog(L"ooxxAddress: %p", ooxxAddress);
    if (NT_FAILED(Status))
    {
        Mm::FreeVirtualMemory(SelfShadow, Process);
        return Status;
    }

    ShadowLoadFirstDll = PtrAdd(LoadFirstDll, PtrOffset(SelfShadow, &__ImageBase));
    Offset = PtrOffset(ShadowLoadFirstDll, PtrAdd(ooxxAddress, 5));

    ooxxBuffer[0] = JUMP;
    *(PULONG)&ooxxBuffer[1] = Offset;

    Status = WriteProtectMemory(Process, ooxxAddress, ooxxBuffer, 5);
    WriteLog(L"WriteProtectMemory: %p", Status);
    if (NT_FAILED(Status))
    {
        Mm::FreeVirtualMemory(SelfShadow, Process);
        return Status;
    }

    ExtraSize = this->RegistryRedirectionEntry.GetSize() * sizeof(TargetLePeb->Leb.RegistryReplacement[0]);
    if (ExtraSize != 0)
    {
        PREGISTRY_REDIRECTION_ENTRY Entry;
        FOR_EACH_VEC(Entry, this->RegistryRedirectionEntry)
        {
            ExtraSize += Entry->Original.DataSize + Entry->Redirected.DataSize;
            ExtraSize += 2 * sizeof(WCHAR) + Entry->Original.SubKey.GetSize()    + Entry->Redirected.SubKey.GetSize();
            ExtraSize += 2 * sizeof(WCHAR) + Entry->Original.ValueName.GetSize() + Entry->Redirected.ValueName.GetSize();
        }
    }

    TargetLePeb = OpenOrCreateLePeb((ULONG_PTR)Cid->UniqueProcess, TRUE, ExtraSize);
    if (TargetLePeb == nullptr)
        return STATUS_UNSUCCESSFUL;

    Section = TargetLePeb->Section;
    *TargetLePeb = *LePeb;
    TargetLePeb->Section = Section;
    CopyStruct(TargetLePeb->LdrLoadDllBackup, Backup, LDR_LOAD_DLL_BACKUP_SIZE);
    TargetLePeb->LdrLoadDllBackupSize = LDR_LOAD_DLL_BACKUP_SIZE;

    if (ExtraSize != 0)
    {
        ULONG_PTR                       Length;
        PBYTE                           Buffer;
        PREGISTRY_REDIRECTION_ENTRY     Entry;
        PREGISTRY_REDIRECTION_ENTRY64   Entry64;

        TargetLePeb->Leb.NumberOfRegistryRedirectionEntries = this->RegistryRedirectionEntry.GetSize();
        Entry64 = &TargetLePeb->Leb.RegistryReplacement[0];
        Buffer = (PBYTE)(Entry64 + TargetLePeb->Leb.NumberOfRegistryRedirectionEntries);

        auto StringToUnicode64 = [&] (UNICODE_STRING64& ustr64, ml::String& str)
        {
            ULONG_PTR Length;

            Length = (USHORT)str.GetSize();

            ustr64.Length         = (USHORT)Length;
            ustr64.MaximumLength  = (USHORT)Length;
            ustr64.Dummy          = PtrOffset(Buffer, &TargetLePeb->Leb);

            CopyMemory(Buffer, (PWSTR)str, Length);
            Buffer += Length;
            *Buffer++ = 0;
            *Buffer++ = 0;
        };

        FOR_EACH_VEC(Entry, this->RegistryRedirectionEntry)
        {
            Entry64->Original.Root      = (ULONG64)Entry->Original.Root;
            Entry64->Original.DataType  = Entry->Original.DataType;
            Entry64->Original.Data      = nullptr;
            Entry64->Original.DataSize  = 0;

            StringToUnicode64(Entry64->Original.SubKey, Entry->Original.SubKey);
            StringToUnicode64(Entry64->Original.ValueName, Entry->Original.ValueName);

            Entry64->Redirected.Root      = (ULONG64)Entry->Redirected.Root;
            Entry64->Redirected.DataType  = Entry->Redirected.DataType;
            Entry64->Redirected.Data      = nullptr;
            Entry64->Redirected.DataSize  = 0;

            StringToUnicode64(Entry64->Redirected.SubKey, Entry->Redirected.SubKey);
            StringToUnicode64(Entry64->Redirected.ValueName, Entry->Redirected.ValueName);

            if (Entry->Redirected.Data != nullptr && Entry->Redirected.DataSize != 0)
            {
                Length = Entry->Redirected.DataSize;
                Entry64->Redirected.Data = (PVOID)PtrOffset(Buffer, &TargetLePeb->Leb);
                Entry64->Redirected.DataSize = Length;
                CopyMemory(Buffer, Entry->Redirected.Data, Length);
                Buffer += Length;
            }

            ++Entry64;
        }
    }

    CloseLePeb(TargetLePeb);

    return STATUS_SUCCESS;
}

NTSTATUS
HPCALL
LeNtCreateUserProcess(
    HPARGS
    PHANDLE                         ProcessHandle,
    PHANDLE                         ThreadHandle,
    ACCESS_MASK                     ProcessDesiredAccess,
    ACCESS_MASK                     ThreadDesiredAccess,
    POBJECT_ATTRIBUTES              ProcessObjectAttributes,
    POBJECT_ATTRIBUTES              ThreadObjectAttributes,
    ULONG                           ProcessFlags,
    ULONG                           ThreadFlags,
    PRTL_USER_PROCESS_PARAMETERS    ProcessParameters,
    PPS_CREATE_INFO                 CreateInfo,
    PPS_ATTRIBUTE_LIST              AttributeList
)
{
    NTSTATUS            Status, Status2;
    PLeGlobalData       GlobalData;
    PPS_ATTRIBUTE_LIST  LocalAttributeList;
    PPS_ATTRIBUTE       Attribute;
    CLIENT_ID           LocalCid, *Cid;
    ULONG_PTR           ReturnLength;
    LONG                Offset;
    PVOID               SelfShadow;

    HpSetFilterAction(BlockSystemCall);

    WriteLog(L"create proc");

    LocalAttributeList = nullptr;
    Attribute = nullptr;
    Cid = nullptr;

    if (AttributeList != nullptr)
    {
        ULONG_PTR Count;

        Attribute = AttributeList->Attributes;
        Count = (PPS_ATTRIBUTE)PtrAdd(AttributeList, AttributeList->TotalLength) - Attribute;
        FOR_EACH(Attribute, AttributeList->Attributes, Count)
        {
            if (Attribute->AttributeNumber != PsAttributeClientId)
                continue;

//            if (Attribute->AttributeFlags != PS_ATTRIBUTE_FLAG_THREAD)
//                break;

            Cid = (PCLIENT_ID)Attribute->ValuePtr;
            break;
        }
    }

    if (Cid == nullptr)
    {
        ULONG_PTR ListLength;

        ListLength = (AttributeList != nullptr ? AttributeList->TotalLength : sizeof(AttributeList->TotalLength)) + sizeof(*Attribute);
        LocalAttributeList = (PPS_ATTRIBUTE_LIST)AllocStack(ListLength);

        if (AttributeList != nullptr)
            CopyMemory(LocalAttributeList, AttributeList, AttributeList->TotalLength);

        LocalAttributeList->TotalLength = ListLength;
        Attribute = (PPS_ATTRIBUTE)PtrAdd(LocalAttributeList, LocalAttributeList->TotalLength) - 1;

        Attribute->AttributeNumber  = PsAttributeClientId;
        Attribute->AttributeFlags   = PS_ATTRIBUTE_FLAG_THREAD;
        Attribute->ValuePtr         = &LocalCid;
        Attribute->Size             = sizeof(LocalCid);
        Attribute->ReturnLength     = &ReturnLength;

        Cid = &LocalCid;

        AttributeList = LocalAttributeList;
    }

    Status = HpCallSysCall(
                NtCreateUserProcess,
                ProcessHandle,
                ThreadHandle,
                ProcessDesiredAccess | PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_INFORMATION |
                    PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE,
                ThreadDesiredAccess | THREAD_SUSPEND_RESUME,
                ProcessObjectAttributes,
                ThreadObjectAttributes,
                ProcessFlags,
                ThreadFlags | THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
                ProcessParameters,
                CreateInfo,
                AttributeList
            );

    WriteLog(L"create proc %p", Status);

    if (NT_FAILED(Status))
        return Status;

    GlobalData = (PLeGlobalData)HpGetFilterContext();

    BOOL SkipNativeChild = FALSE;
    Status2 = STATUS_SUCCESS;
    if (Ps::IsWow64Process())
    {
        ULONG_PTR Wow64Peb = 0;
        Status2 = NtQueryInformationProcess(*ProcessHandle, ProcessWow64Information, &Wow64Peb, sizeof(Wow64Peb), nullptr);
        // A successful query is required before treating a native x64 child as
        // outside scope. Access/query failures must not masquerade as x64.
        SkipNativeChild = NT_SUCCESS(Status2) && Wow64Peb == 0;
    }
    if (NT_SUCCESS(Status2) && !SkipNativeChild)
        Status2 = GlobalData->InjectSelfToChildProcess(*ProcessHandle, Cid);
    HANDLE CallerProcess = nullptr, CallerThread = nullptr;
    if (NT_SUCCESS(Status2))
    {
        Status2 = NtDuplicateObject(CurrentProcess, *ProcessHandle, CurrentProcess, &CallerProcess,
            ProcessDesiredAccess, ProcessObjectAttributes == nullptr ? 0 : ProcessObjectAttributes->Attributes & OBJ_INHERIT,
            (ProcessDesiredAccess & MAXIMUM_ALLOWED) != 0 ? DUPLICATE_SAME_ACCESS : 0);
        if (NT_SUCCESS(Status2))
            Status2 = NtDuplicateObject(CurrentProcess, *ThreadHandle, CurrentProcess, &CallerThread,
                ThreadDesiredAccess, ThreadObjectAttributes == nullptr ? 0 : ThreadObjectAttributes->Attributes & OBJ_INHERIT,
                (ThreadDesiredAccess & MAXIMUM_ALLOWED) != 0 ? DUPLICATE_SAME_ACCESS : 0);
    }
    if (NT_SUCCESS(Status2) && FLAG_OFF(ThreadFlags, THREAD_CREATE_FLAGS_CREATE_SUSPENDED))
        Status2 = NtResumeThread(*ThreadHandle, nullptr);

    WriteLog(L"inject %p", Status2);

    // Native x64 children are intentionally outside emulation scope. Preserve
    // that skip, but never return success for a failed x86 injection.
    if (NT_FAILED(Status2))
    {
        ULONG Error = RtlNtStatusToDosError(Status2);
        if (Error == 0 || Error > 0xffff) Error = ERROR_DLL_INIT_FAILED;
        NTSTATUS Terminated = NtTerminateProcess(*ProcessHandle, static_cast<NTSTATUS>(0xE04D0000u | Error));
        LARGE_INTEGER Timeout;
        Timeout.QuadPart = -5LL * 1000 * 10000;
        NTSTATUS Waited = NtWaitForSingleObject(*ProcessHandle, FALSE, &Timeout);
        if (NT_FAILED(Terminated) && Terminated != STATUS_PROCESS_IS_TERMINATING) Status2 = Terminated;
        else if (Waited != STATUS_SUCCESS) Status2 = STATUS_IO_TIMEOUT;
        if (CallerProcess != nullptr) NtClose(CallerProcess);
        if (CallerThread != nullptr) NtClose(CallerThread);
        NtClose(*ProcessHandle);
        NtClose(*ThreadHandle);
        *ProcessHandle = nullptr;
        *ThreadHandle = nullptr;
        // The kernel succeeded before our injection failed. Revoke its success
        // metadata as well, so CreateProcessInternalW maps Status2 rather than
        // treating a contradictory success-state/failure-status pair as error 87.
        if (CreateInfo != nullptr && CreateInfo->State == PsCreateSuccess)
        {
            if (CreateInfo->SuccessState.FileHandle != nullptr) NtClose(CreateInfo->SuccessState.FileHandle);
            if (CreateInfo->SuccessState.SectionHandle != nullptr) NtClose(CreateInfo->SuccessState.SectionHandle);
            ZeroMemory(&CreateInfo->SuccessState, sizeof(CreateInfo->SuccessState));
            CreateInfo->State = PsCreateInitialState;
        }
        return Status2;
    }

    // Keep the extra cleanup/injection rights private. The caller receives its
    // original requested access and inherit attributes only after full success.
    NtClose(*ProcessHandle);
    NtClose(*ThreadHandle);
    *ProcessHandle = CallerProcess;
    *ThreadHandle = CallerThread;

    return Status;
}

NTSTATUS
HPCALL
LeNtInitializeNlsFiles(
    HPARGS
    PVOID*          BaseAddress,
    PLCID           DefaultLocaleId,
    PLARGE_INTEGER  DefaultCasingTableSize
)
{
    NTSTATUS Status;
    PLeGlobalData GlobalData;

    HpSetFilterAction(BlockSystemCall);

    Status = HpCallSysCall(
                NtInitializeNlsFiles,
                BaseAddress,
                DefaultLocaleId,
                DefaultCasingTableSize
            );

    FAIL_RETURN(Status);

    GlobalData = (PLeGlobalData)HpGetFilterContext();

    *DefaultLocaleId = GlobalData->GetLeb()->LocaleID;

    return Status;
}

NTSTATUS
HPCALL
LeNtTerminateThread(
    HPARGS
    HANDLE      ThreadHandle,
    NTSTATUS    ExitStatus
)
{
    if (ThreadHandle == CurrentThread || ThreadHandle == nullptr)
    {
        THREAD_LOCAL_BUFFER::ReleaseTlb();
    }

    return 0;
}

NTSTATUS
LeGlobalData::
LookupRegistryRedirectionEntry(
    HANDLE                          KeyHandle,
    PUNICODE_STRING                 ValueName,
    PREGISTRY_REDIRECTION_ENTRY*    RedirectionEntry
)
{
    NTSTATUS                    Status;
    PREGISTRY_REDIRECTION_ENTRY Entry;
    UNICODE_STRING              KeyFullPath;

    // RtlAllocateHeap dead lock
    if (RtlEqualUnicodeString(ValueName, PUSTR(L"ResourcePolicies"), FALSE))
        return STATUS_NOT_FOUND;

    Status = QueryRegKeyFullPath(KeyHandle, &KeyFullPath);
    FAIL_RETURN(Status);

    Status = STATUS_NOT_FOUND;

    //ml::String KeyFullPathString = KeyFullPath;
    ml::String ValueNameString;

    if (ValueName != nullptr)
        ValueNameString = *ValueName;

    FOR_EACH_VEC(Entry, this->RegistryRedirectionEntry)
    {
        if (ValueName != nullptr)
        {
            if (ValueNameString.MatchExpression(Entry->Original.ValueName, TRUE) == FALSE)
                continue;
        }

        if (RtlEqualUnicodeString(&KeyFullPath, Entry->Original.FullPath, TRUE) == FALSE)
            continue;

        //if (KeyFullPathString.MatchExpression(Entry->Original.FullPath, TRUE) == FALSE)
        //    continue;

        *RedirectionEntry = Entry;
        Status = STATUS_SUCCESS;
        break;
    }

    RtlFreeUnicodeString(&KeyFullPath);

    return Status;
}

NTSTATUS
HPCALL
LeNtQueryValueKey(
    HPARGS
    HANDLE                      KeyHandle,
    PUNICODE_STRING             ValueName,
    KEY_VALUE_INFORMATION_CLASS KeyValueInformationClass,
    PVOID                       KeyValueInformation,
    ULONG                       Length,
    PULONG                      ResultLength
)
{
    NTSTATUS                    Status;
    ULONG_PTR                   BufferLength;
    PLeGlobalData               GlobalData;
    OBJECT_ATTRIBUTES           ObjectAttributes;
    PREGISTRY_REDIRECTION_ENTRY Entry;

    if (NT_FAILED(RtlValidateUnicodeString(0, ValueName)))
        return 0;

    GlobalData = (PLeGlobalData)HpGetFilterContext();
    
    WriteLog(L"lookup %s", ValueName->Buffer);

    Status = GlobalData->LookupRegistryRedirectionEntry(KeyHandle, ValueName, &Entry);

    WriteLog(L"lookup %s: %p", ValueName->Buffer, Status);

    FAIL_RETURN(Status);

    HpSetFilterAction(BlockSystemCall);

    if (Entry->Redirected.Data != nullptr)
    {
        union
        {
            PVOID                                   Information;
            PKEY_VALUE_BASIC_INFORMATION            BasicInformation;
            PKEY_VALUE_FULL_INFORMATION             FullInformation;
            PKEY_VALUE_PARTIAL_INFORMATION          PartialInformation;
            PKEY_VALUE_PARTIAL_INFORMATION_ALIGN64  PartialInformationAlign64;
        };

        ULONG_PTR   Alignment, DataLength, DataOffset, RequiredLength, MinimumSize;
        PVOID       LocalBuffer;

        Alignment       = sizeof(ULONG_PTR);
        DataOffset      = 0;
        DataLength      = Entry->Redirected.DataSize;
        RequiredLength  = 0;
        Information     = nullptr;

        switch (KeyValueInformationClass)
        {
            default:
                return STATUS_INVALID_PARAMETER;

            case KeyValueBasicInformation:
                goto REDIRECT_ONLY;

            case KeyValueFullInformationAlign64:
                Alignment = sizeof(ULONG64);
                NO_BREAK;

            case KeyValueFullInformation:
                Alignment = sizeof(ULONG64);

                MinimumSize     = FIELD_OFFSET(KEY_VALUE_FULL_INFORMATION, Name);
                RequiredLength  = MinimumSize + Entry->Redirected.ValueName.GetSize();
                RequiredLength  = ROUND_UP(RequiredLength, Alignment);
                DataOffset      = RequiredLength;
                RequiredLength += DataLength;
                RequiredLength  = ROUND_UP(RequiredLength, sizeof(ULONG));

                if (KeyValueInformation == nullptr || Length < MinimumSize)
                    break;

                Information = Length < RequiredLength ? AllocStack(RequiredLength) : KeyValueInformation;

                FullInformation->TitleIndex = 0;
                FullInformation->Type       = Entry->Redirected.DataType;
                FullInformation->NameLength = Entry->Redirected.ValueName.GetSize() + sizeof(WCHAR);
                FullInformation->DataOffset = DataOffset;
                FullInformation->DataLength = DataLength;

                CopyMemory(FullInformation->Name, (PWSTR)Entry->Redirected.ValueName, FullInformation->NameLength);
                CopyMemory(PtrAdd(FullInformation, DataOffset), Entry->Redirected.Data, DataLength);
                break;

            case KeyValuePartialInformationAlign64:
                Alignment = sizeof(ULONG64);

                MinimumSize = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION_ALIGN64, Data);
                RequiredLength = MinimumSize + DataLength;
                RequiredLength = ROUND_UP(RequiredLength, Alignment);
                if (KeyValueInformation == nullptr || Length < MinimumSize)
                    break;

                Information = Length < RequiredLength ? AllocStack(RequiredLength) : KeyValueInformation;

                PartialInformationAlign64->Type = Entry->Redirected.DataType;
                PartialInformationAlign64->DataLength = DataLength;

                CopyMemory(PartialInformationAlign64->Data, Entry->Redirected.Data, DataLength);
                break;

            case KeyValuePartialInformation:
                MinimumSize = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data);
                RequiredLength = MinimumSize + DataLength;
                RequiredLength = ROUND_UP(RequiredLength, Alignment);
                if (KeyValueInformation == nullptr || Length < MinimumSize)
                    break;

                Information = Length < RequiredLength ? AllocStack(RequiredLength) : KeyValueInformation;

                PartialInformation->TitleIndex  = 0;
                PartialInformation->Type        = Entry->Redirected.DataType;
                PartialInformation->DataLength  = DataLength;

                CopyMemory(PartialInformation->Data, Entry->Redirected.Data, DataLength);
                break;
        }

        if (Information != nullptr && Information != KeyValueInformation)
        {
            CopyMemory(KeyValueInformation, Information, ML_MIN(RequiredLength, Length));
        }

        if (ResultLength != nullptr)
            *ResultLength = RequiredLength;

        if (KeyValueInformation == nullptr)
            return STATUS_ACCESS_VIOLATION;

        if (Length < MinimumSize)
            return STATUS_BUFFER_TOO_SMALL;

        if (Length < RequiredLength)
            return STATUS_BUFFER_OVERFLOW;

        return STATUS_SUCCESS;
    }
    else
    {

REDIRECT_ONLY:

        InitializeObjectAttributes(&ObjectAttributes, Entry->Redirected.FullPath, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
        Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
        FAIL_RETURN(Status);

        Status = HpCallSysCall(
                    NtQueryValueKey,
                    KeyHandle,
                    ValueName,
                    KeyValueInformationClass,
                    KeyValueInformation,
                    Length,
                    ResultLength
                );

        NtClose(KeyHandle);
    }

    return Status;
}

NTSTATUS
HPCALL
LeNtQueryDefaultLocale(
    HPARGS
    BOOLEAN UserProfile,
    PLCID   DefaultLocaleId
)
{
    HpSetFilterAction(BlockSystemCall);

    *DefaultLocaleId = ((PLeGlobalData)HpGetFilterContext())->GetLeb()->LocaleID;
    return STATUS_SUCCESS;
}

NTSTATUS
HPCALL
LeNtQueryDefaultUILanguage(
    HPARGS
    LANGID *DefaultUILanguageId
)
{
    HpSetFilterAction(BlockSystemCall);

    *DefaultUILanguageId = ((PLeGlobalData)HpGetFilterContext())->GetLeb()->LocaleID;
    return STATUS_SUCCESS;
}

NTSTATUS
HPCALL
LeNtQueryInstallUILanguage(
    HPARGS
    LANGID *InstallUILanguageId
)
{
    HpSetFilterAction(BlockSystemCall);

    *InstallUILanguageId = ((PLeGlobalData)HpGetFilterContext())->GetLeb()->LocaleID;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI LeLdrInitNtContinue(PCONTEXT Context, BOOLEAN TestAlert)
{
    PLeGlobalData GlobalData = LeGetGlobalData();

    CurrentTeb()->CurrentLocale = GlobalData->GetLeb()->LocaleID;

    return GlobalData->HookStub.StubLdrInitNtContinue(Context, TestAlert);
}

NTSTATUS
NTAPI
LeLdrResSearchResource(
    PVOID       DllHandle,
    PULONG_PTR  ResourceIdPath,
    ULONG       ResourceIdPathLength,
    ULONG       Flags,
    PVOID*      Resource,
    PULONG      Size,
    PVOID       Reserve1,
    PVOID       Reserve2
)
{
    NTSTATUS Status;
    PLeGlobalData GlobalData = LeGetGlobalData();

    Status = GlobalData->HookStub.StubLdrResSearchResource(DllHandle, ResourceIdPath, ResourceIdPathLength, Flags, Resource, Size, Reserve1, Reserve2);
    FAIL_RETURN(Status);

    if (ResourceIdPathLength != 3)
        return Status;

    if (ResourceIdPath[0] != (ULONG_PTR)RT_VERSION || ResourceIdPath[1] != 1 || ResourceIdPath[2] != 0)
        return Status;

    if (Resource == nullptr)
        return Status;

    ReplaceMUIVersionLocaleInfo(*Resource, *Size);

    return Status;
}

LONG NTAPI LeKnownExceptionFilter(PEXCEPTION_POINTERS ExceptionPointers)
{
    LONG Result = LeGetGlobalData()->RtlKnownExceptionFilter(ExceptionPointers);

    if (Result == EXCEPTION_CONTINUE_SEARCH)
        CreateMiniDump(ExceptionPointers);

    return Result;
}

NTSTATUS NTAPI LeCustomCPToUnicodeN(IN PCPTABLEINFO CustomCP,
    OUT PWCHAR UnicodeString,
    IN ULONG UnicodeSize,
    OUT PULONG ResultSize OPTIONAL,
    IN PCHAR CustomString,
    IN ULONG CustomSize) {
    PLeGlobalData GlobalData = LeGetGlobalData();

    if (CustomCP->CodePage != 65001 && CustomCP->CodePage != GlobalData->GetLeb()->AnsiCodePage) {
        PROTECT_SECTION(&GlobalData->HookRoutineData.Ntdll.NtLock) {
            if (CustomCP->CodePage != 65001 && CustomCP->CodePage != GlobalData->GetLeb()->AnsiCodePage) {
                RtlInitCodePageTable((PUSHORT)PtrAdd(GlobalData->CodePageMapView,
                    GlobalData->AnsiCodePageOffset), CustomCP);
            }
        }
    }

    return GlobalData->HookStub.StubRtlCustomCPToUnicodeN(CustomCP, UnicodeString,
        UnicodeSize, ResultSize, CustomString, CustomSize); 
}

NTSTATUS LeGlobalData::HookNtdllRoutines(PVOID Ntdll)
{
    NTSTATUS            Status;
    OBJECT_ATTRIBUTES   ObjectAttributes;
    UNICODE_STRING      SubKey;
    PVOID               LdrInitNtContinue;

    if (LeCoreTestFailure(6)) return STATUS_NOT_SUPPORTED;

    LdrInitNtContinue = SearchLdrInitNtContinue();
    if (LdrInitNtContinue == nullptr)
        return STATUS_NOT_SUPPORTED;

	WriteLog(L"LdrInitNtContinue %08X", LdrInitNtContinue);

    Status = ADD_FILTER_(NtCreateUserProcess, LeNtCreateUserProcess, this);
    FAIL_RETURN(Status);

    if (IsLeLoader())
        return STATUS_SUCCESS;

    if (this->RegistryRedirectionEntry.GetSize() != 0)
    {
        Status = ADD_FILTER_(NtQueryValueKey, LeNtQueryValueKey, this);
        FAIL_RETURN(Status);
    }

    Status = ADD_FILTER_(NtQuerySystemInformation, LeNtQuerySystemInformation, this); FAIL_RETURN(Status);
    Status = ADD_FILTER_(NtInitializeNlsFiles, LeNtInitializeNlsFiles, this); FAIL_RETURN(Status);
    Status = ADD_FILTER_(NtQueryDefaultLocale, LeNtQueryDefaultLocale, this); FAIL_RETURN(Status);
    Status = ADD_FILTER_(NtQueryDefaultUILanguage, LeNtQueryDefaultUILanguage, this); FAIL_RETURN(Status);

    if ((LeGetGlobalData()->GetLeb()->HookUILanguageApi & 1) != 0)
    {
        Status = ADD_FILTER_(NtQueryInstallUILanguage, LeNtQueryInstallUILanguage, this);
        FAIL_RETURN(Status);
        WriteLog(L"NtQueryInstallUILanguage hooked");
    }
    //ADD_FILTER_(NtQueryInformationThread,   LeNtQueryInformationThread, this);
    //ADD_FILTER_(NtTerminateThread,          LeNtTerminateThread,        this);

    Mp::PATCH_MEMORY_DATA p[] =
    {
        Mp::FunctionCallVa(LdrInitNtContinue, LeLdrInitNtContinue, &HookStub.StubLdrInitNtContinue),
        Mp::FunctionJumpVa(::RtlKnownExceptionFilter, LeKnownExceptionFilter, &HookStub.StubRtlKnownExceptionFilter),
        Mp::FunctionJumpVa(::RtlCustomCPToUnicodeN, LeCustomCPToUnicodeN, &HookStub.StubRtlCustomCPToUnicodeN),
    };

    Status = Mp::PatchMemory(p, countof(p));
    FAIL_RETURN(Status);

    return RtlInitializeCriticalSectionAndSpinCount(&HookRoutineData.Ntdll.NtLock, 4000);
}

NTSTATUS LeGlobalData::UnHookNtdllRoutines()
{
    Mp::RestoreMemory(HookStub.StubLdrInitNtContinue);

    return 0;
}
