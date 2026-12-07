#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>

#include "bluetooth_nearby.hpp"
#include "bluetooth_conversation.hpp"
#include <algorithm>
#include <cstdio>

namespace {
using bluetooth::Result;

std::string formatAddress(BTH_ADDR address) {
    char text[18];
    std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X",
                  unsigned(address >> 40) & 255, unsigned(address >> 32) & 255,
                  unsigned(address >> 24) & 255, unsigned(address >> 16) & 255,
                  unsigned(address >> 8) & 255, unsigned(address) & 255);
    return text;
}

bool parseAddress(std::string_view text, BTH_ADDR& address) {
    if (text.size() != 17) return false;
    BTH_ADDR value = 0;
    for (int i = 0; i < 6; ++i) {
        const char* p = text.data() + 3*i;
        unsigned byte = 0;
        auto parsed = std::from_chars(p, p + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != p + 2 || (i < 5 && p[2] != ':'))
            return false;
        value = (value << 8) | byte;
    }
    address = value;
    return value != 0;
}

bool sendFrame(SOCKET fd, std::string text) {
    text.push_back('\n');
    std::string_view rest(text);
    while (!rest.empty()) {
        int sent = send(fd, rest.data(), static_cast<int>(rest.size()), 0);
        if (sent <= 0) return false;
        rest.remove_prefix(sent);
    }
    return true;
}

int socketError(const char* operation) {
    std::cerr << operation << " failed (Winsock " << WSAGetLastError() << ").\n";
    return 1;
}

// Read keyboard events without blocking socket reception on a partially typed line.
class ConsoleInput {
public:
    HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);

    template<class Conversation>
    Result read(Conversation& conversation) {
        INPUT_RECORD events[64];
        DWORD count = 0;
        if (!ReadConsoleInputW(handle, events, 64, &count)) return Result::error;
        for (DWORD i = 0; i < count; ++i) {
            const auto& key = events[i].Event.KeyEvent;
            if (events[i].EventType != KEY_EVENT || !key.bKeyDown) continue;
            for (WORD repeat = 0; repeat < key.wRepeatCount; ++repeat) {
                wchar_t c = key.uChar.UnicodeChar;
                if (c == L'\r') {
                    std::cout << std::endl;
                    char bytes[bluetooth::messageLimit];
                    int length = line.empty() ? 0 : WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                        line.data(), static_cast<int>(line.size()), bytes, sizeof(bytes), nullptr, nullptr);
                    Result result = Result::running;
                    if (overflow || (!line.empty() && length == 0))
                        std::cerr << "Use up to 512 bytes of UTF-8 text.\n";
                    else
                        result = conversation.input(std::string(bytes, length));
                    line.clear();
                    overflow = false;
                    if (result != Result::running) return result;
                } else if (c == L'\b' && !line.empty() && !overflow) {
                    const wchar_t last = line.back();
                    line.pop_back();
                    if (last >= 0xdc00 && last <= 0xdfff && !line.empty()) line.pop_back();
                    std::cout << "\b \b" << std::flush;
                } else if (c >= L' ' && c != 127 && !overflow) {
                    if (line.size() == bluetooth::messageLimit) {
                        overflow = true;
                        continue;
                    }
                    line.push_back(c);
                    DWORD written;
                    WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), &c, 1, &written, nullptr);
                }
            }
        }
        return Result::running;
    }
private:
    std::wstring line;
    bool overflow = false;
};

template<class Conversation>
Result readPipe(ConsoleInput& input, Conversation& conversation, std::string& line) {
    DWORD available = 0;
    if (!PeekNamedPipe(input.handle, nullptr, 0, nullptr, &available, nullptr)) {
        return GetLastError() == ERROR_BROKEN_PIPE ? Result::closed : Result::error;
    }
    if (available == 0) {
        return Result::running;
    }
    char buffer[bluetooth::messageLimit + 6];
    DWORD count = 0;
    if (!ReadFile(input.handle, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr)) {
        return Result::error;
    }
    for (DWORD i = 0; i < count; ++i) {
        const auto c = static_cast<unsigned char>(buffer[i]);
        if (c == '\n') {
            const auto result = conversation.input(line);
            line.clear();
            if (result != Result::running) {
                return result;
            }
        } else if (line.size() == bluetooth::messageLimit + 5 || c < 32 || c == 127) {
            return Result::error;
        } else {
            line.push_back(static_cast<char>(c));
        }
    }
    return Result::running;
}

