#include "bluetooth_nearby.hpp"
#include "protocol.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <bluetoothapis.h>
#elif defined(TERMESS_BLUEZ_DISCOVERY)
#include <sys/socket.h>
#include <bluetooth/bluetooth.h>
#include <bluetooth/hci.h>
#include <bluetooth/hci_lib.h>
#include <bluetooth/rfcomm.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <cstdlib>
#endif

#include <chrono>
#include <cstdio>
#include <iostream>

namespace nearby {
#if defined(_WIN32) || defined(TERMESS_BLUEZ_DISCOVERY)
namespace {
using Clock = std::chrono::steady_clock;

#ifdef _WIN32
using Address = SOCKADDR_BTH;
using Handle = SOCKET;
constexpr Handle invalid = INVALID_SOCKET;

Address endpoint(BTH_ADDR device = 0) {
    Address address{};
    address.addressFamily = AF_BTH;
    address.btAddr = device;
    address.port = presenceChannel;
    return address;
}

Handle openSocket() { return socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM); }
void release(Handle fd) { closesocket(fd); }
bool pending() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool nonblocking(Handle fd) {
    u_long enabled = 1;
    return ioctlsocket(fd, FIONBIO, &enabled) == 0;
}
bool ready(Handle fd, bool writing, int milliseconds) {
    fd_set events;
    FD_ZERO(&events);
    FD_SET(fd, &events);
    timeval timeout{milliseconds / 1000, (milliseconds % 1000) * 1000};
    return select(0, writing ? nullptr : &events, writing ? &events : nullptr, nullptr, &timeout) == 1;
}
#else
using Address = sockaddr_rc;
using Handle = int;
constexpr Handle invalid = -1;

Address endpoint(bdaddr_t device = {}) {
    Address address{};
    address.rc_family = AF_BLUETOOTH;
    address.rc_bdaddr = device;
    address.rc_channel = presenceChannel;
    return address;
}

Handle openSocket() { return socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM); }
void release(Handle fd) { close(fd); }
bool pending() { return errno == EINPROGRESS || errno == EAGAIN || errno == EWOULDBLOCK; }
bool nonblocking(Handle fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
bool ready(Handle fd, bool writing, int milliseconds) {
    pollfd event{fd, static_cast<short>(writing ? POLLOUT : POLLIN), 0};
    return poll(&event, 1, milliseconds) == 1;
}
#endif

struct Socket {
    Handle fd;
    explicit Socket(Handle fd) : fd(fd) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (fd != invalid) release(fd); }
};

std::string readAnnouncement(Handle fd) {
    // Only list a live, complete TerMess announcement, even for remembered devices.
    std::string frame;
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    while (frame.size() <= signature.size() + protocol::maxNameLength) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0 || !ready(fd, false, static_cast<int>(remaining))) return {};
        char bytes[64];
        int n = recv(fd, bytes, sizeof(bytes), 0);
        if (n <= 0) return {};
        frame.append(bytes, n);
        if (frame.back() != '\n') continue;
        frame.pop_back();
        if (frame.compare(0, signature.size(), signature) != 0) return {};
        const auto nickname = frame.substr(signature.size());
        if (!protocol::isValidName(nickname)) return {};
        return nickname;
    }
    return {};
}

bool probe(Address address, const unsigned char* device) {
    Socket socket(openSocket());
    if (socket.fd == invalid || !nonblocking(socket.fd)) return false;
    if (connect(socket.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        if (!pending() || !ready(socket.fd, true, 2500)) return false;
        int error = 0;
#ifdef _WIN32
        int length = sizeof(error);
#else
        socklen_t length = sizeof(error);
#endif
        if (getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) || error)
            return false;
    }

    const auto nickname = readAnnouncement(socket.fd);
    if (nickname.empty()) return false;
    std::printf("%s  %02X:%02X:%02X:%02X:%02X:%02X\n", nickname.c_str(),
                device[5], device[4], device[3], device[2], device[1], device[0]);
    std::fflush(stdout);
    return true;
}

int failure(const char* operation) {
#ifdef _WIN32
    const int error = WSAGetLastError();
    std::cerr << operation << " failed (Winsock " << error << ").\n";
#else
    std::perror(operation);
#endif
    return 1;
}
} // namespace

