#pragma once

#include "integer.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace protocol {

inline constexpr int defaultPort = 5555;
inline constexpr std::size_t maxLineLength = 1024;
inline constexpr std::size_t maxNameLength = 24;
inline constexpr std::size_t maxResponseLength = maxLineLength + 128;
inline constexpr std::size_t maxFileBytes = 5 * 1024 * 1024;
inline constexpr std::size_t maxFileNameBytes = 180;
inline constexpr std::size_t maxFileChunkBytes = 720;
inline constexpr unsigned maxIncomingFiles = 2;
inline constexpr int historyPageSize = 20;
inline constexpr int pinnedHistorySize = 20;

inline int parsePort(std::string_view text) {
    int port = 0;
    options::parseInteger(text, port, 1, 65535);
    return port;
}

inline bool isValidName(std::string_view name) {
    if (name.empty() || name.size() > maxNameLength) {
        return false;
    }
    for (char character : name) {
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') || character == '_')) {
            return false;
        }
    }
    return true;
}

inline bool isValidDeviceKey(std::string_view key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

inline void trimCarriageReturn(std::string& line) {
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
}

}  // namespace protocol
