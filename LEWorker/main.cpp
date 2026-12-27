#include "CoreAbi.h"
#include "Protocol.h"
#ifndef LE_CORE_PIN_HEADER
#include "core_pin.h"
#endif
#include "ProfileSave.h"
#include <bcrypt.h>
#include <shellapi.h>
#include <aclapi.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>
#include <utility>

namespace {
class Handle {
    HANDLE value_ = nullptr;
public:
    Handle() = default;
    explicit Handle(HANDLE value) : value_(value) {}
    ~Handle() { if (valid()) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (valid()) CloseHandle(value_);
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
    bool valid() const { return value_ != nullptr && value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return value_; }
};

struct WorkerError : std::exception {
    DWORD error;
    std::wstring message;
    WorkerError(DWORD code, std::wstring text) : error(code), message(std::move(text)) {}
};

[[noreturn]] void Fail(DWORD error, const std::wstring& message) {
    throw WorkerError(error, message);
}

bool UsesSourceCore() {
    return std::string_view(le::core::CandidateVersion).rfind("source-", 0) == 0;
}

void CheckCoreExit(DWORD exitCode, std::uint32_t flags, bool initializationReporting = UsesSourceCore()) {
    if (initializationReporting && (exitCode & 0xffff0000u) == 0xe04d0000u) {
        const auto error = exitCode & 0xffffu;
        Fail(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error,
            L"Locale Emulator core initialization failed (Windows error " + std::to_wstring(error) + L"). "
            L"The application was stopped to prevent execution with incomplete emulation.");
    }
    if ((flags & le::wire::RegionPatch) != 0 && (exitCode & 0xffff0000u) == 0xe04c0000u) {
        const auto error = exitCode & 0xffffu;
        Fail(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error,
            L"The region patch could not be initialized (Windows error " + std::to_wstring(error) + L").");
    }
}

bool ReadExact(HANDLE pipe, void* destination, DWORD size) {
    auto* bytes = static_cast<std::uint8_t*>(destination);
    DWORD position = 0;
    while (position < size) {
        DWORD read = 0;
        const auto success = ReadFile(pipe, bytes + position, size - position, &read, nullptr);
        if ((!success && GetLastError() != ERROR_MORE_DATA) || read == 0) return false;
        position += read;
    }
    return true;
}

bool WriteExact(HANDLE pipe, const void* source, DWORD size) {
    const auto* bytes = static_cast<const std::uint8_t*>(source);
    DWORD position = 0;
    while (position < size) {
        DWORD written = 0;
        if (!WriteFile(pipe, bytes + position, size - position, &written, nullptr) || written == 0)
            return false;
        position += written;
    }
    return true;
}

bool Send(HANDLE pipe, le::wire::Kind kind, const std::vector<std::uint8_t>& payload) {
    const auto size = static_cast<DWORD>(payload.size());
    const auto header = le::wire::MakeHeader(kind, size);
    return WriteExact(pipe, header.data(), static_cast<DWORD>(header.size())) &&
        WriteExact(pipe, payload.data(), size);
}

void SendFailure(HANDLE pipe, DWORD error, const std::wstring& message) noexcept {
    try {
        std::vector<std::uint8_t> payload;
        le::wire::Put32(payload, error);
        le::wire::PutString(payload, message);
        Send(pipe, le::wire::Kind::Failed, payload);
    } catch (...) {
        // A broken pipe or allocation failure must not alter the target's lifetime.
    }
}

struct Frame {
    le::wire::Kind kind;
    std::vector<std::uint8_t> payload;
};

Frame ReadFrame(HANDLE pipe) {
    std::vector<std::uint8_t> headerBytes(le::wire::HeaderSize);
    if (!ReadExact(pipe, headerBytes.data(), static_cast<DWORD>(headerBytes.size())))
        Fail(ERROR_BROKEN_PIPE, L"The launcher disconnected before sending a request.");
    const auto header = le::wire::ParseHeader(headerBytes);
    std::vector<std::uint8_t> payload(header.payloadBytes);
    if (!ReadExact(pipe, payload.data(), header.payloadBytes))
        Fail(ERROR_BROKEN_PIPE, L"The launcher disconnected during the request.");
    return {header.kind, std::move(payload)};
}

Handle ConnectPipe(const std::wstring& name, DWORD parentPid) {
    if (name.empty() || name.size() > 128 ||
        name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
        std::wstring::npos)
        Fail(ERROR_INVALID_NAME, L"Invalid local worker pipe name.");
    const auto path = L"\\\\.\\pipe\\" + name;
    constexpr DWORD pipeFlags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
    auto raw = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, pipeFlags, nullptr);
    if (raw == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (!WaitNamedPipeW(path.c_str(), 5000))
            Fail(GetLastError(), L"The launcher pipe is busy.");
        raw = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, pipeFlags, nullptr);
    }
    Handle pipe(raw);
    if (!pipe.valid()) Fail(GetLastError(), L"Could not connect to the launcher pipe.");
    ULONG actualServer = 0;
    if (!GetNamedPipeServerProcessId(pipe.get(), &actualServer))
        Fail(GetLastError(), L"Could not verify the launcher pipe server.");
    if (actualServer != parentPid)
        Fail(ERROR_ACCESS_DENIED, L"The worker pipe does not belong to its launcher.");
    if (!SetHandleInformation(pipe.get(), HANDLE_FLAG_INHERIT, 0))
        Fail(GetLastError(), L"Could not prevent inheritance of the worker pipe.");
    return pipe;
}

std::wstring ExecutableDirectory() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) Fail(GetLastError(), L"Could not determine the worker directory.");
        if (length < buffer.size()) {
            const std::wstring path(buffer.data(), length);
            const auto separator = path.find_last_of(L"\\/");
            if (separator == std::wstring::npos)
                Fail(ERROR_INVALID_NAME, L"Invalid worker executable path.");
            return path.substr(0, separator);
        }
        if (buffer.size() >= 32768) Fail(ERROR_FILENAME_EXCED_RANGE, L"Worker path is too long.");
        buffer.resize(std::min<std::size_t>(32768, buffer.size() * 2));
    }
}

Handle OpenReadOnly(const std::wstring& path) {
    // Hold this read-only handle until launch finishes to prevent replacement between hashing and loading.
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file.valid()) Fail(GetLastError(), L"Could not read " + path);
    return file;
}

