#include "options.hpp"
#include "chat.hpp"
#include "protocol.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

constexpr int defaultMaxClients = 64;
constexpr int maxClientLimit = 1024;
bool setNonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags != -1 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1;
}

int startListener(const sockaddr_in& address, int clientLimit) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        return -1;
    }

    const int reuseAddress = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuseAddress, sizeof(reuseAddress)) == -1 ||
        !setNonblocking(fd) ||
        bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1 ||
        listen(fd, clientLimit) == -1) {
        const int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

void readClient(Client& client, Chat& chat) {
    char buffer[4096];
    const auto received = recv(client.fd, buffer, sizeof(buffer), 0);
    if (received == 0) {
        client.closeAfterWrite = true;
        return;
    }
    if (received < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            client.disconnected = true;
        }
        return;
    }

    client.input.append(buffer, static_cast<std::size_t>(received));
    while (!client.closeAfterWrite && !client.disconnected) {
        const auto newline = client.input.find('\n');
        if (newline == std::string::npos && client.input.size() <= protocol::maxLineLength + 1) {
            return;
        }
        if (newline != std::string::npos && newline <= protocol::maxLineLength + 1) {
            std::string line = client.input.substr(0, newline);
            client.input.erase(0, newline + 1);
            protocol::trimCarriageReturn(line);
            if (line.size() <= protocol::maxLineLength) {
                chat.handle(client, line);
                continue;
            }
        }
        client.queue("ERR LINE_TOO_LONG");
        client.closeAfterWrite = true;
    }
}

void writeClient(Client& client) {
    const auto sent = send(client.fd, client.output.data(), client.output.size(), 0);
    if (sent > 0) {
        client.output.erase(0, static_cast<std::size_t>(sent));
    } else if (sent == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        client.disconnected = true;
    }
}

int serve(int listener, std::size_t clientLimit, Storage* storage) {
    std::vector<Client> clients;
    Chat chat(clients, storage);
    std::vector<pollfd> watched;
    clients.reserve(clientLimit);
    watched.reserve(clientLimit + 1);

    for (;;) {
        watched.clear();
        watched.push_back({listener, POLLIN, 0});
        for (const auto& client : clients) {
            short events = client.closeAfterWrite ? 0 : POLLIN;
            if (!client.output.empty()) {
                events |= POLLOUT;
            }
            watched.push_back({client.fd, events, 0});
        }

        if (poll(watched.data(), watched.size(), chat.hasFileUploads() ? 1000 : -1) == -1) {
            if (errno == EINTR) {
                continue;
            }
            std::perror("poll");
            break;
        }
        if (watched.front().revents & (POLLERR | POLLHUP | POLLNVAL)) {
            std::cerr << "Listener stopped working.\n";
            break;
        }
        for (std::size_t index = 0; index < clients.size(); ++index) {
            auto& client = clients[index];
            const short events = watched[index + 1].revents;
            if (events & (POLLERR | POLLNVAL)) {
                client.disconnected = true;
            }
            if (!client.disconnected && !client.closeAfterWrite && (events & (POLLIN | POLLHUP))) {
                readClient(client, chat);
            }
            if (!client.disconnected && !client.output.empty() && (events & (POLLOUT | POLLHUP))) {
                writeClient(client);
            }
        }
        chat.expireFileUploads();
        const auto closed = [](const Client& client) {
            return client.disconnected || (client.closeAfterWrite && client.output.empty());
        };
        for (auto& client : clients) {
            if (closed(client)) {
                chat.leave(client);
                close(client.fd);
            }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(), closed), clients.end());

        if (watched.front().revents & POLLIN) {
            const int fd = accept(listener, nullptr, nullptr);
            if (fd != -1) {
                if (clients.size() < clientLimit && setNonblocking(fd)) {
                    clients.emplace_back(fd);
                } else {
                    if (clients.size() >= clientLimit) {
                        std::clog << "Connection refused: client limit reached.\n" << std::flush;
                    } else {
                        std::perror("Could not configure client socket");
                    }
                    close(fd);
                }
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                std::perror("Could not accept connection");
            }
        }
    }
    for (const auto& client : clients) {
        close(client.fd);
    }
    return 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    const int port = argc > 1 ? protocol::parsePort(argv[1]) : protocol::defaultPort;
    const char* host = argc > 2 ? argv[2] : "127.0.0.1";
    int clientLimit = defaultMaxClients;
    sockaddr_in address{};
    if (argc > 5 || port == 0 || !options::parseAddress(host, port, address) ||
        (argc > 3 && !options::parseInteger(std::string_view(argv[3]), clientLimit, 1, maxClientLimit))) {
        std::cerr << "Usage: termess-server [port [bind-ipv4 [max-clients [database]]]]\n";
        return 1;
    }

    std::optional<Storage> storage;
    if (argc == 5) {
        if (ntohl(address.sin_addr.s_addr) != INADDR_LOOPBACK) {
            std::cerr << "Account and history mode requires a 127.0.0.1 bind address.\n";
            return 1;
        }
        umask(0077);
        try {
            storage.emplace(argv[4]);
        } catch (const StorageError& error) {
            std::cerr << "Could not open database: " << error.what() << '\n';
            return 1;
        }
    }

    std::signal(SIGPIPE, SIG_IGN);
    const int listener = startListener(address, clientLimit);
    if (listener == -1) {
        std::perror("Could not start server");
        return 1;
    }
    std::cout << "Listening on " << host << ':' << port << '\n' << std::flush;
    std::clog << "Connection limit: " << clientLimit << '\n' << std::flush;
    const int status = serve(listener, static_cast<std::size_t>(clientLimit), storage ? &*storage : nullptr);
    close(listener);
    return status;
}
