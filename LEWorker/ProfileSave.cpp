#include "ProfileSave.h"
#include <bcrypt.h>
#include <objbase.h>
#include <xmllite.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <set>
#include <sstream>

namespace le::profile {
namespace {
[[noreturn]] void Fail(DWORD error, const std::wstring& message) { throw Error(error, message); }
void Check(HRESULT result, const std::wstring& message) {
    if (FAILED(result)) Fail(ERROR_INVALID_DATA, message);
}

class File {
    HANDLE value_;
public:
    explicit File(HANDLE value) : value_(value) {}
    ~File() { Close(); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    HANDLE get() const { return value_; }
    bool valid() const { return value_ != INVALID_HANDLE_VALUE; }
    void Close() { if (valid()) { CloseHandle(value_); value_ = INVALID_HANDLE_VALUE; } }
};

template<class T> class ComObject {
    T* value_ = nullptr;
public:
    ~ComObject() { if (value_ != nullptr) value_->Release(); }
    T* get() const { return value_; }
    T** put() { return &value_; }
    T* operator->() const { return value_; }
};

bool WhiteSpaceOnly(const std::wstring& value) {
    return std::all_of(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
}

bool ValidGuid(const std::wstring& value) {
    auto guid = value;
    if (guid.size() == 38 && ((guid.front() == L'{' && guid.back() == L'}') ||
        (guid.front() == L'(' && guid.back() == L')'))) guid = guid.substr(1, 36);
    if (guid.size() != 32 && guid.size() != 36) return false;
    for (std::size_t index = 0; index < guid.size(); ++index) {
        if (guid.size() == 36 && (index == 8 || index == 13 || index == 18 || index == 23)) {
            if (guid[index] != L'-') return false;
        } else if (!((guid[index] >= L'0' && guid[index] <= L'9') ||
            (guid[index] >= L'a' && guid[index] <= L'f') ||
            (guid[index] >= L'A' && guid[index] <= L'F'))) return false;
    }
    return true;
}

std::wstring GuidIdentity(const std::wstring& value) {
    std::wstring identity;
    for (const auto ch : value) {
        if (ch >= L'0' && ch <= L'9') identity.push_back(ch);
        else if (ch >= L'a' && ch <= L'f') identity.push_back(ch);
        else if (ch >= L'A' && ch <= L'F') identity.push_back(static_cast<wchar_t>(ch + L'a' - L'A'));
    }
    return identity;
}

bool ValidTimeZone(const std::wstring& name) {
    for (DWORD index = 0;; ++index) {
        DYNAMIC_TIME_ZONE_INFORMATION info{};
        const auto status = EnumDynamicTimeZoneInformation(index, &info);
        if (status == ERROR_NO_MORE_ITEMS) return false;
        if (status != ERROR_SUCCESS) Fail(status, L"Could not enumerate Windows time zones.");
        if (CompareStringOrdinal(name.c_str(), -1, info.TimeZoneKeyName, -1, TRUE) == CSTR_EQUAL) return true;
    }
}

std::wstring CheckedPath(const std::wstring& input) {
    auto plain = input;
    if (plain.compare(0, 8, L"\\\\?\\UNC\\") == 0) plain = L"\\\\" + plain.substr(8);
    else if (plain.compare(0, 4, L"\\\\?\\") == 0) plain = plain.substr(4);
    const bool drive = plain.size() >= 3 && ((plain[0] >= L'A' && plain[0] <= L'Z') ||
        (plain[0] >= L'a' && plain[0] <= L'z')) && plain[1] == L':' && plain[2] == L'\\';
    const bool unc = plain.size() >= 5 && plain[0] == L'\\' && plain[1] == L'\\' && plain[2] != L'.' && plain[2] != L'?';
    if ((!drive && !unc) || input.size() > 32000 || plain.find(L':', drive ? 2 : 0) != std::wstring::npos ||
        plain.size() < 10 || CompareStringOrdinal(plain.c_str() + plain.size() - 10, 10,
            L".le.config", 10, TRUE) != CSTR_EQUAL)
        Fail(ERROR_INVALID_NAME, L"Only an absolute application .le.config path without alternate streams can be saved.");
    std::vector<wchar_t> path(32768);
    const auto length = GetFullPathNameW(input.c_str(), static_cast<DWORD>(path.size()), path.data(), nullptr);
    if (length == 0 || length >= path.size()) Fail(ERROR_INVALID_NAME, L"Invalid application profile path.");
    return {path.data(), length};
}

std::wstring Escape(const std::wstring& value, bool attribute = false) {
    std::wstring result;
    for (std::size_t index = 0; index < value.size(); ++index) {
        const auto ch = value[index];
        if ((ch < 0x20 && ch != L'\t' && ch != L'\n' && ch != L'\r') || ch == 0xfffe || ch == 0xffff)
            Fail(ERROR_INVALID_DATA, L"The profile contains a character forbidden in XML.");
        if (ch >= 0xd800 && ch <= 0xdbff) {
            if (index + 1 == value.size() || value[index + 1] < 0xdc00 || value[index + 1] > 0xdfff)
                Fail(ERROR_INVALID_DATA, L"The profile contains invalid UTF-16.");
            result.push_back(ch);
            result.push_back(value[++index]);
            continue;
        }
        if (ch >= 0xdc00 && ch <= 0xdfff) Fail(ERROR_INVALID_DATA, L"The profile contains invalid UTF-16.");
        switch (ch) {
        case L'&': result += L"&amp;"; break;
        case L'<': result += L"&lt;"; break;
        case L'>': result += L"&gt;"; break;
        case L'"': result += L"&quot;"; break;
        case L'\'': result += L"&apos;"; break;
        case L'\r': result += L"&#xD;"; break;
        case L'\n': result += attribute ? L"&#xA;" : L"\n"; break;
        case L'\t': result += attribute ? L"&#x9;" : L"\t"; break;
        default: result.push_back(ch); break;
        }
    }
    return result;
}

std::string Encode(const wire::ProfileRequest& request) {
    if (WhiteSpaceOnly(request.name) || !ValidGuid(request.guid) ||
        !IsValidLocaleName(request.location.c_str()) || !ValidTimeZone(request.timeZone))
        Fail(ERROR_INVALID_PARAMETER, L"Invalid profile name, GUID, Windows locale or time zone.");
    const auto flag = [&](unsigned bit) { return (request.flags & (1u << bit)) != 0 ? L"true" : L"false"; };
    std::wostringstream xml;
    xml << L"<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<LEConfig>\n  <Profiles>\n    <Profile Name=\""
        << Escape(request.name, true) << L"\" Guid=\"" << Escape(request.guid, true)
        << L"\" MainMenu=\"" << flag(0) << L"\">\n      <Parameter>" << Escape(request.parameter)
        << L"</Parameter>\n      <Location>" << Escape(request.location)
        << L"</Location>\n      <Timezone>" << Escape(request.timeZone)
        << L"</Timezone>\n      <RunAsAdmin>" << flag(1)
        << L"</RunAsAdmin>\n      <RedirectRegistry>" << flag(2)
        << L"</RedirectRegistry>\n      <IsAdvancedRedirection>" << flag(3)
        << L"</IsAdvancedRedirection>\n      <RunWithSuspend>" << flag(4)
        << L"</RunWithSuspend>\n      <RegionPatch>" << flag(5)
        << L"</RegionPatch>\n    </Profile>\n  </Profiles>\n</LEConfig>\n";
    const auto text = xml.str();
    const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0 || size > static_cast<int>(wire::MaxPayload))
        Fail(ERROR_INVALID_DATA, L"The encoded application profile exceeds 1 MiB.");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        bytes.data(), size, nullptr, nullptr) != size)
        Fail(GetLastError(), L"Could not encode the application profile.");
    return bytes;
}

void RequireDiskFile(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
        Fail(ERROR_ACCESS_DENIED, L"Profile files and locks must be regular disk files, not links or devices.");
}

std::vector<char> ReadExisting(HANDLE file) {
    RequireDiskFile(file);
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length)) Fail(GetLastError(), L"Could not read the current profile size.");
    if (length.QuadPart <= 0 || length.QuadPart > wire::MaxPayload)
        Fail(ERROR_INVALID_DATA, L"The current application profile is empty or larger than 1 MiB.");
    std::vector<char> bytes(static_cast<std::size_t>(length.QuadPart));
    DWORD offset = 0;
    while (offset < bytes.size()) {
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), &read, nullptr) || read == 0)
            Fail(ERROR_READ_FAULT, L"Could not read the current application profile.");
        offset += read;
    }
    return bytes;
}

