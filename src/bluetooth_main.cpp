#include "bluetooth.hpp"
#include "bluetooth_nearby.hpp"
#include "protocol.hpp"

#include <iostream>

int main(int argc, char** argv) {
    if (argc != 4 || !protocol::isValidName(argv[1]) || std::string_view(argv[2]) != "--bluetooth-control") {
        std::cerr << "Usage: termess-bluetooth <nick> --bluetooth-control listen|visible|scan|<address>\n";
        return 1;
    }
    const std::string_view target(argv[3]);
    if (target == "address") return nearby::printLocalAddress();
    if (target == "scan") {
        return nearby::scan();
    }
    if (target == "visible") {
        return nearby::advertise(argv[1]);
    }
    return bluetoothChat(argv[1], target, true);
}
