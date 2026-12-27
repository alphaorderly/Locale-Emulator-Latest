#include "ShellSupport.h"

#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstring>
#include <iostream>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
using namespace le::shell;

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<BYTE> Xml(const std::string& text) { return { text.begin(), text.end() }; }

class DropData final : public IDataObject {
    std::wstring path_;
    std::atomic<ULONG> references_{ 1 };
public:
    explicit DropData(std::wstring path) : path_(std::move(path)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDataObject) return E_NOINTERFACE;
        *out = static_cast<IDataObject*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override { return --references_; }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (!format || !medium || format->cfFormat != CF_HDROP || !(format->tymed & TYMED_HGLOBAL)) return DV_E_FORMATETC;
        const auto bytes = sizeof(DROPFILES) + (path_.size() + 2) * sizeof(wchar_t);
        const auto memory = GlobalAlloc(GHND, bytes);
        if (!memory) return E_OUTOFMEMORY;
        auto* data = static_cast<BYTE*>(GlobalLock(memory));
        if (!data) { GlobalFree(memory); return E_FAIL; }
        auto* drop = reinterpret_cast<DROPFILES*>(data);
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        memcpy(data + sizeof(DROPFILES), path_.c_str(), (path_.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(memory);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = memory;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override { return format && format->cfFormat == CF_HDROP ? S_OK : DV_E_FORMATETC; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

struct TemporaryPe {
    std::wstring path;
    std::vector<BYTE> bytes;
    std::vector<std::wstring> directories;
    explicit TemporaryPe(bool longPath = false) {
        std::array<wchar_t, 32768> temp{};
        Check(GetTempPathW(static_cast<DWORD>(temp.size()), temp.data()) != 0, "GetTempPath");
        GUID guid{};
        Check(SUCCEEDED(CoCreateGuid(&guid)), "CoCreateGuid");
        wchar_t text[40]{};
        StringFromGUID2(guid, text, 40);
        path = std::wstring(temp.data()) + L"le-shell-" + text + L".exe";
        if (longPath) {
            auto directory = L"\\\\?\\" + std::wstring(temp.data()) + L"le-shell-" + text;
            Check(CreateDirectoryW(directory.c_str(), nullptr) != FALSE, "Create long-path root");
            directories.push_back(directory);
            for (int i = 0; i < 2; ++i) {
                directory += L"\\" + std::wstring(100, static_cast<wchar_t>(L'a' + i));
                Check(CreateDirectoryW(directory.c_str(), nullptr) != FALSE, "Create long-path subdirectory");
                directories.push_back(directory);
            }
            path = directory + L"\\日本語 한글 application.exe";
            Check(path.size() > MAX_PATH, "Long path fixture exceeds MAX_PATH");
        }
        bytes.resize(512);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(bytes.data());
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = sizeof(IMAGE_DOS_HEADER);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(bytes.data() + dos->e_lfanew);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
        nt->FileHeader.NumberOfSections = 1;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER32);
        nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE;
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
        nt->OptionalHeader.SizeOfHeaders = 512;
        Save();
    }
    ~TemporaryPe() {
        DeleteFileW(path.c_str());
        for (auto i = directories.rbegin(); i != directories.rend(); ++i) RemoveDirectoryW(i->c_str());
    }
    void Save() {
        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(file != INVALID_HANDLE_VALUE, "Create temporary PE");
        DWORD written = 0;
        const auto ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        CloseHandle(file);
        Check(ok && written == bytes.size(), "Write temporary PE");
    }
};

void TestXml() {
    std::vector<Profile> profiles;
    const auto valid = Xml(R"(<LEConfig><Profiles><Profile Name="日本語 &amp; Korean" Guid="db9b96f7-87bb-4476-a52d-03edee3ad056" MainMenu="true"><Parameter>ignored</Parameter></Profile><Profile Name="Other" Guid="6d1e139b-b5f5-4160-a010-e73375741e1a" MainMenu="false"/></Profiles></LEConfig>)");
    Check(SUCCEEDED(ParseProfiles(valid, profiles)) && profiles.size() == 2, "Read legacy profile XML");
    Check(profiles[0].name == L"日本語 & Korean" && profiles[0].mainMenu && !profiles[1].mainMenu, "Unicode and MainMenu");
    Check(FAILED(ParseProfiles(Xml("<LEConfig><Profiles>"), profiles)) && profiles.empty(), "Malformed XML rejected without partial profiles");
    Check(FAILED(ParseProfiles(Xml("<!DOCTYPE LEConfig [<!ENTITY remote SYSTEM 'https://invalid.test/'>]><LEConfig>&remote;</LEConfig>"), profiles)), "DTD prohibited");
    Check(FAILED(ParseProfiles(std::vector<BYTE>(MaxXmlBytes + 1, 'x'), profiles)), "Oversized XML rejected");
    Check(FAILED(ParseProfiles(Xml("<Other/>"), profiles)), "Wrong root rejected");
    std::string deep = "<LEConfig>";
    for (int i = 0; i < 20; ++i) deep += "<Node>";
    for (int i = 0; i < 20; ++i) deep += "</Node>";
    deep += "</LEConfig>";
    Check(FAILED(ParseProfiles(Xml(deep), profiles)), "Excessive XML depth rejected");
    Check(SUCCEEDED(ParseProfiles(Xml("<LEConfig><Profiles><Profile Name='Bad' Guid='not a guid' MainMenu='true'/></Profiles></LEConfig>"), profiles)) && profiles.empty(), "Invalid profile ignored");
    Check(SUCCEEDED(ParseProfiles(Xml("<LEConfig><Other><Profile Name='Injected' Guid='db9b96f7-87bb-4476-a52d-03edee3ad056' MainMenu='true'/></Other></LEConfig>"), profiles)) && profiles.empty(), "Profile must be under Profiles");
    Labels labels;
    Check(SUCCEEDED(ParseLabels(Xml("<Strings><Submenu>Korean</Submenu><RunDefault>Run</RunDefault></Strings>"), labels)) && labels.submenu == L"Korean" && labels.manageApp == L"Modify Application Profile", "Partial labels retain defaults");
    Check(FAILED(ParseLabels(Xml("<Strings><RunDefault><Object/></RunDefault></Strings>"), labels)), "Locale markup cannot instantiate objects");
    Check(labels.submenu == L"Korean", "Failed labels preserve previous dictionary");
    std::cout << "PASS bounded profile and language XML parsing\n";
}

void TestQuotingAndCapacity() {
    const std::vector<std::wstring> arguments{ L"", L"simple", L"C:\\My Files\\save.dat", L"C:\\trailing space\\", L"quote\"inside", L"backslash\\\"quote", L"한글 日本語", L"\\\\server\\folder\\" };
    auto line = std::wstring(L"dummy.exe");
    for (const auto& argument : arguments) line += L" " + QuoteArgument(argument);
    int count = 0;
    auto parsed = CommandLineToArgvW(line.c_str(), &count);
    Check(parsed != nullptr, "CommandLineToArgvW");
    bool matches = count == arguments.size() + 1;
    for (size_t i = 0; matches && i < arguments.size(); ++i) matches = arguments[i] == parsed[i + 1];
    LocalFree(parsed);
    Check(matches, "Windows argv round trip");
    Check(CommandCapacity(10, 9, 10) == 0, "Invalid command range");
    Check(CommandCapacity(100, 100, 10) == 1, "Single command boundary");
    Check(CommandCapacity(0xffffffff, 0xffffffff, 10) == 1, "UINT_MAX boundary without overflow");
    Check(CommandCapacity(0, 0xffffffff, 100000) == 0xffff, "HRESULT command count bounded");
    std::cout << "PASS Windows arguments and command ID boundaries\n";
}

void TestPe(TemporaryPe& pe) {
    Check(IsX86Executable(pe.path) && IsEligible(pe.path), "Valid x86 PE eligible");
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(pe.bytes.data() + sizeof(IMAGE_DOS_HEADER));
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    pe.Save();
    Check(!IsEligible(pe.path), "x64 image rejected");
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt->FileHeader.Characteristics |= IMAGE_FILE_DLL;
    pe.Save();
    Check(!IsEligible(pe.path), "DLL is not an executable");
    nt->FileHeader.Characteristics &= ~IMAGE_FILE_DLL;
    reinterpret_cast<IMAGE_DOS_HEADER*>(pe.bytes.data())->e_lfanew = -1;
    pe.Save();
    Check(!IsEligible(pe.path), "Invalid PE offset rejected");
    reinterpret_cast<IMAGE_DOS_HEADER*>(pe.bytes.data())->e_lfanew = sizeof(IMAGE_DOS_HEADER);
    pe.Save();
    const auto nativeBytes = pe.bytes;
    pe.bytes.resize(1024);
    nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(pe.bytes.data() + sizeof(IMAGE_DOS_HEADER));
    auto* section = IMAGE_FIRST_SECTION(nt);
    section->VirtualAddress = 0x1000;
    section->Misc.VirtualSize = 512;
    section->PointerToRawData = 512;
    section->SizeOfRawData = 512;
    nt->OptionalHeader.SizeOfImage = 0x2000;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    auto& clr = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    clr.VirtualAddress = 0x1000;
    clr.Size = sizeof(IMAGE_COR20_HEADER);
    auto* cor = reinterpret_cast<IMAGE_COR20_HEADER*>(pe.bytes.data() + 512);
    cor->cb = sizeof(*cor);
    cor->Flags = COMIMAGE_FLAGS_ILONLY;
    pe.Save();
    Check(!IsEligible(pe.path), "AnyCPU IL-only target rejected");
    for (const auto flag : { COMIMAGE_FLAGS_32BITREQUIRED, COMIMAGE_FLAGS_32BITPREFERRED }) {
        cor->Flags = COMIMAGE_FLAGS_ILONLY | flag;
        pe.Save();
        Check(IsEligible(pe.path), "32-bit required/preferred managed target eligible");
    }
    cor->Flags = 0;
    pe.Save();
    Check(IsEligible(pe.path), "Mixed-mode x86 managed target eligible");
    clr.VirtualAddress = 0x3000;
    pe.Save();
    Check(!IsEligible(pe.path), "Unmapped CLR RVA rejected");
    clr.VirtualAddress = 0x1000;
    clr.Size = sizeof(IMAGE_COR20_HEADER) - 1;
    pe.Save();
    Check(!IsEligible(pe.path), "Truncated CLR directory rejected");
    clr.Size = sizeof(IMAGE_COR20_HEADER);
    cor->cb = sizeof(*cor) - 1;
    pe.Save();
    Check(!IsEligible(pe.path), "Truncated CLR header rejected");
    cor->cb = sizeof(*cor);
    section->PointerToRawData = 1000;
    pe.Save();
    Check(!IsEligible(pe.path), "CLR data beyond file rejected");
    section->PointerToRawData = 512;
    section->SizeOfRawData = sizeof(IMAGE_COR20_HEADER) - 1;
    pe.Save();
    Check(!IsEligible(pe.path), "CLR data beyond raw section rejected");
    section->SizeOfRawData = 512;
    clr.VirtualAddress = 512 - sizeof(IMAGE_COR20_HEADER) + 1;
    pe.Save();
    Check(!IsEligible(pe.path), "CLR directory crossing header boundary rejected");
    pe.bytes = nativeBytes;
    pe.Save();
    std::cout << "PASS x86/x64, CLR bitness and bounded malformed PE eligibility\n";
}

void TestRemotePaths() {
    const auto started = GetTickCount64();
    for (const auto* path : { L"\\\\unreachable.invalid\\share\\app.exe", L"\\\\?\\UNC\\unreachable.invalid\\share\\app.exe", L"\\\\.\\C:\\app.exe", L"C:relative.exe" }) {
        Check(!IsEligible(path) && !IsX86Executable(path), "Remote/device/relative path rejected before file inspection");
        std::vector<BYTE> xml;
        Check(ReadLocalXml(path, xml) == E_ACCESSDENIED && xml.empty(), "Remote XML rejected before file inspection");
    }
    Check(GetTickCount64() - started < 1000, "Remote rejection must not wait for SMB");
    std::cout << "PASS immediate UNC, extended UNC, device and relative path rejection\n";
}

void TestDefaultAssociation() {
    TemporaryPe play;
    TemporaryPe open;
    GUID guid{};
    Check(SUCCEEDED(CoCreateGuid(&guid)), "Association fixture GUID");
    wchar_t guidText[40]{};
    StringFromGUID2(guid, guidText, 40);
    const auto extension = L".le-shell-fixture-" + std::wstring(guidText);
    const auto progId = L"LocaleEmulator.ShellFixture." + std::wstring(guidText);
    HKEY classes = nullptr;
    Check(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, &classes) == ERROR_SUCCESS, "Open user Classes fixture root");
    struct Cleanup {
        HKEY root;
        std::wstring extension, progId, file;
        bool extensionCreated = false, progIdCreated = false;
        void Remove() {
            DeleteFileW(file.c_str());
            if (extensionCreated) RegDeleteTreeW(root, extension.c_str());
            if (progIdCreated) RegDeleteTreeW(root, progId.c_str());
        }
        ~Cleanup() { Remove(); RegCloseKey(root); }
    } cleanup{ classes, extension, progId, play.path + extension };
    HKEY previous = nullptr;
    Check(RegOpenKeyExW(classes, extension.c_str(), 0, KEY_READ, &previous) == ERROR_FILE_NOT_FOUND && previous == nullptr, "Unique extension must not replace an existing key");
    Check(RegOpenKeyExW(classes, progId.c_str(), 0, KEY_READ, &previous) == ERROR_FILE_NOT_FOUND && previous == nullptr, "Unique ProgID must not replace an existing key");
    auto add = [&](const std::wstring& keyName, const std::wstring& value) {
        HKEY key = nullptr;
        DWORD disposition = 0;
        Check(RegCreateKeyExW(classes, keyName.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, &disposition) == ERROR_SUCCESS, "Create unique association fixture");
        const auto result = RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
        Check(result == ERROR_SUCCESS, "Write association fixture");
        return disposition;
    };
    Check(add(extension, progId) == REG_CREATED_NEW_KEY, "Extension fixture must be new");
    cleanup.extensionCreated = true;
    Check(add(progId, L"Locale Emulator isolated test") == REG_CREATED_NEW_KEY, "ProgID fixture must be new");
    cleanup.progIdCreated = true;
    add(progId + L"\\shell", L"play");
    add(progId + L"\\shell\\play\\command", QuoteArgument(play.path) + L" --default \"%1\"");
    add(progId + L"\\shell\\open\\command", QuoteArgument(open.path) + L" --open \"%1\"");
    const auto file = CreateFileW(cleanup.file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(file != INVALID_HANDLE_VALUE, "Create selected association fixture");
    CloseHandle(file);
    std::array<wchar_t, 32768> executable{};
    DWORD count = static_cast<DWORD>(executable.size());
    Check(SUCCEEDED(AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, extension.c_str(), nullptr, executable.data(), &count)) && play.path == executable.data(), "Windows default verb is play, independently of open");
    Check(IsEligible(cleanup.file), "Default-verb x86 association eligible");
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(play.bytes.data() + sizeof(IMAGE_DOS_HEADER));
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    play.Save();
    Check(!IsEligible(cleanup.file), "Eligibility uses default play executable rather than x86 open executable");
    cleanup.Remove();
    HKEY remaining = nullptr;
    Check(RegOpenKeyExW(classes, extension.c_str(), 0, KEY_READ, &remaining) == ERROR_FILE_NOT_FOUND && remaining == nullptr, "Unique extension fixture removed");
    Check(RegOpenKeyExW(classes, progId.c_str(), 0, KEY_READ, &remaining) == ERROR_FILE_NOT_FOUND && remaining == nullptr, "Unique ProgID fixture removed");
    std::cout << "PASS real Windows default-verb association and isolated HKCU cleanup\n";
}

void CheckIds(HMENU menu, UINT first, UINT last) {
    const auto count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW item{ sizeof(item) };
        item.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_FTYPE;
        Check(GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &item) != FALSE, "Get menu item");
        if (item.hSubMenu) CheckIds(item.hSubMenu, first, last);
        else if (!(item.fType & MFT_SEPARATOR)) Check(item.wID >= first && item.wID <= last, "Menu ID out of range");
    }
}

