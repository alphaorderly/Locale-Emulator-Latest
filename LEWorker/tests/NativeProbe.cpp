#include <Windows.h>
#include <cstdio>
#include <sstream>
#include <string>

namespace {
volatile LONG tlsExecuted = 0;
DWORD tlsAnsi = 0;
BOOL tlsMarkerWritten = FALSE;
wchar_t tlsMarkerPath[32768]{};
DWORD tlsAcpDecoded = 0, tlsOemDecoded = 0;

struct NlsSample { char bytes[2]; wchar_t unicode; BYTE charset; };
bool SampleForCodePage(UINT codePage, NlsSample& sample) {
    // Fixed published encoding vectors, not an oracle derived by converting
    // with the numeric code page returned by the same getters under test.
    switch (codePage) {
    case 932: sample = {{static_cast<char>(0x82), static_cast<char>(0xa0)}, 0x3042, SHIFTJIS_CHARSET}; return true;
    case 949: sample = {{static_cast<char>(0xb0), static_cast<char>(0xa1)}, 0xac00, HANGEUL_CHARSET}; return true;
    case 936: sample = {{static_cast<char>(0xd6), static_cast<char>(0xd0)}, 0x4e2d, GB2312_CHARSET}; return true;
    case 950: sample = {{static_cast<char>(0xa4), static_cast<char>(0xa4)}, 0x4e2d, CHINESEBIG5_CHARSET}; return true;
    default: return false;
    }
}

void NTAPI ProbeTls(PVOID, DWORD reason, PVOID) {
    if (reason != DLL_PROCESS_ATTACH) return;
    tlsExecuted = 1;
    tlsAnsi = GetACP();
    NlsSample sample{};
    if (SampleForCodePage(tlsAnsi, sample)) {
        wchar_t decoded = 0;
        if (MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, sample.bytes, 2, &decoded, 1) == 1)
            tlsAcpDecoded = static_cast<DWORD>(decoded);
        decoded = 0;
        if (MultiByteToWideChar(CP_OEMCP, MB_ERR_INVALID_CHARS, sample.bytes, 2, &decoded, 1) == 1)
            tlsOemDecoded = static_cast<DWORD>(decoded);
    }
    // Use only Win32 APIs here: the C runtime has not been initialized yet.
    const wchar_t* line = GetCommandLineW();
    while (*line == L' ' || *line == L'\t') ++line;
    bool quoted = false;
    while (*line != L'\0') {
        if (*line == L'"') quoted = !quoted;
        else if (!quoted && (*line == L' ' || *line == L'\t')) break;
        ++line;
    }
    while (*line == L' ' || *line == L'\t') ++line;
    const bool argumentQuoted = *line == L'"';
    if (argumentQuoted) ++line;
    DWORD size = 0;
    while (*line != L'\0' && (argumentQuoted ? *line != L'"' : (*line != L' ' && *line != L'\t'))) {
        if (size >= 32762) return;
        tlsMarkerPath[size++] = *line++;
    }
    if (size == 0) return;
    for (const auto ch : L".tls") tlsMarkerPath[size++] = ch;
    const auto marker = CreateFileW(tlsMarkerPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker == INVALID_HANDLE_VALUE) return;
    constexpr char text[] = "Application TLS callback executed.\n";
    DWORD written = 0;
    tlsMarkerWritten = WriteFile(marker, text, sizeof(text) - 1, &written, nullptr) && written == sizeof(text) - 1;
    CloseHandle(marker);
}
}

#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK leProbeTlsCallback = ProbeTls;
#pragma comment(linker, "/INCLUDE:__tls_used")
#pragma comment(linker, "/INCLUDE:_leProbeTlsCallback")

