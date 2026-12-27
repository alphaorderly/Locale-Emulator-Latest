#pragma once
// The injected core runs before kernel32 process initialization. Keep the
// native CRT formatting ABI instead of pulling the UCRT locale/startup system
// into that early phase. Definitions come from the running Windows ntdll.
extern "C" {
int __cdecl LeNativeSwprintf(wchar_t*, const wchar_t*, ...);
int __cdecl LeNativeSnprintf(char*, size_t, const char*, ...);
int __cdecl LeNativeSnwprintf(wchar_t*, size_t, const wchar_t*, ...);
int __cdecl LeNativeVsnwprintf(wchar_t*, size_t, const wchar_t*, va_list);
int __cdecl LeNativeVsnprintf(char*, size_t, const char*, va_list);
int __cdecl LeNativeVscwprintf(const wchar_t*, va_list);
int __cdecl LeNativeVsprintf(char*, const char*, va_list);
}
#define swprintf LeNativeSwprintf
#define _snprintf LeNativeSnprintf
#define _snwprintf LeNativeSnwprintf
#define _vsnwprintf LeNativeVsnwprintf
#define _vsnprintf LeNativeVsnprintf
#define _vscwprintf LeNativeVscwprintf
#define vsprintf LeNativeVsprintf
