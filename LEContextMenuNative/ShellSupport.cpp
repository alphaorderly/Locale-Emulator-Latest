#include "ShellSupport.h"

#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <set>

using Microsoft::WRL::ComPtr;

namespace le::shell {
namespace {
struct FileCloser { void operator()(void* value) const noexcept { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); } };
using File = std::unique_ptr<void, FileCloser>;
struct CoTaskCloser { void operator()(wchar_t* value) const noexcept { CoTaskMemFree(value); } };
using CoString = std::unique_ptr<wchar_t, CoTaskCloser>;

HRESULT OpenReader(const std::vector<BYTE>& bytes, ComPtr<IXmlReader>& reader, ComPtr<IStream>& stream) {
    if (bytes.empty() || bytes.size() > MaxXmlBytes) return E_INVALIDARG;
    stream.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    if (!stream) return E_OUTOFMEMORY;
    auto hr = CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit))) return hr;
    if (FAILED(hr = reader->SetProperty(XmlReaderProperty_MaxElementDepth, 16))) return hr;
    if (FAILED(hr = reader->SetProperty(XmlReaderProperty_XmlResolver, 0))) return hr;
    return reader->SetInput(stream.Get());
}

std::wstring LocalName(IXmlReader* reader) {
    const wchar_t* value = nullptr;
    UINT count = 0;
    if (FAILED(reader->GetLocalName(&value, &count))) return {};
    return { value, count };
}

bool IsUnqualified(IXmlReader* reader) {
    const wchar_t* value = nullptr;
    UINT count = 0;
    return SUCCEEDED(reader->GetNamespaceUri(&value, &count)) && count == 0;
}

std::wstring Attribute(IXmlReader* reader, const wchar_t* name) {
    if (reader->MoveToAttributeByName(name, nullptr) != S_OK) return {};
    const wchar_t* value = nullptr;
    UINT count = 0;
    std::wstring result;
    if (SUCCEEDED(reader->GetValue(&value, &count)) && count <= 1024) result.assign(value, count);
    reader->MoveToElement();
    return result;
}

bool ValidGuid(const std::wstring& value) {
    if (value.size() != 36 && value.size() != 38) return false;
    auto wrapped = value.size() == 36 ? L"{" + value + L"}" : value;
    GUID guid{};
    return SUCCEEDED(CLSIDFromString(wrapped.c_str(), &guid));
}

std::wstring Parent(std::wstring path) {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash);
}

bool IsLocalPath(const std::wstring& path) {
    // All explicit Explorer reads stay on local drive paths. Extended DOS
    // paths remain valid; UNC, extended UNC and device namespaces are excluded.
    const size_t offset = path.rfind(L"\\\\?\\", 0) == 0 ? 4 : 0;
    if (path.size() < offset + 3 || path[offset + 1] != L':' ||
        !((path[offset] >= L'A' && path[offset] <= L'Z') || (path[offset] >= L'a' && path[offset] <= L'z')) ||
        (path[offset + 2] != L'\\' && path[offset + 2] != L'/')) return false;
    const std::array<wchar_t, 4> root{ path[offset], L':', L'\\', L'\0' };
    const auto kind = GetDriveTypeW(root.data());
    return kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE || kind == DRIVE_CDROM || kind == DRIVE_RAMDISK;
}

std::wstring AssociationExecutable(const std::wstring& extension) {
    DWORD count = 0;
    auto hr = AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, extension.c_str(), nullptr, nullptr, &count);
    if (hr != S_FALSE || count == 0 || count > 32768) return {};
    std::wstring result(count, L'\0');
    if (FAILED(AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, extension.c_str(), nullptr, result.data(), &count))) return {};
    result.resize(wcslen(result.c_str()));
    const auto expandedSize = ExpandEnvironmentStringsW(result.c_str(), nullptr, 0);
    if (expandedSize == 0 || expandedSize > 32768) return {};
    std::wstring expanded(expandedSize, L'\0');
    const auto expandedCount = ExpandEnvironmentStringsW(result.c_str(), expanded.data(), expandedSize);
    if (expandedCount == 0 || expandedCount > expandedSize) return {};
    expanded.resize(wcslen(expanded.c_str()));
    return expanded;
}