using XmlFactory = HRESULT(WINAPI*)(REFIID, void**, IMalloc*);
XmlFactory XmlReaderFactory() {
    std::array<wchar_t, MAX_PATH + 20> system{};
    const auto length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    if (length == 0 || length + 13 >= system.size()) Fail(ERROR_PATH_NOT_FOUND, L"Could not locate System32.");
    const auto path = std::wstring(system.data(), length) + L"\\xmllite.dll";
    const auto library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr) Fail(GetLastError(), L"Could not load the Windows XML reader.");
    const auto factory = reinterpret_cast<XmlFactory>(GetProcAddress(library, "CreateXmlReader"));
    if (factory == nullptr) Fail(GetLastError(), L"The Windows XML reader is unavailable.");
    // A one-shot helper retains the system library until process exit.
    return factory;
}

void ValidateXml(const std::vector<char>& bytes) {
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (memory == nullptr) Fail(ERROR_NOT_ENOUGH_MEMORY, L"Could not validate the current profile.");
    auto* data = GlobalLock(memory);
    if (data == nullptr) { GlobalFree(memory); Fail(ERROR_NOT_ENOUGH_MEMORY, L"Could not validate the current profile."); }
    std::memcpy(data, bytes.data(), bytes.size());
    GlobalUnlock(memory);
    ComObject<IStream> stream;
    const auto streamStatus = CreateStreamOnHGlobal(memory, TRUE, stream.put());
    if (FAILED(streamStatus)) { GlobalFree(memory); Fail(ERROR_INVALID_DATA, L"Could not validate the current profile."); }
    ULARGE_INTEGER actual{};
    actual.QuadPart = bytes.size();
    Check(stream->SetSize(actual), L"Could not validate the current profile.");
    ComObject<IXmlReader> reader;
    Check(XmlReaderFactory()(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.put()), nullptr),
        L"Could not create the Windows XML reader.");
    Check(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit), L"Could not prohibit XML DTDs.");
    Check(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 32), L"Could not limit XML nesting.");
    Check(reader->SetInput(stream.get()), L"Could not read the current profile XML.");
    unsigned rootCount = 0, profilesCount = 0;
    bool inProfile = false;
    std::set<std::wstring> required;
    std::set<std::wstring> guidIdentities;
    std::wstring field, fieldText;
    const auto finishField = [&] {
        if (field.empty()) return;
        if (field == L"Location" && !IsValidLocaleName(fieldText.c_str()))
            Fail(ERROR_INVALID_DATA, L"The current profile has an invalid Windows locale.");
        if (field == L"Timezone" && !ValidTimeZone(fieldText))
            Fail(ERROR_INVALID_DATA, L"The current profile has an invalid time zone.");
        if (field == L"RunAsAdmin" || field == L"RedirectRegistry" || field == L"IsAdvancedRedirection" || field == L"RunWithSuspend" || field == L"RegionPatch") {
            const auto start = fieldText.find_first_not_of(L" \r\n\t");
            const auto end = fieldText.find_last_not_of(L" \r\n\t");
            const auto value = start == std::wstring::npos ? std::wstring() : fieldText.substr(start, end - start + 1);
            if (CompareStringOrdinal(value.c_str(), -1, L"true", -1, TRUE) != CSTR_EQUAL &&
                CompareStringOrdinal(value.c_str(), -1, L"false", -1, TRUE) != CSTR_EQUAL)
                Fail(ERROR_INVALID_DATA, L"The current profile contains an invalid boolean flag.");
        }
        field.clear(); fieldText.clear();
    };
    const auto finishProfile = [&] {
        if (required.count(L"Parameter") == 0 || required.count(L"Location") == 0 || required.count(L"Timezone") == 0)
            Fail(ERROR_INVALID_DATA, L"The current profile is missing required fields.");
        inProfile = false;
    };
    XmlNodeType node{};
    HRESULT status;
    while ((status = reader->Read(&node)) == S_OK) {
        UINT depth = 0;
        Check(reader->GetDepth(&depth), L"Could not inspect the current profile.");
        if (node == XmlNodeType_Element) {
            const wchar_t* name = nullptr;
            const wchar_t* namespaceName = nullptr;
            Check(reader->GetLocalName(&name, nullptr), L"Invalid current profile XML.");
            Check(reader->GetNamespaceUri(&namespaceName, nullptr), L"Invalid current profile XML.");
            if (namespaceName != nullptr && *namespaceName != L'\0') Fail(ERROR_INVALID_DATA, L"Unexpected XML namespace in the current profile.");
            if (depth == 0) {
                if (++rootCount != 1 || std::wcscmp(name, L"LEConfig") != 0)
                    Fail(ERROR_INVALID_DATA, L"The current file is not an LEConfig document.");
            } else if (depth == 1 && std::wcscmp(name, L"Profiles") == 0) {
                if (++profilesCount != 1) Fail(ERROR_INVALID_DATA, L"Duplicate Profiles section in the current file.");
            } else if (depth == 2 && std::wcscmp(name, L"Profile") == 0) {
                inProfile = true; required.clear();
                for (const auto* attribute : {L"Name", L"Guid", L"MainMenu"}) {
                    if (reader->MoveToAttributeByName(attribute, nullptr) != S_OK)
                        Fail(ERROR_INVALID_DATA, L"The current profile is missing required attributes.");
                    const wchar_t* value = nullptr;
                    Check(reader->GetValue(&value, nullptr), L"Invalid current profile attribute.");
                    if ((std::wcscmp(attribute, L"Name") == 0 && WhiteSpaceOnly(value)) ||
                        (std::wcscmp(attribute, L"Guid") == 0 && !ValidGuid(value)) ||
                        (std::wcscmp(attribute, L"MainMenu") == 0 &&
                            CompareStringOrdinal(value, -1, L"true", -1, TRUE) != CSTR_EQUAL &&
                            CompareStringOrdinal(value, -1, L"false", -1, TRUE) != CSTR_EQUAL))
                        Fail(ERROR_INVALID_DATA, L"The current profile contains invalid attributes.");
                    if (std::wcscmp(attribute, L"Guid") == 0 && !guidIdentities.insert(GuidIdentity(value)).second)
                        Fail(ERROR_INVALID_DATA, L"The current file contains duplicate profile GUIDs.");
                    Check(reader->MoveToElement(), L"Could not read the current profile.");
                }
                if (reader->IsEmptyElement()) finishProfile();
            } else if (depth == 3 && inProfile) {
                field = name; fieldText.clear(); required.insert(field);
                if (reader->IsEmptyElement()) finishField();
            } else if (depth > 3 && inProfile) {
                Fail(ERROR_INVALID_DATA, L"Unexpected nested content in the current profile.");
            }
        } else if (node == XmlNodeType_EndElement) {
            if (depth == 3 && inProfile) finishField();
            if (depth == 2 && inProfile) finishProfile();
        } else if (node == XmlNodeType_Text || node == XmlNodeType_CDATA || node == XmlNodeType_Whitespace) {
            if (inProfile && !field.empty()) {
                const wchar_t* value = nullptr;
                UINT length = 0;
                Check(reader->GetValue(&value, &length), L"Invalid current profile text.");
                fieldText.append(value, length);
            }
        }
    }
    Check(status, L"The current profile XML is malformed or contains a prohibited DTD.");
    if (rootCount != 1 || profilesCount != 1 || inProfile)
        Fail(ERROR_INVALID_DATA, L"The current file must contain LEConfig/Profiles.");
}