int advertise(const std::string& nickname) {
    Socket listener(openSocket());
    if (listener.fd == invalid) return failure("Bluetooth socket");
    auto address = endpoint();
    if (bind(listener.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener.fd, 4))
        return failure("TerMess visibility");
    std::cout << "Visible as " << nickname << ". Press Ctrl+C to turn visibility off." << std::endl;
    const std::string frame = std::string(signature) + nickname + "\n";
    for (;;) {
        Socket peer(accept(listener.fd, nullptr, nullptr));
        if (peer.fd == invalid) return failure("Bluetooth accept");
        if (!nonblocking(peer.fd)) continue;
        std::size_t offset = 0;
        while (offset < frame.size() && ready(peer.fd, true, 500)) {
            int n = send(peer.fd, frame.data() + offset, static_cast<int>(frame.size() - offset), 0);
            if (n <= 0) break;
            offset += n;
        }
    }
}

int scan() {
    std::cout << "Searching for visible TerMess users..." << std::endl;
    bool found = false;
#ifdef _WIN32
    // Select a real radio so a machine without an adapter reports an actionable error.
    BLUETOOTH_FIND_RADIO_PARAMS radioParams{sizeof(radioParams)};
    HANDLE radio;
    auto radios = BluetoothFindFirstRadio(&radioParams, &radio);
    if (!radios) {
        std::cerr << "No Bluetooth radio available. Check the adapter and enable Bluetooth.\n";
        return 1;
    }
    BluetoothFindRadioClose(radios);
    BLUETOOTH_DEVICE_SEARCH_PARAMS search{};
    search.dwSize = sizeof(search);
    search.hRadio = radio;
    search.fReturnAuthenticated = search.fReturnRemembered = TRUE;
    search.fReturnUnknown = search.fReturnConnected = TRUE;
    search.fIssueInquiry = TRUE;
    search.cTimeoutMultiplier = 4;
    BLUETOOTH_DEVICE_INFO info{};
    info.dwSize = sizeof(info);
    auto devices = BluetoothFindFirstDevice(&search, &info);
    DWORD result = GetLastError();
    if (devices) {
        do {
            if (probe(endpoint(info.Address.ullLong), info.Address.rgBytes)) found = true;
        } while (BluetoothFindNextDevice(devices, &info));
        result = GetLastError();
        BluetoothFindDeviceClose(devices);
    }
    CloseHandle(radio);
    if (result != ERROR_NO_MORE_ITEMS) {
        std::cerr << "Bluetooth inquiry failed (" << result << ").\n";
        return 1;
    }
#else
    const int adapter = hci_get_route(nullptr);
    if (adapter < 0) return failure("Bluetooth radio unavailable");
    inquiry_info* devices = nullptr;
    int count = hci_inquiry(adapter, 4, 255, nullptr, &devices, IREQ_CACHE_FLUSH);
    if (count < 0) return failure("Bluetooth inquiry");
    for (int i = 0; i < count; ++i) {
        auto device = devices[i].bdaddr;
        if (probe(endpoint(device), device.b)) found = true;
    }
    std::free(devices);
#endif
    if (!found) std::cout << "No visible TerMess users found.\n";
    return 0;
}
#else
int scan() {
    std::cerr << "Bluetooth discovery requires a Windows or BlueZ-enabled Linux build.\n";
    return 1;
}
int advertise(const std::string&) { return scan(); }
#endif
int printLocalAddress() {
    unsigned char bytes[6]{};
#if defined(_WIN32)
    BLUETOOTH_FIND_RADIO_PARAMS params{sizeof(params)};
    HANDLE radio;
    const auto handle = BluetoothFindFirstRadio(&params, &radio);
    if (!handle) return 1;
    BluetoothFindRadioClose(handle);
    BLUETOOTH_RADIO_INFO info{};
    info.dwSize = sizeof(info);
    const auto result = BluetoothGetRadioInfo(radio, &info);
    CloseHandle(radio);
    if (result != ERROR_SUCCESS || info.address.ullLong == 0) return 1;
    for (int i = 0; i < 6; ++i) bytes[i] = info.address.rgBytes[i];
#elif defined(TERMESS_BLUEZ_DISCOVERY)
    const int adapter = hci_get_route(nullptr);
    hci_dev_info info{};
    if (adapter < 0 || hci_devinfo(adapter, &info) < 0) return 1;
    for (int i = 0; i < 6; ++i) bytes[i] = info.bdaddr.b[i];
#else
    return 1;
#endif
    std::printf("%02X:%02X:%02X:%02X:%02X:%02X\n", unsigned(bytes[5]), unsigned(bytes[4]),
        unsigned(bytes[3]), unsigned(bytes[2]), unsigned(bytes[1]), unsigned(bytes[0]));
    return 0;
}

}
