#include "ml.h"
#include <stdint.h>
#include "NativeSecurity.h"

extern "C" uintptr_t __security_cookie;
extern "C" uintptr_t __security_cookie_complement;
extern "C" __declspec(dllimport) NTSTATUS NTAPI NtQuerySystemTime(PLARGE_INTEGER time);

// A manually mapped early core does not pass through the CRT entry point.
// Initialize GS before entering any protected initialization routines using
// native entropy sources that are available before kernel32 process attach.
extern "C" void __cdecl LeInitializeSecurityCookie()
{
    constexpr uintptr_t DefaultCookie = 0xBB40E64E;
    if (__security_cookie != DefaultCookie && (__security_cookie & 0xffff0000) != 0)
        return;
    LARGE_INTEGER now = {}, counter = {};
    NtQuerySystemTime(&now);
    NtQueryPerformanceCounter(&counter, nullptr);
    uintptr_t value = now.LowPart ^ now.HighPart ^ counter.LowPart ^ counter.HighPart;
    value ^= reinterpret_cast<uintptr_t>(&value);
    value ^= reinterpret_cast<uintptr_t>(&__ImageBase);
    value ^= reinterpret_cast<uintptr_t>(CurrentTeb()->ClientId.UniqueProcess);
    value ^= reinterpret_cast<uintptr_t>(CurrentTeb()->ClientId.UniqueThread) << 16;
    value ^= static_cast<uintptr_t>(__rdtsc());
    if (value == DefaultCookie) ++value;
    if ((value & 0xffff0000) == 0) value |= (value | 0x4711u) << 16;
    __security_cookie = value;
    __security_cookie_complement = ~value;
}