std::wstring RedirectAssociation(const std::wstring& path) {
    std::array<wchar_t, 32768> windows{};
    const auto count = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (count == 0 || count >= windows.size()) return path;
    const auto system32 = std::wstring(windows.data()) + L"\\System32\\";
    if (path.size() > system32.size() && _wcsnicmp(path.c_str(), system32.c_str(), system32.size()) == 0) {
        const auto redirected = std::wstring(windows.data()) + L"\\SysWOW64\\" + path.substr(system32.size());
        if (IsX86Executable(redirected)) return redirected;
    }
    return path;
}
}

HRESULT ReadLocalXml(const std::wstring& path, std::vector<BYTE>& bytes) {
    bytes.clear();
    if (!IsLocalPath(path)) return E_ACCESSDENIED;
    File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size)) return HRESULT_FROM_WIN32(GetLastError());
    if (size.QuadPart <= 0 || size.QuadPart > MaxXmlBytes) return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    bytes.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) { bytes.clear(); return HRESULT_FROM_WIN32(GetLastError()); }
    if (read != bytes.size()) { bytes.clear(); return HRESULT_FROM_WIN32(ERROR_HANDLE_EOF); }
    return S_OK;
}

HRESULT ParseProfiles(const std::vector<BYTE>& bytes, std::vector<Profile>& profiles) {
    profiles.clear();
    ComPtr<IXmlReader> reader;
    ComPtr<IStream> stream;
    auto hr = OpenReader(bytes, reader, stream);
    if (FAILED(hr)) return hr;
    std::vector<Profile> parsed;
    std::set<std::wstring> seen;
    bool root = false, inProfiles = false;
    XmlNodeType type{};
    while ((hr = reader->Read(&type)) == S_OK) {
        UINT depth = 0;
        if (FAILED(reader->GetDepth(&depth))) return E_FAIL;
        const auto name = LocalName(reader.Get());
        if (type == XmlNodeType_Element && depth == 0) {
            if (name != L"LEConfig" || !IsUnqualified(reader.Get())) return E_INVALIDARG;
            root = true;
        } else if (type == XmlNodeType_Element && depth == 1) {
            inProfiles = name == L"Profiles" && IsUnqualified(reader.Get()) && !reader->IsEmptyElement();
        } else if (type == XmlNodeType_EndElement && depth == 2) {
            inProfiles = false;
        } else if (type == XmlNodeType_Element && depth == 2 && inProfiles && name == L"Profile" && IsUnqualified(reader.Get())) {
            Profile profile;
            profile.name = Attribute(reader.Get(), L"Name");
            profile.guid = Attribute(reader.Get(), L"Guid");
            const auto mainMenu = Attribute(reader.Get(), L"MainMenu");
            if (profile.name.empty() || !ValidGuid(profile.guid) || (_wcsicmp(mainMenu.c_str(), L"true") != 0 && _wcsicmp(mainMenu.c_str(), L"false") != 0)) continue;
            std::wstring normalized = profile.guid;
            std::transform(normalized.begin(), normalized.end(), normalized.begin(), towlower);
            if (!seen.insert(normalized).second) continue;
            profile.mainMenu = _wcsicmp(mainMenu.c_str(), L"true") == 0;
            if (parsed.size() >= MaxProfiles) return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
            parsed.push_back(std::move(profile));
        }
    }
    if (FAILED(hr)) return hr;
    if (!root) return E_INVALIDARG;
    profiles = std::move(parsed);
    return S_OK;
}