std::wstring ReadRegistry(HKEY root, const wchar_t* keyName, const wchar_t* valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, keyName, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return L"<unavailable>";
    wchar_t value[256]{};
    DWORD size = sizeof(value), type = 0;
    const auto status = RegQueryValueExW(key, valueName, nullptr, &type,
        reinterpret_cast<BYTE*>(value), &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS && (type == REG_SZ || type == REG_MULTI_SZ) ? value : L"<unavailable>";
}

void WriteHex(std::ostringstream& report, const std::wstring& value) {
    for (const auto ch : value) {
        char hex[5]{};
        sprintf_s(hex, "%04x", static_cast<unsigned>(ch));
        report << hex;
    }
}

void WriteByteHex(std::ostringstream& report, const char* bytes, int count) {
    for (int index = 0; index < count; ++index) {
        char hex[3]{};
        sprintf_s(hex, "%02x", static_cast<unsigned>(static_cast<BYTE>(bytes[index])));
        report << hex;
    }
}

void WriteConversions(std::ostringstream& report) {
    NlsSample sample{};
    const bool supported = SampleForCodePage(GetACP(), sample);
    report << "nlsVectorSupported=" << (supported ? 1 : 0)
        << "\nnlsVectorUnicode=" << static_cast<unsigned>(sample.unicode)
        << "\ntlsAcpDecoded=" << tlsAcpDecoded << "\ntlsOemDecoded=" << tlsOemDecoded << '\n';
    if (!supported) return;
    for (const auto mode : {CP_ACP, CP_OEMCP}) {
        const char* prefix = mode == CP_ACP ? "acp" : "oemcp";
        UINT translationMode = mode;
#ifdef LE_NATIVE_PROBE_BROKEN_ACP
        // Negative-test executable only: leave GetACP/GetOEMCP correct while
        // returning results from an incorrect conversion table. The harness
        // must reject this even when all original numeric getters still pass.
        if (mode == CP_ACP) translationMode = CP_UTF8;
#endif
        wchar_t decoded[4]{};
        char encoded[8]{};
        BOOL usedDefault = FALSE;
        const int mbRequired = MultiByteToWideChar(translationMode, MB_ERR_INVALID_CHARS, sample.bytes, 2, nullptr, 0);
        const int decodedCount = MultiByteToWideChar(translationMode, MB_ERR_INVALID_CHARS, sample.bytes, 2, decoded, 4);
        const int wcRequired = WideCharToMultiByte(translationMode, WC_NO_BEST_FIT_CHARS, &sample.unicode, 1, nullptr, 0, nullptr, nullptr);
        const int encodedCount = WideCharToMultiByte(translationMode, WC_NO_BEST_FIT_CHARS, &sample.unicode, 1, encoded, 8, nullptr, &usedDefault);
        report << prefix << "MbRequired=" << mbRequired << '\n' << prefix << "DecodedCount=" << decodedCount
            << '\n' << prefix << "Decoded=";
        WriteHex(report, std::wstring(decoded, decodedCount > 0 ? decodedCount : 0));
        report << '\n' << prefix << "WcRequired=" << wcRequired << '\n' << prefix << "EncodedCount=" << encodedCount
            << '\n' << prefix << "Encoded=";
        WriteByteHex(report, encoded, encodedCount > 0 ? encodedCount : 0);
        report << '\n' << prefix << "UsedDefault=" << (usedDefault ? 1 : 0) << '\n';
    }
}

struct GdiApi {
    HMODULE module = nullptr;
    decltype(&CreateCompatibleDC) createDc = nullptr;
    decltype(&CreateFontIndirectW) createFont = nullptr;
    decltype(&GetObjectW) getObject = nullptr;
    decltype(&SelectObject) selectObject = nullptr;
    decltype(&DeleteObject) deleteObject = nullptr;
    decltype(&DeleteDC) deleteDc = nullptr;
    decltype(&GetTextCharset) getCharset = nullptr;
    decltype(&GetTextMetricsW) getMetrics = nullptr;
    ~GdiApi() { if (module != nullptr) FreeLibrary(module); }
    bool Load() {
        // Preserve the probe's original import/TLS loading order. GDI is loaded
        // only here, after application TLS, from the Windows system directory.
        module = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (module == nullptr) return false;
#define LOAD_GDI(member, api) member = reinterpret_cast<decltype(member)>(GetProcAddress(module, #api)); if (member == nullptr) return false
        LOAD_GDI(createDc, CreateCompatibleDC); LOAD_GDI(createFont, CreateFontIndirectW);
        LOAD_GDI(getObject, GetObjectW); LOAD_GDI(selectObject, SelectObject);
        LOAD_GDI(deleteObject, DeleteObject); LOAD_GDI(deleteDc, DeleteDC);
        LOAD_GDI(getCharset, GetTextCharset); LOAD_GDI(getMetrics, GetTextMetricsW);
#undef LOAD_GDI
        return true;
    }
};

struct MemoryFont {
    GdiApi& api;
    HDC dc = nullptr;
    HFONT font = nullptr;
    HGDIOBJ old = nullptr;
    explicit MemoryFont(GdiApi& functions) : api(functions) {}
    ~MemoryFont() {
        if (dc != nullptr && old != nullptr && old != HGDI_ERROR) api.selectObject(dc, old);
        if (font != nullptr) api.deleteObject(font);
        if (dc != nullptr) api.deleteDc(dc);
    }
};

void WriteCharset(std::ostringstream& report) {
    GdiApi api;
    const bool loaded = api.Load();
    report << "gdiLoaded=" << (loaded ? 1 : 0) << '\n';
    if (!loaded) return;
    for (const BYTE requested : {static_cast<BYTE>(DEFAULT_CHARSET), static_cast<BYTE>(ANSI_CHARSET), static_cast<BYTE>(SYMBOL_CHARSET)}) {
        const char* prefix = requested == DEFAULT_CHARSET ? "gdiDefault" : requested == ANSI_CHARSET ? "gdiAnsi" : "gdiExplicit";
        MemoryFont objects(api);
        LOGFONTW logical{};
        logical.lfHeight = -16; logical.lfCharSet = requested;
        objects.font = api.createFont(&logical);
        LOGFONTW returned{};
        const bool read = objects.font != nullptr && api.getObject(objects.font, sizeof(returned), &returned) == sizeof(returned);
        objects.dc = api.createDc(nullptr);
        if (objects.dc != nullptr && objects.font != nullptr) objects.old = api.selectObject(objects.dc, objects.font);
        TEXTMETRICW metrics{};
        const bool selected = objects.old != nullptr && objects.old != HGDI_ERROR;
        const bool measured = selected && api.getMetrics(objects.dc, &metrics) != FALSE;
        report << prefix << "Read=" << (read ? 1 : 0) << '\n' << prefix << "Requested=" << static_cast<unsigned>(requested)
            << '\n' << prefix << "Logical=" << static_cast<unsigned>(returned.lfCharSet)
            << '\n' << prefix << "Selected=" << (selected ? 1 : 0)
            << '\n' << prefix << "Realized=" << (selected ? api.getCharset(objects.dc) : DEFAULT_CHARSET)
            << '\n' << prefix << "Measured=" << (measured ? 1 : 0)
            << '\n' << prefix << "Metric=" << static_cast<unsigned>(metrics.tmCharSet) << '\n';
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 64;
    bool ioProbe = false, spawnChild = false, childIoProbe = false, exit77 = false;
    for (int index = 2; index < argc; ++index) {
        if (std::wcscmp(argv[index], L"--io-probe") == 0) ioProbe = true;
        if (std::wcscmp(argv[index], L"--spawn-child") == 0) spawnChild = true;
        if (std::wcscmp(argv[index], L"--child-io-probe") == 0) ioProbe = childIoProbe = true;
        if (std::wcscmp(argv[index], L"--exit-77") == 0) exit77 = true;
    }
    // Give the disconnect test time to close IPC before the target finishes.
    Sleep(250);
    TIME_ZONE_INFORMATION timeZone{};
    GetTimeZoneInformation(&timeZone);
    DWORD outputConsoleMode = 0;
    const auto stdoutConsole = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &outputConsoleMode);
    std::ostringstream report;
    report << "ansi=" << GetACP() << "\noem=" << GetOEMCP()
        << "\ntlsExecuted=" << tlsExecuted << "\ntlsAnsi=" << tlsAnsi << "\ntlsMarkerWritten=" << (tlsMarkerWritten ? 1 : 0)
        << "\nuserLcid=" << GetUserDefaultLCID()
        << "\nsystemLcid=" << GetSystemDefaultLCID()
        << "\nuserUiLanguage=" << GetUserDefaultUILanguage()
        << "\nsystemUiLanguage=" << GetSystemDefaultUILanguage()
        << "\nthreadUiLanguage=" << GetThreadUILanguage()
        << "\nbias=" << timeZone.Bias << "\nargc=" << argc
        << "\nstdoutConsole=" << (stdoutConsole ? 1 : 0) << '\n';
    for (int i = 2; i < argc; ++i) {
        report << "arg" << i - 2 << '=';
        WriteHex(report, argv[i]);
        report << '\n';
    }
    report << "registryACP=";
    WriteHex(report, ReadRegistry(HKEY_LOCAL_MACHINE,
        L"System\\CurrentControlSet\\Control\\Nls\\CodePage", L"ACP"));
    report << "\nregistryLocaleName=";
    WriteHex(report, ReadRegistry(HKEY_CURRENT_USER, L"Control Panel\\International", L"LocaleName"));
    report << '\n';
    WriteConversions(report);
    WriteCharset(report);
    if (ioProbe) {
        char input[128]{};
        DWORD read = 0;
        const auto inputSuccess = ReadFile(GetStdHandle(STD_INPUT_HANDLE), input, sizeof(input), &read, nullptr);
        report << "stdin=" << (inputSuccess ? std::string(input, read) : "<failed>") << '\n'
            << "stdinSuccess=" << (inputSuccess ? 1 : 0) << "\nstdinBytes=" << read << '\n';
        const std::string out = childIoProbe ? "native child stdout marker\n" : "native stdout marker\n";
        const std::string err = childIoProbe ? "native child stderr marker\n" : "native stderr marker\n";
        DWORD count = 0;
        const auto outputSuccess = WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out.data(), static_cast<DWORD>(out.size()), &count, nullptr);
        const auto errorSuccess = WriteFile(GetStdHandle(STD_ERROR_HANDLE), err.data(), static_cast<DWORD>(err.size()), &count, nullptr);
        report << "stdoutSuccess=" << (outputSuccess ? 1 : 0) << "\nstderrSuccess=" << (errorSuccess ? 1 : 0) << '\n';
    }
    const auto text = report.str();
    const auto file = CreateFileW(argv[1], GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 65;
    DWORD written = 0;
    const auto success = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
    if (!success || written != text.size()) return 66;
    if (tlsExecuted != 1 || !tlsMarkerWritten) return 67;
    if (spawnChild) {
        wchar_t self[32768]{};
        const auto length = GetModuleFileNameW(nullptr, self, 32768);
        if (length == 0 || length >= 32768) return 68;
        std::wstring command = L"\"" + std::wstring(self) + L"\" \"" + argv[1] + L".child\"";
        if (ioProbe) command += L" --child-io-probe";
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child)) return 69;
        const auto wait = WaitForSingleObject(child.hProcess, 15000);
        DWORD childCode = 70;
        if (wait == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &childCode);
        else TerminateProcess(child.hProcess, 70);
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        if (childCode != 0) return static_cast<int>(childCode);
    }
    std::printf("Locale Emulator native probe completed.\n");
    return exit77 ? 77 : 0;
}
