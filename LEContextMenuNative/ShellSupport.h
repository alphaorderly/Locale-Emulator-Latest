#pragma once

#include <windows.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace le::shell {
inline constexpr size_t MaxXmlBytes = 1024 * 1024;
inline constexpr size_t MaxProfiles = 1024;

struct Profile {
    std::wstring name;
    std::wstring guid;
    bool mainMenu = false;
};

struct Labels {
    std::wstring submenu = L"Locale Emulator";
    std::wstring runDefault = L"Run with Application Profile";
    std::wstring manageApp = L"Modify Application Profile";
    std::wstring manageAll = L"Edit Global Profile List";
};

// Malformed XML is rejected as a document, never interpreted as executable markup.
HRESULT ParseProfiles(const std::vector<BYTE>& bytes, std::vector<Profile>& profiles);
HRESULT ParseLabels(const std::vector<BYTE>& bytes, Labels& labels);
HRESULT ReadLocalXml(const std::wstring& path, std::vector<BYTE>& bytes);
std::vector<Profile> ReadProfiles();
Labels ReadLabels(const std::wstring& installRoot);
std::wstring InstallRoot(HMODULE module);
std::wstring QuoteArgument(const std::wstring& value);
bool IsEligible(const std::wstring& selectedFile);
bool IsX86Executable(const std::wstring& path);
UINT CommandCapacity(UINT first, UINT last, size_t wanted) noexcept;
HBITMAP LoadMenuBitmap(HMODULE module, UINT resourceId, UINT dpi) noexcept;
}