std::wstring TemporaryPath(const std::wstring& path) {
    std::array<std::uint8_t, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        Fail(ERROR_GEN_FAILURE, L"Could not create a temporary profile name.");
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring suffix;
    for (const auto byte : random) { suffix.push_back(digits[byte >> 4]); suffix.push_back(digits[byte & 15]); }
    return path + L"." + suffix + L".tmp";
}

void RestorePreviousIfMissing(HANDLE original, const std::wstring& path, const std::wstring& backupPath) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    const auto missingError = GetLastError();
    if (missingError != ERROR_FILE_NOT_FOUND && missingError != ERROR_PATH_NOT_FOUND) return;
    BY_HANDLE_FILE_INFORMATION before{}, backupInfo{};
    if (!GetFileInformationByHandle(original, &before)) return;
    File backup(CreateFileW(backupPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!backup.valid() || !GetFileInformationByHandle(backup.get(), &backupInfo) ||
        (backupInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        backupInfo.dwVolumeSerialNumber != before.dwVolumeSerialNumber ||
        backupInfo.nFileIndexHigh != before.nFileIndexHigh || backupInfo.nFileIndexLow != before.nFileIndexLow) return;
    // Some ReplaceFile failures move the original to the backup before failing to publish.
    // Restore only that exact file, and never replace a concurrently created destination.
    MoveFileExW(backupPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
}
}

void Save(const wire::ProfileRequest& request) {
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32))
        Fail(GetLastError(), L"Could not restrict native library searching.");
    const auto path = CheckedPath(request.path);
    const auto bytes = Encode(request);
    const auto lockPath = path + L".lock";
    File lock(CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!lock.valid()) Fail(GetLastError(), L"The application profile is locked or cannot be accessed.");
    RequireDiskFile(lock.get());
    File existing(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const auto openError = GetLastError();
    if (existing.valid()) ValidateXml(ReadExisting(existing.get()));
    else if (openError != ERROR_FILE_NOT_FOUND && openError != ERROR_PATH_NOT_FOUND)
        Fail(openError, L"Could not inspect the existing application profile.");
    const auto backupPath = path + L".bak";
    const auto backupAttributes = GetFileAttributesW(backupPath.c_str());
    if (backupAttributes != INVALID_FILE_ATTRIBUTES &&
        (backupAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
        Fail(ERROR_ACCESS_DENIED, L"The application profile backup must not be a link or directory.");
    const auto temporaryPath = TemporaryPath(path);
    struct TemporaryOwner {
        const std::wstring& path;
        bool owns = false;
        ~TemporaryOwner() { if (owns) DeleteFileW(path.c_str()); }
    } temporaryOwner{temporaryPath};
    File temporary(CreateFileW(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
    if (!temporary.valid()) Fail(GetLastError(), L"Could not create an application profile beside the target.");
    temporaryOwner.owns = true;
    DWORD offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        if (!WriteFile(temporary.get(), bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), &written, nullptr) || written == 0)
            Fail(GetLastError(), L"Could not write the application profile.");
        offset += written;
    }
    if (!FlushFileBuffers(temporary.get())) Fail(GetLastError(), L"Could not flush the application profile.");
    temporary.Close();
    if (existing.valid()) {
        if (!ReplaceFileW(path.c_str(), temporaryPath.c_str(), backupPath.c_str(), 0, nullptr, nullptr)) {
            const auto replaceError = GetLastError();
            RestorePreviousIfMissing(existing.get(), path, backupPath);
            Fail(replaceError, L"Could not replace the application profile. The previous file or its backup was preserved.");
        }
    } else if (!MoveFileExW(temporaryPath.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        Fail(GetLastError(), L"Could not publish the application profile.");
    }
}

void SelfTest() {
    if (!ValidGuid(L"12345678-1234-5678-90ab-1234567890ab") || ValidGuid(L"invalid") ||
        Escape(L"<&\"'\r", true) != L"&lt;&amp;&quot;&apos;&#xD;")
        throw std::runtime_error("Profile validation self-test failed.");
    try { CheckedPath(L"C:\\sample.le.config:stream"); throw std::runtime_error("ADS was accepted."); }
    catch (const Error&) {}
    try { CheckedPath(L"C:\\sample.xml"); throw std::runtime_error("Wrong suffix was accepted."); }
    catch (const Error&) {}
    wire::ProfileRequest request{36, L"C:\\sample.le.config", L"한글 & name", L"12345678-1234-5678-90ab-1234567890ab",
        L"\"<&>\"", L"ja-JP", L"Tokyo Standard Time"};
    const auto encoded = Encode(request);
    if (encoded.find("<RegionPatch>true</RegionPatch>") == std::string::npos)
        throw std::runtime_error("The region patch profile flag was lost.");
    ValidateXml({encoded.begin(), encoded.end()});
    const std::string dtd = "<!DOCTYPE LEConfig [<!ENTITY x 'text'>]><LEConfig><Profiles/></LEConfig>";
    try { ValidateXml({dtd.begin(), dtd.end()}); throw std::runtime_error("DTD was accepted."); }
    catch (const Error&) {}
    const std::string invalid = "<LEConfig><Profiles><Profile/></Profiles></LEConfig>";
    try { ValidateXml({invalid.begin(), invalid.end()}); throw std::runtime_error("Invalid profile was accepted."); }
    catch (const Error&) {}
}
}
