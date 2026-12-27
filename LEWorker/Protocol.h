#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace le::wire {
constexpr std::uint32_t Magic = 0x3157454c;
constexpr std::uint16_t Version = 1;
constexpr std::uint32_t MaxPayload = 1048576;
constexpr std::size_t HeaderSize = 12;

enum class Kind : std::uint16_t { Request = 1, Started = 2, Completed = 3, Failed = 4, SaveProfile = 5, RedirectedRequest = 6 };
enum Flags : std::uint32_t {
    HookUi = 1, RedirectRegistry = 2, AdvancedRedirection = 4, Suspended = 8, RegionPatch = 16
};

inline void Put16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}
inline void Put32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned i = 0; i != 4; ++i)
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
inline void Put64(std::vector<std::uint8_t>& bytes, std::uint64_t value) {
    Put32(bytes, static_cast<std::uint32_t>(value));
    Put32(bytes, static_cast<std::uint32_t>(value >> 32));
}
inline void PutString(std::vector<std::uint8_t>& bytes, const std::wstring& value) {
    if (value.size() > MaxPayload / sizeof(wchar_t))
        throw std::invalid_argument("String exceeds the worker protocol limit.");
    Put32(bytes, static_cast<std::uint32_t>(value.size() * sizeof(wchar_t)));
    for (const auto ch : value) Put16(bytes, static_cast<std::uint16_t>(ch));
}

class Reader {
    const std::vector<std::uint8_t>& bytes_;
    std::size_t position_ = 0;
public:
    explicit Reader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    std::uint16_t Get16() {
        Require(2);
        const auto value = static_cast<std::uint16_t>(bytes_[position_]) |
            static_cast<std::uint16_t>(bytes_[position_ + 1] << 8);
        position_ += 2;
        return static_cast<std::uint16_t>(value);
    }
    std::uint32_t Get32() {
        Require(4);
        std::uint32_t value = 0;
        for (unsigned i = 0; i != 4; ++i)
            value |= static_cast<std::uint32_t>(bytes_[position_++]) << (8 * i);
        return value;
    }
    std::uint64_t Get64() {
        const auto low = Get32();
        const auto high = Get32();
        return low | (static_cast<std::uint64_t>(high) << 32);
    }
    std::wstring GetString() {
        const auto length = Get32();
        if (length % sizeof(wchar_t) != 0)
            throw std::invalid_argument("Invalid UTF-16 byte count.");
        Require(length);
        std::wstring value;
        value.reserve(length / sizeof(wchar_t));
        for (std::uint32_t i = 0; i < length; i += sizeof(wchar_t)) {
            const auto ch = Get16();
            if (ch == 0) throw std::invalid_argument("Embedded NUL in request string.");
            value.push_back(static_cast<wchar_t>(ch));
        }
        return value;
    }
    void RequireEnd() const {
        if (position_ != bytes_.size())
            throw std::invalid_argument("Unexpected data after worker request.");
    }
private:
    void Require(std::size_t length) const {
        if (length > bytes_.size() - position_)
            throw std::invalid_argument("Truncated worker message.");
    }
};

struct Header {
    Kind kind;
    std::uint32_t payloadBytes;
};
inline Header ParseHeader(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() != HeaderSize) throw std::invalid_argument("Invalid worker header size.");
    Reader reader(bytes);
    if (reader.Get32() != Magic || reader.Get16() != Version)
        throw std::invalid_argument("Unsupported worker protocol.");
    const auto kind = static_cast<Kind>(reader.Get16());
    const auto length = reader.Get32();
    if (kind < Kind::Request || kind > Kind::RedirectedRequest || length > MaxPayload)
        throw std::invalid_argument("Invalid worker message kind or size.");
    return {kind, length};
}
inline std::vector<std::uint8_t> MakeHeader(Kind kind, std::uint32_t length) {
    if (length > MaxPayload) throw std::invalid_argument("Worker payload exceeds the limit.");
    std::vector<std::uint8_t> header;
    Put32(header, Magic);
    Put16(header, Version);
    Put16(header, static_cast<std::uint16_t>(kind));
    Put32(header, length);
    return header;
}

struct Request {
    std::uint32_t ansi, oem, localeId, charset, flags;
    std::wstring application, commandLine, directory, localeName, timeZoneId;
};
inline Request ParseRequest(const std::vector<std::uint8_t>& bytes) {
    Reader reader(bytes);
    Request request{};
    request.ansi = reader.Get32();
    request.oem = reader.Get32();
    request.localeId = reader.Get32();
    request.charset = reader.Get32();
    request.flags = reader.Get32();
    request.application = reader.GetString();
    request.commandLine = reader.GetString();
    request.directory = reader.GetString();
    request.localeName = reader.GetString();
    request.timeZoneId = reader.GetString();
    reader.RequireEnd();
    if ((request.flags & ~31u) != 0 || request.application.empty() ||
        request.localeName.empty() || request.timeZoneId.empty() ||
        request.application.size() > 32767 || request.directory.size() > 32767 ||
        request.commandLine.size() >= 32767)
        throw std::invalid_argument("Invalid launch request.");
    return request;
}

struct ProfileRequest {
    std::uint32_t flags;
    std::wstring path, name, guid, parameter, location, timeZone;
};
inline ProfileRequest ParseProfileRequest(const std::vector<std::uint8_t>& bytes) {
    Reader reader(bytes);
    ProfileRequest request{};
    request.flags = reader.Get32();
    request.path = reader.GetString();
    request.name = reader.GetString();
    request.guid = reader.GetString();
    request.parameter = reader.GetString();
    request.location = reader.GetString();
    request.timeZone = reader.GetString();
    reader.RequireEnd();
    if ((request.flags & ~63u) != 0 || request.path.empty() || request.name.empty() ||
        request.guid.empty() || request.location.empty() || request.timeZone.empty())
        throw std::invalid_argument("Invalid profile-save request.");
    return request;
}
}
