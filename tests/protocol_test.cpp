#include "../src/protocol.hpp"

#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char* description) {
    if (!condition) {
        std::cerr << "Failed: " << description << '\n';
        std::exit(1);
    }
}

}  // namespace

int main() {
    require(protocol::parsePort("1") == 1, "minimum port");
    require(protocol::parsePort("65535") == 65535, "maximum port");
    for (const auto invalid : {"", "0", "65536", "-1", " 80", "80abc", "99999999999"}) {
        require(protocol::parsePort(invalid) == 0, "invalid port");
    }

    require(protocol::isValidName("Alice_9"), "letters, digits and underscore");
    require(protocol::isValidName(std::string(protocol::maxNameLength, 'a')), "maximum nickname length");
    require(!protocol::isValidName(std::string(protocol::maxNameLength + 1, 'a')), "oversized nickname");
    for (const auto invalid : {"", "a b", "a-b", "a\n", "Алиса"}) {
        require(!protocol::isValidName(invalid), "invalid nickname");
    }

    std::string line = "SEND alice hi\r";
    protocol::trimCarriageReturn(line);
    require(line == "SEND alice hi", "remove a trailing carriage return");
    protocol::trimCarriageReturn(line);
    require(line == "SEND alice hi", "preserve a line without a trailing carriage return");
    line.clear();
    protocol::trimCarriageReturn(line);
    require(line.empty(), "preserve an empty line");
}
