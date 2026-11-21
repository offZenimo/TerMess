#pragma once

#include "options.hpp"
#include <cstddef>
#include <string>
#include <string_view>

namespace protocol {

inline constexpr int defaultPort = 5555;
inline constexpr std::size_t maxLineLength = 1024;
inline constexpr std::size_t maxNameLength = 24;
inline constexpr std::size_t maxResponseLength = maxLineLength + maxNameLength;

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

inline void trimCarriageReturn(std::string& line) {
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
}

}  // namespace protocol
