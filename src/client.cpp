#include "options.hpp"
#include "protocol.hpp"
#include "transport.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <thread>
#include <utility>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

int bluetoothChat(const std::string& name, std::string_view target);

namespace {

bool sendLine(const Transport& transport, std::string line) {
    line.push_back('\n');
    std::string_view remaining = line;
    while (!remaining.empty()) {
        const auto sent = transport.transmit(remaining.data(), remaining.size());
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            std::cerr << "Could not send data to the server.\n";
            return false;
        }
        remaining.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
}

std::string readDeviceKey(const char* path) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd == -1) {
        return {};
    }
    struct stat properties{};
    char bytes[66];
    std::size_t count = 0;
    if (fstat(fd, &properties) == 0 && S_ISREG(properties.st_mode) && properties.st_uid == geteuid() &&
        (properties.st_mode & (S_IRWXG | S_IRWXO)) == 0) {
        while (count < sizeof(bytes)) {
            const auto received = read(fd, bytes + count, sizeof(bytes) - count);
            if (received == -1 && errno == EINTR) {
                continue;
            }
            if (received <= 0) {
                if (received == -1) {
                    count = 0;
                }
                break;
            }
            count += static_cast<std::size_t>(received);
        }
    }
    close(fd);
    if (count == 65 && bytes[64] == '\n') {
        --count;
    }
    return {bytes, count};
}

constexpr std::string_view help =
    "/msg <user> <text>  /send <user> <text>  /reply <user> <id> <text>\n"
    "/edit <id> <text>  /delete <id>  /read <id>  /history <user>\n"
    "/join <room>  /leave <room>  /post <room> <text>\n"
    "/status <online|away|busy>  /who <user>  /find <prefix>\n"
    "/profile [user]  /setprofile <display|bio|avatar> [value]  /quit";

class Session {
public:
    Session(std::string_view name, std::string_view key) : name(name), key(key) {}

    enum class Result { finished, disconnected, failed };