void TestCom(const wchar_t* library, const std::wstring& selected) {
    const auto dll = LoadLibraryW(library);
    Check(dll != nullptr, "Load native shell DLL");
    using GetFactory = HRESULT(__stdcall*)(REFCLSID, REFIID, void**);
    using CanUnload = HRESULT(__stdcall*)();
    const auto getFactory = reinterpret_cast<GetFactory>(GetProcAddress(dll, "DllGetClassObject"));
    const auto canUnload = reinterpret_cast<CanUnload>(GetProcAddress(dll, "DllCanUnloadNow"));
    Check(getFactory && canUnload, "Native COM exports");
    for (const auto dpi : { 96u, 144u, 192u }) {
        for (UINT id = 101; id <= 104; ++id) {
            const auto bitmap = LoadMenuBitmap(dll, id, dpi);
            Check(bitmap != nullptr, "Load DPI menu bitmap");
            BITMAP dimensions{};
            const auto result = GetObjectW(bitmap, sizeof(dimensions), &dimensions);
            DeleteObject(bitmap);
            Check(result == sizeof(dimensions) && dimensions.bmWidth == GetSystemMetricsForDpi(SM_CXMENUCHECK, dpi) && dimensions.bmHeight == GetSystemMetricsForDpi(SM_CYMENUCHECK, dpi), "100/150/200 percent icon dimensions");
        }
    }
    const CLSID clsid{ 0xc52b9871, 0xe5e9, 0x41fd, { 0xb8, 0x4d, 0xc5, 0xac, 0xad, 0xbe, 0xc7, 0xae } };
    ComPtr<IClassFactory> factory;
    Check(SUCCEEDED(getFactory(clsid, IID_IClassFactory, reinterpret_cast<void**>(factory.GetAddressOf()))), "Get shell class factory");
    Check(canUnload() == S_FALSE, "Factory pins COM DLL");
    DropData data(selected);
    auto exercise = [&](UINT first, UINT last, UINT flags, UINT expected) {
        ComPtr<IShellExtInit> init;
        Check(SUCCEEDED(factory->CreateInstance(nullptr, IID_IShellExtInit, reinterpret_cast<void**>(init.GetAddressOf()))), "Create shell instance");
        Check(SUCCEEDED(init->Initialize(nullptr, &data, nullptr)), "Initialize eligible HDROP");
        ComPtr<IContextMenu> context;
        Check(SUCCEEDED(init.As(&context)), "Query IContextMenu");
        const auto menu = CreatePopupMenu();
        Check(menu != nullptr, "Create host menu");
        const auto result = context->QueryContextMenu(menu, 0, first, last, flags);
        Check(SUCCEEDED(result) && static_cast<UINT>(HRESULT_CODE(result)) == expected, "QueryContextMenu consumed command count");
        CheckIds(menu, first, last);
        Check(FAILED(context->GetCommandString(0xffff, GCS_VALIDATEW, nullptr, nullptr, 0)), "Invalid GetCommandString offset rejected");
        CMINVOKECOMMANDINFO invoke{ sizeof(invoke) };
        invoke.lpVerb = reinterpret_cast<LPCSTR>(static_cast<ULONG_PTR>(0xffff));
        Check(FAILED(context->InvokeCommand(&invoke)), "Invalid numeric verb rejected");
        invoke.lpVerb = "untrusted string verb";
        Check(FAILED(context->InvokeCommand(&invoke)), "String verb rejected without pointer truncation");
        CMINVOKECOMMANDINFOEX unicode{ sizeof(unicode) };
        unicode.fMask = CMIC_MASK_UNICODE;
        unicode.lpVerbW = L"untrusted Unicode verb";
        Check(FAILED(context->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&unicode))), "Unicode string verb rejected");
        DestroyMenu(menu);
    };
    exercise(1000, 1002, 0, 3);
    exercise(1000, 1000, 0, 1);
    exercise(1000, 999, 0, 0);
    exercise(1000, 1002, CMF_DEFAULTONLY, 0);
    const auto baseline = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (int i = 0; i < 256; ++i) exercise(1000, 1002, 0, 3);
    Check(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == baseline, "GDI handles leaked after 256 menu lifecycles");
    factory.Reset();
    Check(canUnload() == S_OK, "COM objects release DLL");
    FreeLibrary(dll);
    std::cout << "PASS COM menu range/verb validation and 256 GDI lifecycles\n";
}
}

int wmain(int count, wchar_t** arguments) {
    try {
        Check(count == 2, "Usage: LEContextMenuTests.exe path-to-native-dll");
        Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "Initialize COM");
        TestXml();
        TestQuotingAndCapacity();
        TemporaryPe pe;
        TestPe(pe);
        TestRemotePaths();
        TestDefaultAssociation();
        TestCom(arguments[1], pe.path);
        TemporaryPe longPe(true);
        TestCom(arguments[1], longPe.path);
        CoUninitialize();
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "FAIL " << exception.what() << '\n';
        return 1;
    }
}