std::vector<std::uint8_t> ReadSmallFile(HANDLE file, DWORD maximumSize) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) Fail(GetLastError(), L"Could not determine file size.");
    if (size.QuadPart < 0 || size.QuadPart > maximumSize)
        Fail(ERROR_INVALID_DATA, L"The core hash manifest is too large.");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    if (!ReadExact(file, bytes.data(), static_cast<DWORD>(bytes.size())))
        Fail(ERROR_READ_FAULT, L"Could not read the core hash manifest.");
    return bytes;
}

using Digest = std::array<std::uint8_t, 32>;
int HexDigit(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::array<Digest, 2> ParseManifest(const std::vector<std::uint8_t>& bytes) {
    if (std::find(bytes.begin(), bytes.end(), 0) != bytes.end())
        Fail(ERROR_INVALID_DATA, L"Invalid core hash manifest.");
    const std::string text(bytes.begin(), bytes.end());
    std::istringstream input(text);
    std::array<Digest, 2> digests{};
    std::array<bool, 2> present{};
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line.size() <= 65 || (line[64] != ' ' && line[64] != '\t'))
            Fail(ERROR_INVALID_DATA, L"Invalid core hash manifest line.");
        const auto filenameStart = line.find_first_not_of(" \t", 64);
        if (filenameStart == std::string::npos)
            Fail(ERROR_INVALID_DATA, L"Missing filename in the core hash manifest.");
        auto name = line.substr(filenameStart);
        if (name.front() == '*') name.erase(0, 1);
        const auto index = name == "LoaderDll.dll" ? 0 : name == "LocaleEmulator.dll" ? 1 : -1;
        if (index < 0 || present[static_cast<std::size_t>(index)])
            Fail(ERROR_INVALID_DATA, L"Unexpected or duplicate file in the core hash manifest.");
        auto& digest = digests[static_cast<std::size_t>(index)];
        for (std::size_t i = 0; i < digest.size(); ++i) {
            const auto high = HexDigit(line[i * 2]);
            const auto low = HexDigit(line[i * 2 + 1]);
            if (high < 0 || low < 0) Fail(ERROR_INVALID_DATA, L"Invalid SHA-256 in core manifest.");
            digest[i] = static_cast<std::uint8_t>((high << 4) | low);
        }
        present[static_cast<std::size_t>(index)] = true;
    }
    if (!present[0] || !present[1])
        Fail(ERROR_INVALID_DATA, L"The core manifest must contain both core DLLs.");
    return digests;
}

Digest Sha256(HANDLE file) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not initialize SHA-256 verification.");
    struct AlgorithmOwner {
        BCRYPT_ALG_HANDLE value;
        ~AlgorithmOwner() { BCryptCloseAlgorithmProvider(value, 0); }
    } algorithmOwner{algorithm};
    DWORD objectSize = 0, resultSize = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectSize),
        sizeof(objectSize), &resultSize, 0) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not initialize the SHA-256 state.");
    std::vector<std::uint8_t> object(objectSize);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, object.data(), objectSize, nullptr, 0, 0) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not initialize SHA-256 hashing.");
    struct HashOwner {
        BCRYPT_HASH_HANDLE value;
        ~HashOwner() { BCryptDestroyHash(value); }
    } hashOwner{hash};
    std::array<std::uint8_t, 65536> buffer{};
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            Fail(GetLastError(), L"Could not read a core DLL for verification.");
        if (read == 0) break;
        if (BCryptHashData(hash, buffer.data(), read, 0) < 0)
            Fail(ERROR_GEN_FAILURE, L"Could not hash a core DLL.");
    }
    Digest digest{};
    if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not finish SHA-256 verification.");
    return digest;
}

void Seek(HANDLE file, LONGLONG offset) {
    LARGE_INTEGER position{};
    position.QuadPart = offset;
    if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN))
        Fail(GetLastError(), L"Could not inspect a PE image.");
}