HRESULT ParseLabels(const std::vector<BYTE>& bytes, Labels& labels) {
    ComPtr<IXmlReader> reader;
    ComPtr<IStream> stream;
    auto hr = OpenReader(bytes, reader, stream);
    if (FAILED(hr)) return hr;
    Labels parsed = labels;
    bool root = false;
    std::wstring key, value;
    XmlNodeType type{};
    auto apply = [&]() {
        if (value.empty()) return;
        if (key == L"Submenu") parsed.submenu = value;
        else if (key == L"RunDefault") parsed.runDefault = value;
        else if (key == L"ManageApp") parsed.manageApp = value;
        else if (key == L"ManageAll") parsed.manageAll = value;
    };
    while ((hr = reader->Read(&type)) == S_OK) {
        UINT depth = 0;
        if (FAILED(reader->GetDepth(&depth))) return E_FAIL;
        if (type == XmlNodeType_Element && depth == 0) {
            if (LocalName(reader.Get()) != L"Strings" || !IsUnqualified(reader.Get())) return E_INVALIDARG;
            root = true;
        } else if (type == XmlNodeType_Element && depth == 1) {
            key = IsUnqualified(reader.Get()) ? LocalName(reader.Get()) : L"";
            value.clear();
            if (reader->IsEmptyElement()) key.clear();
        } else if (type == XmlNodeType_Element && depth > 1) {
            return E_INVALIDARG;
        } else if ((type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace) && depth == 2 && !key.empty()) {
            const wchar_t* text = nullptr;
            UINT length = 0;
            if (FAILED(reader->GetValue(&text, &length))) return E_FAIL;
            if (length > 1024 || value.size() + length > 1024) return E_INVALIDARG;
            value.append(text, length);
        } else if (type == XmlNodeType_EndElement && depth == 2) {
            apply(); key.clear(); value.clear();
        }
    }
    if (FAILED(hr)) return hr;
    if (!root) return E_INVALIDARG;
    labels = std::move(parsed);
    return S_OK;
}

std::vector<Profile> ReadProfiles() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &raw))) return {};
    CoString folder(raw);
    std::vector<BYTE> bytes;
    std::vector<Profile> result;
    if (SUCCEEDED(ReadLocalXml(std::wstring(folder.get()) + L"\\Locale Emulator\\LEConfig.xml", bytes))) ParseProfiles(bytes, result);
    return result;
}

Labels ReadLabels(const std::wstring& installRoot) {
    Labels labels;
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> locale{};
    if (LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), locale.data(), static_cast<int>(locale.size()), 0) == 0) return labels;
    const std::wstring language(locale.data());
    std::vector<BYTE> bytes;
    if (SUCCEEDED(ReadLocalXml(installRoot + L"\\Lang\\" + language + L".xml", bytes)) && SUCCEEDED(ParseLabels(bytes, labels))) return labels;
    const auto separator = language.find(L'-');
    if (separator != std::wstring::npos && SUCCEEDED(ReadLocalXml(installRoot + L"\\Lang\\" + language.substr(0, separator) + L".xml", bytes))) ParseLabels(bytes, labels);
    return labels;
}

std::wstring InstallRoot(HMODULE module) {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return Parent(Parent(Parent(path)));
}

std::wstring QuoteArgument(const std::wstring& value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (auto c : value) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'\"') result.append(slashes * 2 + 1, L'\\');
        else result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(c);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

