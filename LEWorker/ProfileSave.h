#pragma once

#include "Protocol.h"
#include <Windows.h>

namespace le::profile {
struct Error : std::exception {
    DWORD code;
    std::wstring message;
    Error(DWORD value, std::wstring text) : code(value), message(std::move(text)) {}
};

// Saves one application profile only. Does not load the emulation core.
void Save(const wire::ProfileRequest& request);
void SelfTest();
}
