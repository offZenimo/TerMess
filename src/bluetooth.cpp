#include "bluetooth.hpp"
#include "bluetooth_nearby.hpp"
#include "bluetooth_conversation.hpp"

#if defined(__linux__) && __has_include(<bluetooth/rfcomm.h>)
#include <sys/socket.h>
#include <bluetooth/bluetooth.h>
#include <bluetooth/rfcomm.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <iostream>

namespace {
using namespace bluetooth;

bool parseAddress(std::string_view text, bdaddr_t& address) {
    if (text.size() != 17) return false;
    for (int i = 0; i < 6; ++i) {
        const char* start = text.data() + i * 3;
        unsigned value = 0;
        const auto result = std::from_chars(start, start + 2, value, 16);
        if (result.ec != std::errc{} || result.ptr != start + 2 ||
            (i < 5 && start[2] != ':')) return false;
        address.b[5 - i] = static_cast<unsigned char>(value);
    }
    return true;
}

bool sendFrame(int fd, std::string line) {
    line.push_back('\n');
    std::string_view rest(line);
    while (!rest.empty()) {
        auto n = send(fd, rest.data(), rest.size(), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        rest.remove_prefix(n);
    }
    return true;
}

int chat(int fd, const std::string& name, bool host, bool control) {
    Conversation conversation(name, host, [fd](const std::string& line) { return sendFrame(fd, line); }, control);
    std::string input;
    bool discard = false;
    for (;;) {
        pollfd events[] = {{fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
        if (poll(events, 2, -1) < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (events[0].revents) {
            char bytes[1024];
            auto n = recv(fd, bytes, sizeof(bytes), 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                std::cout << "Connection closed." << std::endl;
                return n < 0;
            }
            if (conversation.receive({bytes, static_cast<std::size_t>(n)}) == Result::error) return 1;
        }
        if (events[1].revents) {
            char c;
            auto n = read(STDIN_FILENO, &c, 1);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n < 0;
            if (c != '\n') {
                if (input.size() == messageLimit + (control ? 5 : 0) || static_cast<unsigned char>(c) < 32 || c == 127)
                    discard = true;
                if (!discard) input.push_back(c);
                continue;
            }
            if (discard) std::cerr << "Use up to 512 bytes of printable text.\n";
            else {
                const auto result = conversation.input(input);
                if (result != Result::running) return result == Result::error;
            }
            input.clear();
            discard = false;
        }
    }
}
} // namespace

int bluetoothChat(const std::string& name, std::string_view target, bool control) {
    if (target == "scan") return nearby::scan();
    if (target == "visible") return nearby::advertise(name);
    sockaddr_rc address{};
    address.rc_family = AF_BLUETOOTH;
    address.rc_channel = channel;
    const bool host = target == "listen";
    if (!host && !parseAddress(target, address.rc_bdaddr)) {
        std::cerr << "Use listen or a Bluetooth address (AA:BB:CC:DD:EE:FF).\n";
        return 1;
    }
    int fd = socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
    if (fd < 0) { std::perror("Bluetooth socket"); return 1; }
    auto* addr = reinterpret_cast<sockaddr*>(&address);
    if (host) {
        if (bind(fd, addr, sizeof(address)) < 0 || listen(fd, 1) < 0) {
            std::perror("Bluetooth listen");
            close(fd);
            return 1;
        }
        std::cout << (control ? "LISTENING" : "Waiting for a Bluetooth connection on channel 17.") << std::endl;
        socklen_t len = sizeof(address);
        int incoming = accept(fd, addr, &len);
        close(fd);
        if (incoming < 0) { std::perror("Bluetooth accept"); return 1; }
        fd = incoming;
        auto& b = address.rc_bdaddr.b;
        std::printf("%s%02X:%02X:%02X:%02X:%02X:%02X\n",
                    control ? "REQUEST " : "Incoming Bluetooth request from ", b[5], b[4], b[3], b[2], b[1], b[0]);
    } else if (connect(fd, addr, sizeof(address)) < 0) {
        std::perror("Bluetooth connect");
        close(fd);
        return 1;
    }
    const int status = chat(fd, name, host, control);
    close(fd);
    return status;
}
#else
#include <iostream>
int bluetoothChat(const std::string&, std::string_view, bool) {
    std::cerr << "Bluetooth chat requires Linux and a build with BlueZ headers.\n";
    return 1;
}
#endif