void ValidateX86Image(HANDLE file, bool requireDll) {
    Seek(file, 0);
    IMAGE_DOS_HEADER dos{};
    if (!ReadExact(file, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > 1048576)
        Fail(ERROR_BAD_EXE_FORMAT, L"Invalid executable image.");
    Seek(file, dos.e_lfanew);
    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    if (!ReadExact(file, &signature, sizeof(signature)) || signature != IMAGE_NT_SIGNATURE ||
        !ReadExact(file, &header, sizeof(header)) || header.Machine != IMAGE_FILE_MACHINE_I386 ||
        ((header.Characteristics & IMAGE_FILE_DLL) != 0) != requireDll)
        Fail(ERROR_BAD_EXE_FORMAT, L"This worker only supports x86 applications and core DLLs.");
}

bool IsAbsolute(const std::wstring& path) {
    return path.size() >= 3 && ((path[0] == L'\\' && path[1] == L'\\') ||
        (((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
            path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')));
}

le::core::TimeZone ResolveTimeZone(const std::wstring& id) {
    for (DWORD index = 0;; ++index) {
        DYNAMIC_TIME_ZONE_INFORMATION info{};
        const auto status = EnumDynamicTimeZoneInformation(index, &info);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) Fail(status, L"Could not enumerate Windows time zones.");
        if (CompareStringOrdinal(info.TimeZoneKeyName, -1, id.c_str(), -1, TRUE) != CSTR_EQUAL)
            continue;
        le::core::TimeZone result{};
        result.bias = info.Bias;
        result.standardBias = info.StandardBias;
        // Preserve LE 2.5: standard-time emulation, no DST transitions or daylight bias.
        std::wmemcpy(result.standardName, info.StandardName, 32);
        std::wmemcpy(result.daylightName, info.StandardName, 32);
        return result;
    }
    Fail(ERROR_INVALID_PARAMETER, L"Unknown Windows time-zone ID: " + id);
}

struct RegistryValue {
    std::uint64_t root;
    std::wstring key, name, value;
    std::uint32_t type = REG_SZ;
};

std::wstring HexLocale(std::uint32_t lcid) {
    wchar_t buffer[9]{};
    swprintf_s(buffer, L"%08X", lcid);
    return buffer;
}

std::vector<RegistryValue> RegistryValues(const le::wire::Request& request) {
    if ((request.flags & le::wire::RedirectRegistry) == 0) return {};
    constexpr std::uint64_t LocalMachine = 0x80000002;
    constexpr std::uint64_t CurrentUser = 0x80000001;
    const std::wstring key = L"System\\CurrentControlSet\\Control\\Nls\\CodePage";
    // Retain the existing profile's redirection keys and formats, including CodePage/Default.
    std::vector<RegistryValue> values{
        {LocalMachine, key, L"InstallLanguage", std::to_wstring(request.localeId)},
        {LocalMachine, key, L"Default", std::to_wstring(request.localeId)},
        {LocalMachine, key, L"OEMCP", std::to_wstring(request.oem)},
        {LocalMachine, key, L"ACP", std::to_wstring(request.ansi)}
    };
    if ((request.flags & le::wire::AdvancedRedirection) != 0) {
        std::wstring terminatedLocale = request.localeName;
        terminatedLocale.push_back(L'\0');
        values.push_back({CurrentUser, L"Control Panel\\International", L"Locale", HexLocale(request.localeId)});
        values.push_back({CurrentUser, L"Control Panel\\International", L"LocaleName", terminatedLocale});
        values.push_back({CurrentUser, L"Control Panel\\Desktop", L"PreferredUILanguages", terminatedLocale, REG_MULTI_SZ});
        values.push_back({CurrentUser, L"Control Panel\\Desktop\\MuiCached", L"MachinePreferredUILanguages", terminatedLocale, REG_MULTI_SZ});
    }
    return values;
}

std::uint64_t AppendString(std::vector<std::uint8_t>& bytes, const std::wstring& value) {
    const auto offset = static_cast<std::uint64_t>(bytes.size());
    for (const auto ch : value) le::wire::Put16(bytes, static_cast<std::uint16_t>(ch));
    le::wire::Put16(bytes, 0);
    return offset;
}

std::vector<std::uint8_t> BuildEnvironment(const le::wire::Request& request) {
    if (!IsValidCodePage(request.ansi) || !IsValidCodePage(request.oem) || request.charset > 255 ||
        !IsValidLocale(request.localeId, LCID_SUPPORTED))
        Fail(ERROR_INVALID_PARAMETER, L"Invalid Windows locale or code-page information.");
    const auto values = RegistryValues(request);
    le::core::EnvironmentHeader header{};
    header.ansiCodePage = request.ansi;
    header.oemCodePage = request.oem;
    header.localeId = request.localeId;
    header.defaultCharset = request.charset;
    // The rebuilt core preserves the LEB layout and uses bit 1 for region patches.
    header.hookUiLanguageApi = ((request.flags & le::wire::HookUi) != 0 ? 1u : 0u) |
        ((request.flags & le::wire::RegionPatch) != 0 ? 2u : 0u);
    header.timeZone = ResolveTimeZone(request.timeZoneId);
    header.numberOfRegistryRedirectionEntries = values.size();
    std::vector<std::uint8_t> bytes(sizeof(header) + values.size() * sizeof(le::core::RegistryRedirection64));
    std::memcpy(bytes.data(), &header, sizeof(header));
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& value = values[i];
        le::core::RegistryRedirection64 entry{};
        auto& original = entry.original;
        original.root = value.root;
        original.dataType = value.type;
        original.subKey.buffer = AppendString(bytes, value.key);
        original.subKey.length = static_cast<std::uint16_t>(value.key.size() * sizeof(wchar_t));
        original.subKey.maximumLength = original.subKey.length;
        original.valueName.buffer = AppendString(bytes, value.name);
        original.valueName.length = static_cast<std::uint16_t>(value.name.size() * sizeof(wchar_t));
        original.valueName.maximumLength = original.valueName.length;
        original.data = AppendString(bytes, value.value);
        original.dataSize = value.value.size() * sizeof(wchar_t);
        entry.redirected = original;
        std::memcpy(bytes.data() + sizeof(header) + i * sizeof(entry), &entry, sizeof(entry));
    }
    return bytes;
}

struct RedirectedLaunch {
    std::array<std::uint64_t, 3> streams;
    std::uint32_t consoleMask;
    le::wire::Request request;
};

RedirectedLaunch ParseRedirected(const std::vector<std::uint8_t>& payload) {
    le::wire::Reader reader(payload);
    std::array<std::uint64_t, 3> streams{reader.Get64(), reader.Get64(), reader.Get64()};
    const auto consoleMask = reader.Get32();
    if (consoleMask > 7) Fail(ERROR_INVALID_DATA, L"Invalid standard-stream console mask.");
    return {streams, consoleMask, le::wire::ParseRequest({payload.begin() + 28, payload.end()})};
}

std::vector<std::uint8_t> EncodeRedirected(const le::wire::Request& request, const std::array<Handle, 3>& streams) {
    std::vector<std::uint8_t> payload;
    for (const auto& stream : streams) le::wire::Put64(payload, reinterpret_cast<std::uintptr_t>(stream.get()));
    std::uint32_t consoleMask = 0;
    for (std::size_t index = 0; index < streams.size(); ++index) {
        DWORD mode = 0;
        if (GetConsoleMode(streams[index].get(), &mode)) consoleMask |= 1u << index;
    }
    le::wire::Put32(payload, consoleMask);
    for (const auto value : {request.ansi, request.oem, request.localeId, request.charset, request.flags}) le::wire::Put32(payload, value);
    for (const auto& value : {request.application, request.commandLine, request.directory, request.localeName, request.timeZoneId})
        le::wire::PutString(payload, value);
    if (payload.size() > le::wire::MaxPayload) Fail(ERROR_INVALID_DATA, L"Redirected launch request is too large.");
    return payload;
}

class ScopedDebugPrivilege {
    Handle token_;
    TOKEN_PRIVILEGES previous_{};
    bool changed_ = false;
public:
    ~ScopedDebugPrivilege() { Restore(); }
    bool Enable() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &token)) return false;
        token_ = Handle(token);
        TOKEN_PRIVILEGES desired{};
        desired.PrivilegeCount = 1;
        if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &desired.Privileges[0].Luid)) return false;
        desired.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        DWORD previousBytes = sizeof(previous_);
        SetLastError(ERROR_SUCCESS);
        const auto success = AdjustTokenPrivileges(token_.get(), FALSE, &desired, sizeof(previous_), &previous_, &previousBytes);
        const auto error = GetLastError();
        changed_ = success && previous_.PrivilegeCount != 0;
        return success && error == ERROR_SUCCESS;
    }
    bool Restore() noexcept {
        if (!changed_) return true;
        SetLastError(ERROR_SUCCESS);
        if (!AdjustTokenPrivileges(token_.get(), FALSE, &previous_, 0, nullptr, nullptr) || GetLastError() != ERROR_SUCCESS)
            return false;
        changed_ = false;
        return true;
    }
};

