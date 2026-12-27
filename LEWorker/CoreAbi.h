#pragma once

#include <Windows.h>
#include <cstddef>
#include <cstdint>

// Minimal ABI from Locale-Emulator-Core ae7160dc5deb97947396abcd784f9b98b6ee38b3.
// This deliberately does not include the core's legacy compiler/WDK headers.
namespace le::core {
#pragma pack(push, 8)
struct TimeFields {
    std::int16_t year, month, day, hour, minute, second, milliseconds, weekday;
};

struct TimeZone {
    std::int32_t bias;
    wchar_t standardName[32];
    TimeFields standardStart;
    std::int32_t standardBias;
    wchar_t daylightName[32];
    TimeFields daylightStart;
    std::int32_t daylightBias;
};

struct UnicodeString64 {
    std::uint16_t length;
    std::uint16_t maximumLength;
    std::uint64_t buffer;
};

struct RegistryEntry64 {
    std::uint64_t root;
    UnicodeString64 subKey;
    UnicodeString64 valueName;
    std::uint32_t dataType;
    std::uint64_t data;
    std::uint64_t dataSize;
};

struct RegistryRedirection64 {
    RegistryEntry64 original;
    RegistryEntry64 redirected;
};

struct EnvironmentHeader {
    std::uint32_t ansiCodePage;
    std::uint32_t oemCodePage;
    std::uint32_t localeId;
    std::uint32_t defaultCharset;
    std::uint32_t hookUiLanguageApi;
    wchar_t defaultFaceName[32];
    TimeZone timeZone;
    std::uint64_t numberOfRegistryRedirectionEntries;
    // RegistryRedirection64 records, then UTF-16 data, follow this header.
};

struct ProcessInformation {
    HANDLE process;
    HANDLE thread;
    DWORD processId;
    DWORD threadId;
    void* firstCallLdrLoadDll;
};
#pragma pack(pop)

using CreateProcessFunction = LONG(WINAPI*)(EnvironmentHeader*, const wchar_t*, wchar_t*,
    const wchar_t*, ULONG, STARTUPINFOW*, ProcessInformation*,
    SECURITY_ATTRIBUTES*, SECURITY_ATTRIBUTES*, void*, HANDLE);

static_assert(sizeof(void*) == 4, "The core worker must be built for x86.");
static_assert(sizeof(wchar_t) == 2);
static_assert(sizeof(TimeFields) == 16);
static_assert(sizeof(TimeZone) == 172);
static_assert(offsetof(TimeZone, daylightName) == 88);
static_assert(sizeof(UnicodeString64) == 16);
static_assert(offsetof(UnicodeString64, buffer) == 8);
static_assert(sizeof(RegistryEntry64) == 64);
static_assert(offsetof(RegistryEntry64, data) == 48);
static_assert(sizeof(RegistryRedirection64) == 128);
static_assert(sizeof(EnvironmentHeader) == 264);
static_assert(offsetof(EnvironmentHeader, timeZone) == 84);
static_assert(offsetof(EnvironmentHeader, numberOfRegistryRedirectionEntries) == 256);
static_assert(sizeof(ProcessInformation) == 20);
static_assert(offsetof(ProcessInformation, firstCallLdrLoadDll) == 16);
static_assert(sizeof(STARTUPINFOW) == 68);
}
