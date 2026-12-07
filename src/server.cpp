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
#include <cstdlib>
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

short tlsEvent(Client& client, int result) {
    switch (SSL_get_error(client.ssl.get(), result)) {
    case SSL_ERROR_WANT_READ: return POLLIN;
    case SSL_ERROR_WANT_WRITE: return POLLOUT;
    default: client.disconnected = true; return 0;
    }
}

void handshake(Client& client) {
    ERR_clear_error();
    int result = SSL_accept(client.ssl.get());
    if (result == 1) client.handshaking = false;
    else client.handshakeEvent = tlsEvent(client, result);
}

void readClient(Client& client, Chat& chat) {
    char buffer[4096];
    if (client.ssl) ERR_clear_error();
    const auto received = client.ssl ? SSL_read(client.ssl.get(), buffer, sizeof(buffer))
                                     : recv(client.fd, buffer, sizeof(buffer), 0);
    if (client.ssl && received <= 0) {
        client.readEvent = tlsEvent(client, static_cast<int>(received));
        return;
    }
    client.readEvent = 0;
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
    // OpenSSL requires a retried write to use the original bytes and length.
    const auto size = client.retryWriteSize ? client.retryWriteSize : client.output.size();
    if (client.ssl) ERR_clear_error();
    const auto sent = client.ssl ? SSL_write(client.ssl.get(), client.output.data(), static_cast<int>(size))
                                 : send(client.fd, client.output.data(), size, 0);
    if (client.ssl && sent <= 0) {
        client.writeEvent = tlsEvent(client, static_cast<int>(sent));
        client.retryWriteSize = size;
        return;
    }
    client.writeEvent = 0;
    client.retryWriteSize = 0;
    if (sent > 0) {
        client.output.erase(0, static_cast<std::size_t>(sent));
    } else if (sent == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        client.disconnected = true;
    }
}

int serve(int listener, std::size_t clientLimit, Storage* storage, SSL_CTX* ctx, std::string_view roomToken) {
    std::vector<Client> clients;
    Chat chat(clients, storage, roomToken);
    std::vector<pollfd> watched;
    clients.reserve(clientLimit);
    watched.reserve(clientLimit + 1);

    for (;;) {
        watched.clear();
        watched.push_back({listener, POLLIN, 0});
        int timeout = chat.hasFileUploads() || chat.hasExpiringMessages() ? 1000 : -1;
        for (const auto& client : clients) {
            short events = client.closeAfterWrite ? 0 : (client.readEvent ? client.readEvent : POLLIN);
            if (!client.output.empty()) {
                events |= client.writeEvent ? client.writeEvent : POLLOUT;
            }
            if (client.handshaking) {
                events = client.handshakeEvent;
                if (timeout != 0) timeout = 1000;
            } else if (client.ssl && !client.closeAfterWrite && SSL_pending(client.ssl.get())) {
                timeout = 0;
            }
            watched.push_back({client.fd, events, 0});
        }

        if (poll(watched.data(), watched.size(), timeout) == -1) {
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
        chat.expireMessages();
        for (std::size_t index = 0; index < clients.size(); ++index) {
            auto& client = clients[index];
            const short events = watched[index + 1].revents;
            if (events & (POLLERR | POLLNVAL)) {
                client.disconnected = true;
            }
            if (client.handshaking) {
                if (std::chrono::steady_clock::now() >= client.handshakeDeadline || (events & POLLHUP))
                    client.disconnected = true;
                else if (!client.disconnected && (events & client.handshakeEvent))
                    handshake(client);
                continue;
            }
            const short readEvent = client.readEvent ? client.readEvent : POLLIN;
            const short writeEvent = client.writeEvent ? client.writeEvent : POLLOUT;
            if (!client.disconnected && !client.closeAfterWrite &&
                ((events & (readEvent | POLLHUP)) || (client.ssl && SSL_pending(client.ssl.get())))) {
                readClient(client, chat);
            }
            if (!client.disconnected && !client.output.empty() && (events & (writeEvent | POLLHUP))) {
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
                if (client.ssl && !client.disconnected) SSL_shutdown(client.ssl.get());
                close(client.fd);
            }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(), closed), clients.end());

        if (watched.front().revents & POLLIN) {
            const int fd = accept(listener, nullptr, nullptr);
            if (fd != -1) {
                if (clients.size() < clientLimit && setNonblocking(fd)) {
                    auto& client = clients.emplace_back(fd);
                    if (ctx) {
                        client.ssl = tls::session(ctx, fd);
                        if (!client.ssl) {
                            clients.pop_back();
                            close(fd);
                        } else {
                            client.handshaking = true;
                            client.handshakeEvent = POLLIN;
                            client.handshakeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                        }
                    }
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

    tls::Context tlsContext;
    const char* cert = std::getenv("TERMESS_TLS_CERT");
    const char* key = std::getenv("TERMESS_TLS_KEY");
    if (cert || key) {
        tlsContext = tls::context(TLS_server_method());
        if (!cert || !key || !tlsContext ||
            SSL_CTX_use_certificate_chain_file(tlsContext.get(), cert) != 1 ||
            SSL_CTX_use_PrivateKey_file(tlsContext.get(), key, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(tlsContext.get()) != 1) {
            std::cerr << "Provide a matching PEM certificate and private key in TERMESS_TLS_CERT and TERMESS_TLS_KEY.\n";
            ERR_print_errors_fp(stderr);
            return 1;
        }
    } else if (ntohl(address.sin_addr.s_addr) != INADDR_LOOPBACK) {
        std::cerr << "Network listeners require TERMESS_TLS_CERT and TERMESS_TLS_KEY.\n";
        return 1;
    }

    const char* configuredToken = std::getenv("TERMESS_ROOM_TOKEN");
    const std::string_view roomToken = configuredToken ? configuredToken : "";
    if (configuredToken && (!tlsContext || storage || roomToken.size() != 48 ||
        roomToken.find_first_not_of("0123456789abcdef") != std::string_view::npos)) {
        std::cerr << "A local room requires TLS, a 48-digit hex token and guest mode.\n";
        return 1;
    }

    std::signal(SIGPIPE, SIG_IGN);
    const int listener = startListener(address, clientLimit);
    if (listener == -1) {
        std::perror("Could not start server");
        return 1;
    }
    std::cout << "Listening on " << host << ':' << port << '\n' << std::flush;
    std::clog << "Connection limit: " << clientLimit << '\n' << std::flush;
    const int status = serve(listener, static_cast<std::size_t>(clientLimit), storage ? &*storage : nullptr, tlsContext.get(), roomToken);
    close(listener);
    return status;
}