std::vector<std::uint8_t> PrivilegeSnapshot() {
    HANDLE tokenRaw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tokenRaw))
        Fail(GetLastError(), L"Could not inspect privileges for the contract test.");
    Handle token(tokenRaw);
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenPrivileges, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    if (!GetTokenInformation(token.get(), TokenPrivileges, bytes.data(), size, &size))
        Fail(GetLastError(), L"Could not inspect privileges for the contract test.");
    bytes.resize(size);
    return bytes;
}

void TestPrivilegeRestoration() {
    const auto before = PrivilegeSnapshot();
    {
        ScopedDebugPrivilege privilege;
        // Limited tokens may not contain SeDebugPrivilege. Both paths must preserve state.
        privilege.Enable();
        if (!privilege.Restore()) Fail(GetLastError(), L"Privilege restoration contract test failed.");
    }
    if (before != PrivilegeSnapshot())
        throw std::runtime_error("Debug privilege state was not restored.");
}

Handle OpenAuthenticatedParent(DWORD sourcePid) {
    Handle source(OpenProcess(PROCESS_DUP_HANDLE, FALSE, sourcePid));
    if (source.valid()) return source;
    const auto error = GetLastError();
    if (error != ERROR_ACCESS_DENIED)
        Fail(error, L"Could not open the authenticated parent for standard-handle duplication.");
    // Only this authenticated pipe peer is opened, and privileges are restored before duplication.
    ScopedDebugPrivilege privilege;
    if (!privilege.Enable())
        Fail(ERROR_ACCESS_DENIED, L"Could not open the authenticated parent; SeDebugPrivilege is unavailable.");
    source = Handle(OpenProcess(PROCESS_DUP_HANDLE, FALSE, sourcePid));
    const auto retryError = GetLastError();
    if (!privilege.Restore())
        Fail(GetLastError(), L"Could not restore privileges after opening the authenticated parent.");
    if (!source.valid())
        Fail(retryError, L"Could not open the authenticated parent for standard-handle duplication.");
    return source;
}

std::array<Handle, 3> DuplicateStreams(DWORD sourcePid, const std::array<std::uint64_t, 3>& sourceHandles,
    std::uint32_t consoleMask) {
    auto source = OpenAuthenticatedParent(sourcePid);
    std::array<Handle, 3> streams;
    for (std::size_t index = 0; index < streams.size(); ++index) {
        const auto original = sourceHandles[index];
        const auto access = index == 0 ? GENERIC_READ : GENERIC_WRITE;
        HANDLE copy = nullptr;
        if (original == 0 || original == std::numeric_limits<std::uint64_t>::max()) {
            copy = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        } else if (!DuplicateHandle(source.get(), reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(original)),
            GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            const auto duplicateError = GetLastError();
            if ((consoleMask & (1u << index)) == 0)
                Fail(duplicateError, L"Could not duplicate a redirected pipe or file stream.");
            // Only explicitly console-marked streams may use the parent's attached console.
            copy = CreateFileW(index == 0 ? L"CONIN$" : L"CONOUT$", access,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        streams[index] = Handle(copy);
        if (!streams[index].valid()) Fail(GetLastError(), L"Could not duplicate a requested standard stream.");
    }
    return streams;
}

struct PrivatePipe {
    std::wstring name;
    Handle handle;
};

PrivatePipe CreatePrivatePipe() {
    HANDLE tokenRaw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tokenRaw))
        Fail(GetLastError(), L"Could not secure the bridge pipe.");
    Handle token(tokenRaw);
    DWORD tokenSize = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &tokenSize);
    std::vector<std::uint8_t> tokenData(tokenSize);
    if (!GetTokenInformation(token.get(), TokenUser, tokenData.data(), tokenSize, &tokenSize))
        Fail(GetLastError(), L"Could not identify the bridge pipe owner.");
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(tokenData.data())->User.Sid);
    PACL acl = nullptr;
    const auto aclStatus = SetEntriesInAclW(1, &access, nullptr, &acl);
    if (aclStatus != ERROR_SUCCESS) Fail(aclStatus, L"Could not secure the bridge pipe ACL.");
    struct AclOwner { PACL value; ~AclOwner() { LocalFree(value); } } aclOwner{acl};
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE))
        Fail(GetLastError(), L"Could not secure the bridge pipe descriptor.");
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    std::array<std::uint8_t, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not create the bridge pipe name.");
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring name = L"LEWorker-Bridge-";
    for (const auto byte : random) { name.push_back(hex[byte >> 4]); name.push_back(hex[byte & 15]); }
    const auto path = L"\\\\.\\pipe\\" + name;
    Handle pipe(CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 30000, &attributes));
    if (!pipe.valid()) Fail(GetLastError(), L"Could not create the bridge pipe.");
    return {std::move(name), std::move(pipe)};
}

DWORD Remaining(ULONGLONG deadline) {
    if (deadline == std::numeric_limits<ULONGLONG>::max()) return INFINITE;
    const auto now = GetTickCount64();
    return now >= deadline ? 0 : static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, MAXDWORD - 1));
}

