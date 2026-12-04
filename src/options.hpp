#pragma once

#include <arpa/inet.h>

#include <charconv>
#include <string_view>

namespace options {

template <typename Integer>
bool parseInteger(std::string_view text, Integer& value, Integer minimum, Integer maximum) {
    if (text.empty()) {
        return false;
    }
    Integer parsed{};
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end || parsed < minimum || parsed > maximum) {
        return false;
    }
    value = parsed;
    return true;
}

inline bool parseAddress(const char* host, int port, sockaddr_in& address) {
    address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    return inet_pton(AF_INET, host, &address.sin_addr) == 1;
}

}  // namespace options
