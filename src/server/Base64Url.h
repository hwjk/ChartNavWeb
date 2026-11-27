#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace chartnav {

// Chart ids are base64url-encoded chart keys (relative paths). Encoding keeps
// slashes, spaces and non-ASCII file names out of URLs without inventing an
// index that would go stale after a rescan.
inline std::string base64UrlEncode(std::string_view input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((input.size() + 2) / 3 * 4);
    std::size_t i = 0;
    while (i + 3 <= input.size()) {
        const std::uint32_t value =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 2]));
        out.push_back(kAlphabet[(value >> 18) & 0x3F]);
        out.push_back(kAlphabet[(value >> 12) & 0x3F]);
        out.push_back(kAlphabet[(value >> 6) & 0x3F]);
        out.push_back(kAlphabet[value & 0x3F]);
        i += 3;
    }
    const std::size_t remaining = input.size() - i;
    if (remaining == 1) {
        const std::uint32_t value =
            static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16;
        out.push_back(kAlphabet[(value >> 18) & 0x3F]);
        out.push_back(kAlphabet[(value >> 12) & 0x3F]);
    } else if (remaining == 2) {
        const std::uint32_t value =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1])) << 8);
        out.push_back(kAlphabet[(value >> 18) & 0x3F]);
        out.push_back(kAlphabet[(value >> 12) & 0x3F]);
        out.push_back(kAlphabet[(value >> 6) & 0x3F]);
    }
    return out;
}

inline bool base64UrlDecode(std::string_view input, std::string& out) {
    out.clear();
    if (input.size() > 4096 || input.size() % 4 == 1) {
        return false;
    }
    auto valueOf = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-') return 62;
        if (c == '_') return 63;
        return -1;
    };
    std::uint32_t buffer = 0;
    int bits = 0;
    out.reserve(input.size() / 4 * 3);
    for (const char c : input) {
        const int value = valueOf(c);
        if (value < 0) {
            return false;
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return true;
}

}  // namespace chartnav