void FinishOverlapped(HANDLE pipe, OVERLAPPED& operation, ULONGLONG deadline, DWORD& transferred,
    HANDLE startingProcess = nullptr, std::uint32_t flags = 0) {
    const HANDLE waiting[] = {operation.hEvent, startingProcess};
    const auto waited = startingProcess == nullptr ? WaitForSingleObject(operation.hEvent, Remaining(deadline)) :
        WaitForMultipleObjects(2, waiting, FALSE, Remaining(deadline));
    if (waited != WAIT_OBJECT_0) {
        const auto waitError = waited == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
        CancelIoEx(pipe, &operation);
        DWORD discarded = 0;
        GetOverlappedResult(pipe, &operation, &discarded, TRUE);
        if (startingProcess != nullptr && waited == WAIT_OBJECT_0 + 1) {
            DWORD exitCode = 0;
            if (!GetExitCodeProcess(startingProcess, &exitCode)) Fail(GetLastError(), L"Could not read the bridge startup failure.");
            CheckCoreExit(exitCode, flags);
            Fail(ERROR_PROCESS_ABORTED, L"The bridge exited before connecting (exit code " + std::to_wstring(exitCode) + L").");
        }
        Fail(waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : waitError, L"The bridge did not finish starting within 30 seconds.");
    }
    if (!GetOverlappedResult(pipe, &operation, &transferred, FALSE))
        Fail(GetLastError(), L"The bridge pipe disconnected.");
}

void TransferPrivate(HANDLE pipe, void* data, DWORD size, bool write, ULONGLONG deadline) {
    DWORD offset = 0;
    auto* bytes = static_cast<std::uint8_t*>(data);
    while (offset < size) {
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event.valid()) Fail(GetLastError(), L"Could not monitor the bridge pipe.");
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        DWORD transferred = 0;
        const auto success = write ? WriteFile(pipe, bytes + offset, size - offset, &transferred, &operation) :
            ReadFile(pipe, bytes + offset, size - offset, &transferred, &operation);
        if (!success && GetLastError() != ERROR_IO_PENDING)
            Fail(GetLastError(), L"The bridge pipe disconnected.");
        FinishOverlapped(pipe, operation, deadline, transferred);
        if (transferred == 0) Fail(ERROR_BROKEN_PIPE, L"The bridge pipe disconnected.");
        offset += transferred;
    }
}

void ConnectPrivate(HANDLE pipe, DWORD expectedPid, ULONGLONG deadline, HANDLE startingProcess, std::uint32_t flags) {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event.valid()) Fail(GetLastError(), L"Could not monitor bridge startup.");
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    if (!ConnectNamedPipe(pipe, &operation)) {
        const auto error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            DWORD ignored = 0;
            FinishOverlapped(pipe, operation, deadline, ignored, startingProcess, flags);
        } else if (error != ERROR_PIPE_CONNECTED) Fail(error, L"Could not connect to the bridge.");
    }
    ULONG client = 0;
    if (!GetNamedPipeClientProcessId(pipe, &client) || client != expectedPid)
        Fail(ERROR_ACCESS_DENIED, L"The bridge pipe client does not match the core-created worker.");
}

void SendPrivate(HANDLE pipe, le::wire::Kind kind, std::vector<std::uint8_t> payload, ULONGLONG deadline) {
    auto header = le::wire::MakeHeader(kind, static_cast<DWORD>(payload.size()));
    TransferPrivate(pipe, header.data(), static_cast<DWORD>(header.size()), true, deadline);
    TransferPrivate(pipe, payload.data(), static_cast<DWORD>(payload.size()), true, deadline);
}

Frame ReadPrivate(HANDLE pipe, ULONGLONG deadline) {
    std::vector<std::uint8_t> headerBytes(le::wire::HeaderSize);
    TransferPrivate(pipe, headerBytes.data(), static_cast<DWORD>(headerBytes.size()), false, deadline);
    const auto header = le::wire::ParseHeader(headerBytes);
    std::vector<std::uint8_t> payload(header.payloadBytes);
    TransferPrivate(pipe, payload.data(), header.payloadBytes, false, deadline);
    return {header.kind, std::move(payload)};
}

bool RunBridge(HANDLE pipe, DWORD parentPid, const RedirectedLaunch& redirected) {
    const auto& request = redirected.request;
    if (!IsAbsolute(request.application) || (!request.directory.empty() && !IsAbsolute(request.directory)))
        Fail(ERROR_INVALID_NAME, L"The target application paths must be absolute.");
    {
        const auto target = OpenReadOnly(request.application);
        ValidateX86Image(target.get(), false);
    }
    auto streams = DuplicateStreams(parentPid, redirected.streams, redirected.consoleMask);
    std::array<HANDLE, 3> inherited{};
    for (std::size_t index = 0; index < streams.size(); ++index) {
        if (!SetHandleInformation(streams[index].get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
            Fail(GetLastError(), L"Could not prepare a standard handle for the target.");
        inherited[index] = streams[index].get();
    }
    SIZE_T attributeBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<std::uint8_t> attributeData(attributeBytes);
    auto* list = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributeData.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &attributeBytes))
        Fail(GetLastError(), L"Could not restrict target handle inheritance.");
    struct AttributeOwner { PPROC_THREAD_ATTRIBUTE_LIST value; ~AttributeOwner() { DeleteProcThreadAttributeList(value); } } attributes{list};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
        sizeof(inherited), nullptr, nullptr)) Fail(GetLastError(), L"Could not restrict target handle inheritance.");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = inherited[0];
    startup.StartupInfo.hStdOutput = inherited[1];
    startup.StartupInfo.hStdError = inherited[2];
    startup.lpAttributeList = list;
    PROCESS_INFORMATION information{};
    std::vector<wchar_t> command(request.commandLine.begin(), request.commandLine.end());
    command.push_back(L'\0');
    const auto creationFlags = EXTENDED_STARTUPINFO_PRESENT |
        ((request.flags & le::wire::Suspended) != 0 ? CREATE_SUSPENDED : 0) |
        (GetConsoleWindow() == nullptr ? CREATE_NO_WINDOW : 0);
    const auto started = CreateProcessW(request.application.c_str(), command.data(), nullptr, nullptr, TRUE,
        creationFlags,
        nullptr, request.directory.empty() ? nullptr : request.directory.c_str(), &startup.StartupInfo, &information);
    const auto error = GetLastError();
    Handle process(information.hProcess), thread(information.hThread);
    std::vector<std::uint8_t> payload;
    // Match the pinned core's conversion of CreateProcessInternalW failures to NTSTATUS.
    const auto status = started ? 0u : 0xc0070000u | (error & 0xffffu);
    le::wire::Put32(payload, status);
    le::wire::Put32(payload, started ? information.dwProcessId : 0);
    Send(pipe, le::wire::Kind::Started, payload);
    if (!started) return false;
    if (WaitForSingleObject(process.get(), INFINITE) != WAIT_OBJECT_0)
        Fail(GetLastError(), L"Could not wait for the redirected target.");
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode)) Fail(GetLastError(), L"Could not read the redirected target exit code.");
    CheckCoreExit(exitCode, request.flags);
    payload.clear(); le::wire::Put32(payload, exitCode);
    Send(pipe, le::wire::Kind::Completed, payload);
    return true;
}

