#include "protocol.hpp"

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
constexpr int channel = 17;
constexpr std::size_t messageLimit = 512;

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

int chat(int fd, const std::string& name, bool host) {
    std::string peer, network, input;
    bool discard = false;
    bool approved = !host;
    if (host) std::cout << "Type /accept or /reject." << std::endl;
    else std::cout << "Waiting for approval. Type /quit to cancel." << std::endl;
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
            if (!approved) return 1;
            for (ssize_t i = 0; i < n; ++i) {
                unsigned char c = bytes[i];
                if (c == '\n') {
                    if (peer.empty()) {
                        if (network.compare(0, 5, "NAME ") != 0 ||
                            !protocol::isValidName(network.substr(5))) return 1;
                        peer = network.substr(5);
                        if (!host && !sendFrame(fd, "NAME " + name)) return 1;
                        std::cout << "Chat with " << peer << ". Type text or /quit." << std::endl;
                    } else {
                        std::cout << peer << ": " << network << std::endl;
                    }
                    network.clear();
                } else {
                    if (network.size() == messageLimit || c < 32 || c == 127) return 1;
                    network.push_back(c);
                }
            }
        }
        if (events[1].revents) {
            char c;
            auto n = read(STDIN_FILENO, &c, 1);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n < 0;
            if (c != '\n') {
                if (input.size() == messageLimit || static_cast<unsigned char>(c) < 32 || c == 127)
                    discard = true;
                if (!discard) input.push_back(c);
                continue;
            }
            if (discard) std::cerr << "Use up to 512 bytes of printable text.\n";
            else if (input == "/quit" || (!approved && input == "/reject")) return 0;
            else if (!approved && input == "/accept") {
                approved = true;
                if (!sendFrame(fd, "NAME " + name)) return 1;
            } else if (peer.empty()) std::cerr << "Connection pending.\n";
            else if (!input.empty() && !sendFrame(fd, input)) return 1;
            input.clear();
            discard = false;
        }
    }
}
} // namespace

int bluetoothChat(const std::string& name, std::string_view target) {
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
        std::cout << "Waiting for a Bluetooth connection on channel 17." << std::endl;
        socklen_t len = sizeof(address);
        int incoming = accept(fd, addr, &len);
        close(fd);
        if (incoming < 0) { std::perror("Bluetooth accept"); return 1; }
        fd = incoming;
        auto& b = address.rc_bdaddr.b;
        std::printf("Incoming Bluetooth request from %02X:%02X:%02X:%02X:%02X:%02X\n",
                    b[5], b[4], b[3], b[2], b[1], b[0]);
    } else if (connect(fd, addr, sizeof(address)) < 0) {
        std::perror("Bluetooth connect");
        close(fd);
        return 1;
    }
    const int status = chat(fd, name, host);
    close(fd);
    return status;
}
#else
#include <iostream>
int bluetoothChat(const std::string&, std::string_view) {
    std::cerr << "Bluetooth chat requires Linux and a build with BlueZ headers.\n";
    return 1;
}
#endif