    Result run(const Transport& connection) {
        transport = &connection;
        registered = false;
        responses.clear();
        const auto login = key.empty() ? "NAME " + name : "AUTH " + name + " " + key;
        if (!sendLine(connection, login)) {
            return Result::disconnected;
        }
        while (!finished) {
            pollfd watched[] = {{connection.descriptor(), POLLIN, 0}, {registered && !quitting ? STDIN_FILENO : -1, POLLIN, 0}};
            const bool pending = connection.pending();
            const int ready = poll(watched, 2, pending ? 0 : (registered && !quitting ? -1 : 3000));
            if (ready == 0 && !pending) {
                std::cerr << "Server did not respond.\n";
                return Result::disconnected;
            }
            if (ready == -1) {
                if (errno == EINTR) {
                    continue;
                }
                std::perror("poll");
                return Result::failed;
            }
            if (watched[0].revents & (POLLERR | POLLNVAL)) {
                return Result::disconnected;
            }
            if ((pending || (watched[0].revents & (POLLIN | POLLHUP))) && !readServer()) {
                return rejected ? Result::failed : Result::disconnected;
            }
            if (!finished && (watched[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) && !readInput()) {
                return inputFailed ? Result::failed : Result::disconnected;
            }
        }
        return Result::finished;
    }

    bool canReconnect() const { return connectedOnce && !quitting; }
    bool confirmed() const { return registered; }

private:
    const Transport* transport = nullptr;
    const std::string name;
    const std::string key;
    std::string input;
    std::string responses;
    bool registered = false;
    bool connectedOnce = false;
    bool rejected = false;
    bool inputFailed = false;
    bool skippingLongLine = false;
    bool quitting = false;
    bool finished = false;

    bool readServer() {
        char buffer[4096];
        const auto received = transport->receive(buffer, sizeof(buffer));
        if (received < 0 && errno == EINTR) {
            return true;
        }
        if (received <= 0) {
            std::cerr << "Connection lost.\n";
            return false;
        }

        responses.append(buffer, static_cast<std::size_t>(received));
        for (auto newline = responses.find('\n'); newline != std::string::npos; newline = responses.find('\n')) {
            if (newline > protocol::maxResponseLength) {
                break;
            }
            const std::string line = responses.substr(0, newline);
            responses.erase(0, newline + 1);
            if (!registered) {
                if (line != "OK NAME") {
                    rejected = true;
                    std::cerr << "Could not set nickname: " << line << '\n';
                    return false;
                }
                registered = true;
                connectedOnce = true;
                std::cout << "Connected as " << name << ". Use /help for commands." << std::endl;
            } else if (line == "BYE") {
                finished = true;
                return true;
            } else if (line.compare(0, 4, "MSG ") == 0) {
                const auto separator = line.find(' ', 4);
                if (separator != std::string::npos) {
                    std::cout << line.substr(4, separator - 4) << ": "
                              << line.substr(separator + 1) << std::endl;
                }
            } else if (line == "OK SEND") {
                std::cout << "Sent." << std::endl;
            } else if (!showEvent(line)) {
                return false;
            }
        }
        if (responses.size() > protocol::maxResponseLength) {
            std::cerr << "Server response is too long.\n";
            return false;
        }
        return true;
    }

    bool showEvent(const std::string& line) {
        if (line.compare(0, 5, "MSG2 ") == 0) {
            std::istringstream fields(line.substr(5));
            std::string id, sender, reply, body;
            if (fields >> id >> sender >> reply && std::getline(fields, body)) {
                std::cout << '[' << id << "] " << sender;
                if (reply != "0") {
                    std::cout << " (reply to " << reply << ')';
                }
                std::cout << ':' << body << std::endl;
                return quitting || sendLine(*transport, "ACK " + id);
            }
        } else if (line.compare(0, 8, "HISTORY ") == 0) {
            std::cout << line << std::endl;
            std::istringstream fields(line.substr(8));
            std::string id, from, to, reply, status, marker;
            if (fields >> id >> from >> to >> reply >> status >> marker &&
                to == name && status == "SENT" && marker == "BODY") {
                return quitting || sendLine(*transport, "ACK " + id);
            }
        } else if (line.compare(0, 5, "ROOM ") == 0) {
            std::istringstream fields(line.substr(5));
            std::string room, sender, body;
            if (fields >> room >> sender && std::getline(fields, body)) {
                std::cout << '[' << room << "] " << sender << ':' << body << std::endl;
            }
        } else if (line.compare(0, 4, "ERR ") == 0) {
            std::cerr << line << '\n';
        } else {
            std::cout << line << std::endl;
        }
        return true;
    }

    bool requestQuit() {
        quitting = true;
        return sendLine(*transport, "QUIT");
    }

    bool handleInput() {
        if (input == "/quit") {
            return requestQuit();
        }
        if (input == "/help") {
            std::cout << help << std::endl;
            return true;
        }

        static constexpr std::pair<std::string_view, std::string_view> commands[] = {
            {"/msg", "SEND"}, {"/send", "SEND2"}, {"/reply", "REPLY"},
            {"/edit", "EDIT"}, {"/delete", "DELETE"}, {"/read", "READ"},
            {"/history", "HISTORY"}, {"/join", "JOIN"}, {"/leave", "LEAVE"},
            {"/post", "POST"}, {"/status", "STATUS"}, {"/who", "WHO"},
            {"/find", "FIND"}, {"/profile", "PROFILE"}, {"/setprofile", "SETPROFILE"}
        };

        const auto separator = input.find(' ');
        const std::string_view command(input.data(), std::min(separator, input.size()));
        for (const auto& [alias, wireCommand] : commands) {
            if (command == alias) {
                std::string line(wireCommand);
                if (separator != std::string::npos) {
                    line.append(input, separator, std::string::npos);
                }
                if (line.size() > protocol::maxLineLength) {
                    std::cerr << "Command is too long.\n";
                    return true;
                }
                return sendLine(*transport, std::move(line));
            }
        }
        if (!input.empty()) {
            std::cerr << "Unknown command. Use /help.\n";
        }
        return true;
    }

    bool readInput() {
        char buffer[4096];
        const auto received = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (received < 0) {
            if (errno == EINTR) {
                return true;
            }
            inputFailed = true;
            std::perror("Could not read terminal input");
            return false;
        }
        if (received == 0) {
            const bool sent = skippingLongLine || finishInputLine();
            input.clear();
            return sent && (quitting || requestQuit());
        }

        for (ssize_t index = 0; index < received && !quitting; ++index) {
            const char character = buffer[index];
            if (character == '\n') {
                const bool sent = skippingLongLine || finishInputLine();
                input.clear();
                skippingLongLine = false;
                if (!sent) {
                    return false;
                }
            } else if (!skippingLongLine) {
                input.push_back(character);
                if (input.size() > protocol::maxLineLength + 1) {
                    std::cerr << "Command is too long.\n";
                    skippingLongLine = true;
                }
            }
        }
        return true;
    }

    bool finishInputLine() {
        protocol::trimCarriageReturn(input);
        if (input.size() > protocol::maxLineLength) {
            std::cerr << "Command is too long.\n";
            return true;
        }
        return handleInput();
    }
};

}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 4 && std::string_view(argv[2]) == "--bluetooth" && protocol::isValidName(argv[1])) {
        std::signal(SIGPIPE, SIG_IGN);
        return bluetoothChat(argv[1], argv[3]);
    }
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: termess-client <nickname> [port [server-ipv4] | --bluetooth listen|visible|scan|address]\n";
        return 1;
    }
    const int port = argc > 2 ? protocol::parsePort(argv[2]) : protocol::defaultPort;
    const char* host = argc > 3 ? argv[3] : "127.0.0.1";
    sockaddr_in address{};
    if (port == 0 || !protocol::isValidName(argv[1]) || !options::parseAddress(host, port, address)) {
        std::cerr << "Use a nickname with 1–24 letters (A–Z), digits, or underscores, a port "
                     "from 1 to 65535, and a numeric IPv4 address.\n";
        return 1;
    }

    std::string key;
    if (const char* path = std::getenv("TERMESS_DEVICE_KEY_FILE"); path != nullptr) {
        if (ntohl(address.sin_addr.s_addr) != INADDR_LOOPBACK) {
            std::cerr << "Account login requires 127.0.0.1. Use a trusted local tunnel for a remote server.\n";
            return 1;
        }
        key = readDeviceKey(path);
        if (!protocol::isValidDeviceKey(key)) {
            std::cerr << "Device key must be 64 lowercase hex characters in a private file you own.\n";
            return 1;
        }
    }

    std::signal(SIGPIPE, SIG_IGN);
    Session session(argv[1], key);
    constexpr int maxRetries = 5;
    for (int attempts = 0; attempts <= maxRetries; ++attempts) {
        if (attempts != 0) {
            std::cerr << "Reconnecting (" << attempts << '/' << maxRetries << ")...\n";
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        const TcpTransport connection(address);
        if (connection.descriptor() == -1) {
            if (attempts == 0) {
                std::perror("Could not connect to server");
                std::cerr << "For offline chat use --bluetooth listen or --bluetooth <address>.\n";
                return 1;
            }
            continue;
        }
        const auto result = session.run(connection);
        if (result == Session::Result::finished) {
            return 0;
        }
        if (result == Session::Result::failed || !session.canReconnect()) {
            return 1;
        }
        if (session.confirmed()) {
            attempts = 0;
        }
    }
    std::cerr << "Could not restore the connection.\n";
    return 1;
}