bool Launch(HANDLE pipe, const le::wire::Request& request, DWORD parentPid,
    const std::array<std::uint64_t, 3>* redirectedStreams = nullptr, std::uint32_t consoleMask = 0) {
    if (!IsAbsolute(request.application) || (!request.directory.empty() && !IsAbsolute(request.directory)))
        Fail(ERROR_INVALID_NAME, L"The application and working directory must be absolute paths.");
    {
        const auto target = OpenReadOnly(request.application);
        ValidateX86Image(target.get(), false);
    }
    auto environment = BuildEnvironment(request);
    const auto directory = ExecutableDirectory();
    const auto manifest = OpenReadOnly(directory + L"\\core.sha256");
    const auto expected = ParseManifest(ReadSmallFile(manifest.get(), 8192));
    const std::string pinnedManifest = std::string(le::core::LoaderSha256) + "  LoaderDll.dll\n" +
        le::core::EmulatorSha256 + "  LocaleEmulator.dll\n";
    const auto pinned = ParseManifest({pinnedManifest.begin(), pinnedManifest.end()});
    if (expected != pinned)
        Fail(ERROR_CRC, L"The core hash manifest does not match this worker's reviewed build pins.");
    const auto loaderPath = directory + L"\\LoaderDll.dll";
    const auto emulatorPath = directory + L"\\LocaleEmulator.dll";
    const auto loaderFile = OpenReadOnly(loaderPath);
    const auto emulatorFile = OpenReadOnly(emulatorPath);
    if (Sha256(loaderFile.get()) != pinned[0] || Sha256(emulatorFile.get()) != pinned[1])
        Fail(ERROR_CRC, L"Core DLL verification failed. Repair the Locale Emulator installation.");
    ValidateX86Image(loaderFile.get(), true);
    ValidateX86Image(emulatorFile.get(), true);
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32))
        Fail(GetLastError(), L"Could not restrict native DLL searching.");
    const auto loader = LoadLibraryExW(loaderPath.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (loader == nullptr) Fail(GetLastError(), L"Could not load the verified native loader.");
    // The core installs process-wide hooks; retain its modules until this one-shot worker exits.
    const auto createProcess = reinterpret_cast<le::core::CreateProcessFunction>(GetProcAddress(loader, "LeCreateProcess"));
    if (createProcess == nullptr) Fail(GetLastError(), L"The core does not export LeCreateProcess.");
    using CoreCapabilities = DWORD(WINAPI*)();
    const auto getCapabilities = reinterpret_cast<CoreCapabilities>(GetProcAddress(loader, "LeGetCoreCapabilities"));
    const auto capabilities = getCapabilities == nullptr ? 0u : getCapabilities();
    if (UsesSourceCore() && (capabilities & 2u) == 0)
        Fail(ERROR_NOT_SUPPORTED, L"The source-built core cannot report initialization failures. Repair or update the installation.");
    if ((request.flags & le::wire::RegionPatch) != 0 && (capabilities & 1u) == 0)
        Fail(ERROR_NOT_SUPPORTED, L"Region patches require the source-built Locale Emulator core. Repair or update the installation.");
    if (redirectedStreams != nullptr) {
        auto streams = DuplicateStreams(parentPid, *redirectedStreams, consoleMask);
        auto privatePipe = CreatePrivatePipe();
        const auto deadline = GetTickCount64() + 30000;
        std::array<wchar_t, 32768> selfPath{};
        const auto selfLength = GetModuleFileNameW(nullptr, selfPath.data(), static_cast<DWORD>(selfPath.size()));
        if (selfLength == 0 || selfLength >= selfPath.size()) Fail(ERROR_INVALID_NAME, L"Could not locate the bridge executable.");
        const std::wstring self(selfPath.data(), selfLength);
        const auto executableLock = OpenReadOnly(self);
        auto command = L"\"" + self + L"\" --bridge --pipe " + privatePipe.name + L" --parent-pid " + std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW bridgeStartup{};
        bridgeStartup.cb = sizeof(bridgeStartup);
        le::core::ProcessInformation bridgeInfo{};
        const auto bridgeStatus = createProcess(reinterpret_cast<le::core::EnvironmentHeader*>(environment.data()),
            self.c_str(), command.data(), directory.c_str(), 0, &bridgeStartup, &bridgeInfo,
            nullptr, nullptr, nullptr, nullptr);
        Handle bridgeProcess(bridgeInfo.process), bridgeThread(bridgeInfo.thread);
        if (bridgeStatus < 0) {
            std::vector<std::uint8_t> failedStart;
            le::wire::Put32(failedStart, static_cast<std::uint32_t>(bridgeStatus)); le::wire::Put32(failedStart, 0);
            Send(pipe, le::wire::Kind::Started, failedStart);
            return false;
        }
        ConnectPrivate(privatePipe.handle.get(), bridgeInfo.processId, deadline, bridgeProcess.get(), request.flags);
        SendPrivate(privatePipe.handle.get(), le::wire::Kind::RedirectedRequest, EncodeRedirected(request, streams), deadline);
        const auto actualStart = ReadPrivate(privatePipe.handle.get(), deadline);
        if (actualStart.kind != le::wire::Kind::Started && actualStart.kind != le::wire::Kind::Failed)
            Fail(ERROR_INVALID_DATA, L"The bridge returned an invalid start response.");
        Send(pipe, actualStart.kind, actualStart.payload);
        bool bridgeSucceeded = actualStart.kind != le::wire::Kind::Failed;
        if (actualStart.kind == le::wire::Kind::Started && actualStart.payload.size() != 8)
            Fail(ERROR_INVALID_DATA, L"The bridge returned an invalid start result.");
        if (actualStart.kind == le::wire::Kind::Started && actualStart.payload.size() == 8) {
            le::wire::Reader statusReader(actualStart.payload);
            if (static_cast<std::int32_t>(statusReader.Get32()) >= 0) {
                const auto completion = ReadPrivate(privatePipe.handle.get(), std::numeric_limits<ULONGLONG>::max());
                if (completion.kind != le::wire::Kind::Completed && completion.kind != le::wire::Kind::Failed)
                    Fail(ERROR_INVALID_DATA, L"The bridge returned an invalid completion response.");
                Send(pipe, completion.kind, completion.payload);
                bridgeSucceeded = completion.kind != le::wire::Kind::Failed;
            } else {
                bridgeSucceeded = false;
            }
        }
        if (WaitForSingleObject(bridgeProcess.get(), INFINITE) != WAIT_OBJECT_0)
            Fail(GetLastError(), L"Could not wait for the bridge process.");
        return bridgeSucceeded;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    le::core::ProcessInformation information{};
    std::vector<wchar_t> commandLine(request.commandLine.begin(), request.commandLine.end());
    commandLine.push_back(L'\0');
    const auto status = createProcess(reinterpret_cast<le::core::EnvironmentHeader*>(environment.data()),
        request.application.c_str(), commandLine.data(),
        request.directory.empty() ? nullptr : request.directory.c_str(),
        (request.flags & le::wire::Suspended) != 0 ? CREATE_SUSPENDED : 0,
        &startup, &information, nullptr, nullptr, nullptr, nullptr);
    Handle process(information.process);
    Handle thread(information.thread);
    std::vector<std::uint8_t> started;
    le::wire::Put32(started, static_cast<std::uint32_t>(status));
    le::wire::Put32(started, status >= 0 ? information.processId : 0);
    Send(pipe, le::wire::Kind::Started, started);
    if (status < 0) return false;
    if (!process.valid()) Fail(ERROR_INVALID_HANDLE, L"The core returned no target process handle.");
    // Deliberately also wait for suspended targets. A debugger controls their resume/termination.
    // A lost IPC connection never terminates the target or resumes a suspended process.
    if (WaitForSingleObject(process.get(), INFINITE) != WAIT_OBJECT_0)
        Fail(GetLastError(), L"Could not wait for the target process.");
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode))
        Fail(GetLastError(), L"Could not read the target process exit code.");
    CheckCoreExit(exitCode, request.flags);
    std::vector<std::uint8_t> completed;
    le::wire::Put32(completed, exitCode);
    Send(pipe, le::wire::Kind::Completed, completed);
    return true;
}

