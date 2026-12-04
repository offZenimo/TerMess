#include "protocol.hpp"
#include "transport.hpp"

#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <thread>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <string>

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

class Session {
public:
    explicit Session(std::string_view name) : name(name) {}

    enum class Result { finished, disconnected, failed };

    Result run(const Transport& connection) {
        transport = &connection;
        registered = false;
        responses.clear();
        if (!sendLine(connection, "NAME " + name)) {
            return Result::disconnected;
        }
        while (!finished) {
            pollfd watched[] = {{connection.descriptor(), POLLIN, 0}, {registered && !quitting ? STDIN_FILENO : -1, POLLIN, 0}};
            const int ready = poll(watched, 2, registered && !quitting ? -1 : 3000);
            if (ready == 0) {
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
            if ((watched[0].revents & (POLLIN | POLLHUP)) && !readServer()) {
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
                std::cout << "Connected as " << name << ". Use /msg <name> <message> or /quit." << std::endl;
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
            } else {
                std::cerr << line << '\n';
            }
        }
        if (responses.size() > protocol::maxResponseLength) {
            std::cerr << "Server response is too long.\n";
            return false;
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
        if (input.compare(0, 5, "/msg ") == 0) {
            return sendLine(*transport, "SEND " + input.substr(5));
        }
        if (!input.empty()) {
            std::cerr << "Use /msg <name> <message> or /quit.\n";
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
    if (argc < 2 || argc > 4) {
        std::cerr << "Usage: termess-client <nickname> [port [server-ipv4]]\n";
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

    std::signal(SIGPIPE, SIG_IGN);
    Session session(argv[1]);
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