bool IsX86Executable(const std::wstring& path) {
    if (!IsLocalPath(path)) return false;
    File file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < sizeof(IMAGE_DOS_HEADER)) return false;
    IMAGE_DOS_HEADER dos{};
    DWORD read = 0;
    if (!ReadFile(file.get(), &dos, sizeof(dos), &read, nullptr) || read != sizeof(dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 16 * 1024 * 1024) return false;
    const auto needed = static_cast<ULONGLONG>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + sizeof(IMAGE_OPTIONAL_HEADER32);
    if (needed > static_cast<ULONGLONG>(size.QuadPart)) return false;
    LARGE_INTEGER offset{};
    offset.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(file.get(), offset, nullptr, FILE_BEGIN)) return false;
    IMAGE_NT_HEADERS32 nt{};
    if (!ReadFile(file.get(), &nt, sizeof(nt), &read, nullptr) || read != sizeof(nt)) return false;
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_I386 || !(nt.FileHeader.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) || (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) || nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 96 || nt.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER32) || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return false;
    const auto tableStart = static_cast<ULONGLONG>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    const auto tableEnd = tableStart + nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    const auto fileBytes = static_cast<ULONGLONG>(size.QuadPart);
    if (tableEnd > fileBytes || nt.OptionalHeader.SizeOfHeaders < tableEnd || nt.OptionalHeader.SizeOfHeaders > fileBytes) return false;
    if (nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR) return true;
    const auto clr = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR];
    if (clr.VirtualAddress == 0 && clr.Size == 0) return true;
    if (clr.VirtualAddress == 0 || clr.Size < sizeof(IMAGE_COR20_HEADER)) return false;
    auto readAt = [&](ULONGLONG at, void* buffer, DWORD bytes) {
        if (at > fileBytes || bytes > fileBytes - at) return false;
        LARGE_INTEGER seek{}; seek.QuadPart = static_cast<LONGLONG>(at);
        DWORD received = 0;
        return SetFilePointerEx(file.get(), seek, nullptr, FILE_BEGIN) &&
            ReadFile(file.get(), buffer, bytes, &received, nullptr) && received == bytes;
    };
    ULONGLONG clrOffset = 0;
    bool mapped = false;
    if (clr.VirtualAddress < nt.OptionalHeader.SizeOfHeaders &&
        clr.Size <= nt.OptionalHeader.SizeOfHeaders - clr.VirtualAddress) {
        clrOffset = clr.VirtualAddress; mapped = true;
    } else {
        std::array<IMAGE_SECTION_HEADER, 96> sections{};
        if (!readAt(tableStart, sections.data(), static_cast<DWORD>(nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER)))) return false;
        for (UINT i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
            const auto& section = sections[i];
            if (clr.VirtualAddress < section.VirtualAddress) continue;
            const auto delta = static_cast<ULONGLONG>(clr.VirtualAddress) - section.VirtualAddress;
            if (delta > section.SizeOfRawData || clr.Size > section.SizeOfRawData - delta) continue;
            clrOffset = static_cast<ULONGLONG>(section.PointerToRawData) + delta;
            if (clrOffset > fileBytes || clr.Size > fileBytes - clrOffset) return false;
            mapped = true; break;
        }
    }
    IMAGE_COR20_HEADER cor{};
    if (!mapped || !readAt(clrOffset, &cor, sizeof(cor)) || cor.cb < sizeof(cor) || cor.cb > clr.Size) return false;
    return (cor.Flags & COMIMAGE_FLAGS_ILONLY) == 0 ||
        (cor.Flags & (COMIMAGE_FLAGS_32BITREQUIRED | COMIMAGE_FLAGS_32BITPREFERRED)) != 0;
}

bool IsEligible(const std::wstring& selectedFile) {
    if (!IsLocalPath(selectedFile)) return false;
    const auto attributes = GetFileAttributesW(selectedFile.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    const auto slash = selectedFile.find_last_of(L"\\/");
    const auto dot = selectedFile.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return false;
    const auto extension = selectedFile.substr(dot);
    if (_wcsicmp(extension.c_str(), L".exe") == 0) return IsX86Executable(selectedFile);
    return IsX86Executable(RedirectAssociation(AssociationExecutable(extension)));
}

UINT CommandCapacity(UINT first, UINT last, size_t wanted) noexcept {
    if (last < first) return 0;
    const auto available = static_cast<ULONGLONG>(last) - first + 1;
    return static_cast<UINT>((std::min)({ available, static_cast<ULONGLONG>(wanted), static_cast<ULONGLONG>(0xffff) }));
}

HBITMAP LoadMenuBitmap(HMODULE module, UINT resourceId, UINT dpi) noexcept {
    const auto width = (std::max)(GetSystemMetricsForDpi(SM_CXMENUCHECK, dpi), 1);
    const auto height = (std::max)(GetSystemMetricsForDpi(SM_CYMENUCHECK, dpi), 1);
    // Use the existing 2x artwork on scaled monitors instead of enlarging the 1x image.
    const auto source = dpi > 120 ? resourceId + 100 : resourceId;
    return static_cast<HBITMAP>(LoadImageW(module, MAKEINTRESOURCEW(source), IMAGE_BITMAP, width, height, LR_CREATEDIBSECTION));
}
}