DWORD ParsePid(const wchar_t* text) {
    if (*text == L'\0') Fail(ERROR_INVALID_PARAMETER, L"Missing launcher PID.");
    std::uint64_t result = 0;
    for (const auto* position = text; *position != L'\0'; ++position) {
        if (*position < L'0' || *position > L'9') Fail(ERROR_INVALID_PARAMETER, L"Invalid launcher PID.");
        result = result * 10 + static_cast<unsigned>(*position - L'0');
        if (result > std::numeric_limits<DWORD>::max())
            Fail(ERROR_INVALID_PARAMETER, L"Invalid launcher PID.");
    }
    if (result == 0) Fail(ERROR_INVALID_PARAMETER, L"Invalid launcher PID.");
    return static_cast<DWORD>(result);
}

int SelfTest() {
    try {
        const auto expectInvalid = [](auto action) {
            try { action(); } catch (const std::invalid_argument&) { return; }
            throw std::runtime_error("Malformed protocol was accepted.");
        };
        const auto header = le::wire::MakeHeader(le::wire::Kind::Request, 42);
        if (header.size() != 12 || le::wire::ParseHeader(header).payloadBytes != 42)
            throw std::runtime_error("Header roundtrip failed.");
        auto wrongVersion = header;
        wrongVersion[4] = 2;
        expectInvalid([&] { le::wire::ParseHeader(wrongVersion); });
        auto oversized = header;
        oversized[8] = 1; oversized[9] = 0; oversized[10] = 16; oversized[11] = 0;
        expectInvalid([&] { le::wire::ParseHeader(oversized); });
        std::vector<std::uint8_t> payload;
        for (const auto value : {932u, 932u, 1041u, 128u, 0u}) le::wire::Put32(payload, value);
        for (const auto& value : {L"C:\\test.exe", L"\"C:\\test.exe\" \"\" 한글", L"C:\\", L"ja-JP", L"Tokyo Standard Time"})
            le::wire::PutString(payload, value);
        const auto request = le::wire::ParseRequest(payload);
        if (request.commandLine != L"\"C:\\test.exe\" \"\" 한글")
            throw std::runtime_error("UTF-16 command line changed.");
        std::vector<std::uint8_t> redirectedPayload;
        for (const auto handle : {1ull, 2ull, 3ull}) le::wire::Put64(redirectedPayload, handle);
        le::wire::Put32(redirectedPayload, 5);
        redirectedPayload.insert(redirectedPayload.end(), payload.begin(), payload.end());
        const auto redirected = ParseRedirected(redirectedPayload);
        if (redirected.consoleMask != 5 || redirected.streams[2] != 3 || redirected.request.commandLine != request.commandLine)
            throw std::runtime_error("Redirected stream descriptor changed.");
        redirectedPayload[24] = 8;
        try {
            ParseRedirected(redirectedPayload);
            throw std::runtime_error("An invalid console mask was accepted.");
        } catch (const WorkerError&) {}
        auto truncated = payload;
        truncated.pop_back();
        expectInvalid([&] { le::wire::ParseRequest(truncated); });
        auto trailing = payload;
        trailing.push_back(0);
        expectInvalid([&] { le::wire::ParseRequest(trailing); });
        auto embeddedNull = payload;
        embeddedNull[24] = 0; embeddedNull[25] = 0;
        expectInvalid([&] { le::wire::ParseRequest(embeddedNull); });
        auto unknownFlags = payload;
        unknownFlags[16] = 32;
        expectInvalid([&] { le::wire::ParseRequest(unknownFlags); });
        CheckCoreExit(0xe04c0032u, 0);
        CheckCoreExit(77, le::wire::RegionPatch);
        CheckCoreExit(0xe04d0002u, 0, false);
        for (const DWORD errorCode : std::array<DWORD, 3>{ERROR_FILE_NOT_FOUND, ERROR_NOT_ENOUGH_MEMORY, ERROR_GEN_FAILURE}) {
            try {
                CheckCoreExit(0xe04d0000u | errorCode, 0, true);
                throw std::runtime_error("A core initialization error was reported as target completion.");
            } catch (const WorkerError& error) {
                if (error.error != errorCode || error.message.find(L"core initialization failed") == std::wstring::npos)
                    throw std::runtime_error("The core initialization error lost its code or diagnostic.");
            }
        }
        try {
            CheckCoreExit(0xe04c0032u, le::wire::RegionPatch);
            throw std::runtime_error("A region initialization error was reported as target completion.");
        } catch (const WorkerError& error) {
            if (error.error != ERROR_NOT_SUPPORTED || error.message.find(L"region patch") == std::wstring::npos)
                throw std::runtime_error("The region initialization error lost its code or diagnostic.");
        }
        for (const auto flags : {0u, 2u, 7u, 16u, 17u, 23u, 31u}) {
            auto testRequest = request;
            testRequest.flags = flags;
            const auto bytes = BuildEnvironment(testRequest);
            le::core::EnvironmentHeader env{};
            std::memcpy(&env, bytes.data(), sizeof(env));
            const std::size_t count = (flags & le::wire::RedirectRegistry) == 0 ? 0 :
                (flags & le::wire::AdvancedRedirection) == 0 ? 4 : 8;
            const auto hookOptions = ((flags & le::wire::HookUi) != 0 ? 1u : 0u) | ((flags & le::wire::RegionPatch) != 0 ? 2u : 0u);
            if (env.hookUiLanguageApi != hookOptions || env.numberOfRegistryRedirectionEntries != count || env.timeZone.bias != -540 ||
                env.timeZone.daylightBias != 0 || env.timeZone.standardStart.month != 0)
                throw std::runtime_error("Environment construction failed.");
            for (std::size_t i = 0; i < count; ++i) {
                le::core::RegistryRedirection64 entry{};
                std::memcpy(&entry, bytes.data() + sizeof(env) + i * sizeof(entry), sizeof(entry));
                const auto dataStart = sizeof(env) + count * sizeof(entry);
                if (entry.original.subKey.buffer < dataStart ||
                    entry.original.subKey.buffer + entry.original.subKey.length > bytes.size() ||
                    entry.redirected.data + entry.redirected.dataSize + 2 > bytes.size())
                    throw std::runtime_error("Registry offset escaped the environment buffer.");
            }
        }
        const std::string manifestText = std::string(64, '0') + "  LoaderDll.dll\n" +
            std::string(64, '1') + "  LocaleEmulator.dll\n";
        const auto digests = ParseManifest({manifestText.begin(), manifestText.end()});
        if (digests[0][0] != 0 || digests[1][31] != 0x11)
            throw std::runtime_error("Manifest parsing failed.");
        le::profile::SelfTest();
        TestPrivilegeRestoration();
        std::printf("LEWorker contract tests passed.\n");
        return 0;
    } catch (...) {
        std::printf("LEWorker contract tests failed.\n");
        return 1;
    }
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    auto* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) return 1;
    struct ArgumentsOwner { wchar_t** value; ~ArgumentsOwner() { LocalFree(value); } } owner{argv};
    if (argc == 2 && std::wcscmp(argv[1], L"--self-test") == 0) return SelfTest();
    Handle pipe;
    try {
        const bool saveProfile = argc == 6 && std::wcscmp(argv[1], L"--save-profile") == 0;
        const bool bridge = argc == 6 && std::wcscmp(argv[1], L"--bridge") == 0;
        const int argumentOffset = saveProfile || bridge ? 1 : 0;
        if (argc != 5 + argumentOffset || std::wcscmp(argv[1 + argumentOffset], L"--pipe") != 0 ||
            std::wcscmp(argv[3 + argumentOffset], L"--parent-pid") != 0)
            Fail(ERROR_INVALID_PARAMETER, L"Expected [--save-profile] --pipe NAME --parent-pid PID.");
        const auto parentPid = ParsePid(argv[4 + argumentOffset]);
        pipe = ConnectPipe(argv[2 + argumentOffset], parentPid);
        if (saveProfile) {
            const auto frame = ReadFrame(pipe.get());
            if (frame.kind != le::wire::Kind::SaveProfile) Fail(ERROR_INVALID_DATA, L"Expected a profile-save request.");
            le::profile::Save(le::wire::ParseProfileRequest(frame.payload));
            std::vector<std::uint8_t> completed;
            le::wire::Put32(completed, 0);
            Send(pipe.get(), le::wire::Kind::Completed, completed);
            return 0;
        }
        // Control messages use the pipe exclusively; console streams remain available to the target.
        AttachConsole(parentPid);
        const auto frame = ReadFrame(pipe.get());
        if (bridge) {
            if (frame.kind != le::wire::Kind::RedirectedRequest) Fail(ERROR_INVALID_DATA, L"Expected a redirected bridge request.");
            if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) Fail(GetLastError(), L"Could not restrict bridge DLL searching.");
            if (!RunBridge(pipe.get(), parentPid, ParseRedirected(frame.payload))) return 1;
        } else if (frame.kind == le::wire::Kind::Request) {
            if (!Launch(pipe.get(), le::wire::ParseRequest(frame.payload), parentPid)) return 1;
        } else if (frame.kind == le::wire::Kind::RedirectedRequest) {
            const auto redirected = ParseRedirected(frame.payload);
            if (!Launch(pipe.get(), redirected.request, parentPid, &redirected.streams, redirected.consoleMask)) return 1;
        } else Fail(ERROR_INVALID_DATA, L"Expected a native launch request.");
        return 0;
    } catch (const WorkerError& error) {
        if (pipe.valid()) SendFailure(pipe.get(), error.error, error.message);
    } catch (const le::profile::Error& error) {
        if (pipe.valid()) SendFailure(pipe.get(), error.code, error.message);
    } catch (const std::bad_alloc&) {
        if (pipe.valid()) SendFailure(pipe.get(), ERROR_NOT_ENOUGH_MEMORY, L"The native worker ran out of memory.");
    } catch (const std::invalid_argument&) {
        if (pipe.valid()) SendFailure(pipe.get(), ERROR_INVALID_DATA, L"Invalid native worker protocol message.");
    } catch (...) {
        if (pipe.valid()) SendFailure(pipe.get(), ERROR_GEN_FAILURE, L"Unexpected native worker failure.");
    }
    return 1;
}