int chat(SOCKET fd, const std::string& name, bool host, bool control) {
    ConsoleInput input;
    std::string pipeLine;
    bluetooth::Conversation conversation(name, host, [fd](const std::string& line) { return sendFrame(fd, line); }, control);
    for (;;) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);
        timeval timeout{0, 50000};
        int ready = select(0, &readable, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) return socketError("select");
        if (ready) {
            char buffer[1024];
            int count = recv(fd, buffer, sizeof(buffer), 0);
            if (count == SOCKET_ERROR) return socketError("recv");
            if (count == 0) {
                std::cout << "Connection closed." << std::endl;
                return 0;
            }
            if (conversation.receive({buffer, static_cast<std::size_t>(count)}) == Result::error)
                return 1;
        }
        if (control) {
            const auto result = readPipe(input, conversation, pipeLine);
            if (result != Result::running) return result == Result::error;
            continue;
        }
        DWORD wait = WaitForSingleObject(input.handle, 0);
        if (wait == WAIT_FAILED) return 1;
        if (wait == WAIT_OBJECT_0) {
            Result result = input.read(conversation);
            if (result != Result::running) return result == Result::error;
        }
    }
}

int run(const std::string& name, bool host, SOCKADDR_BTH address, bool control) {
    SOCKET fd = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (fd == INVALID_SOCKET) return socketError("Bluetooth socket");
    auto* addr = reinterpret_cast<sockaddr*>(&address);
    int status;
    if (host) {
        if (bind(fd, addr, sizeof(address)) || listen(fd, 1)) {
            status = socketError("Bluetooth listen");
        } else {
            int length = sizeof(address);
            if (getsockname(fd, addr, &length) == 0 && address.btAddr)
                std::cout << "Local Bluetooth address: " << formatAddress(address.btAddr) << std::endl;
            if (control) std::cout << "LISTENING" << std::endl;
            else std::cout << "Listening on RFCOMM channel " << bluetooth::channel << std::endl;
            length = sizeof(address);
            SOCKET peer = accept(fd, addr, &length);
            if (peer == INVALID_SOCKET) status = socketError("accept");
            else {
                closesocket(fd);
                std::cout << (control ? "REQUEST " : "Incoming Bluetooth request from ")
                          << formatAddress(address.btAddr) << std::endl;
                status = chat(peer, name, true, control);
                closesocket(peer);
                return status;
            }
        }
    } else if (connect(fd, addr, sizeof(address))) {
        status = socketError("Bluetooth connect");
    } else {
        status = chat(fd, name, false, control);
    }
    closesocket(fd);
    return status;
}
} // namespace

int main(int argc, char** argv) {
    const bool control = argc == 4 && std::string_view(argv[2]) == "--bluetooth-control";
    if (argc != 4 || !protocol::isValidName(argv[1]) || (!control && std::string_view(argv[2]) != "--bluetooth")) {
        std::cerr << "Usage: termess-client.exe <nickname> --bluetooth listen|visible|scan|AA:BB:CC:DD:EE:FF\n";
        return 1;
    }
    SOCKADDR_BTH address{};
    address.addressFamily = AF_BTH;
    address.port = bluetooth::channel;
    const bool host = std::string_view(argv[3]) == "listen";
    const std::string_view command(argv[3]);
    const bool discovery = command == "scan" || command == "visible" || command == "address";
    BTH_ADDR remote = 0;
    if (!host && !discovery && !parseAddress(argv[3], remote)) {
        std::cerr << "Invalid Bluetooth address. Use AA:BB:CC:DD:EE:FF.\n";
        return 1;
    }
    address.btAddr = remote;
    DWORD mode;
    if (!control && !discovery && !GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)) {
        std::cerr << "Run the client in an interactive Windows terminal.\n";
        return 1;
    }
    WSADATA data{};
    int error = WSAStartup(MAKEWORD(2, 2), &data);
    if (error) {
        std::cerr << "WSAStartup failed (" << error << ").\n";
        return 1;
    }
    const UINT previousCodePage = GetConsoleOutputCP();
    if (!control) SetConsoleOutputCP(CP_UTF8);
    int status;
    if (command == "address") status = nearby::printLocalAddress();
    else if (command == "visible") status = nearby::advertise(argv[1]);
    else if (command == "scan") status = nearby::scan();
    else status = run(argv[1], host, address, control);
    if (!control) SetConsoleOutputCP(previousCodePage);
    WSACleanup();
    return status;
}
