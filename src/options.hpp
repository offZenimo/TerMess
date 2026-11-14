#pragma once

#include "integer.hpp"

#include <arpa/inet.h>

namespace options {

inline bool parseAddress(const char* host, int port, sockaddr_in& address) {
    address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    return inet_pton(AF_INET, host, &address.sin_addr) == 1;
}

}  // namespace options
