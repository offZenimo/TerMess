#include "transport.hpp"

#include <arpa/inet.h>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>

namespace {

bool connectWithTimeout(int fd, const sockaddr_in& address) {
    const int flags = fcntl(fd, F_GETFL);
    if (flags == -1 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
        return false;
    }

    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1) {
        if (errno != EINPROGRESS && errno != EINTR) {
            return false;
        }
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::seconds(2);
        pollfd watched{fd, POLLOUT, 0};
        for (;;) {
            const auto timeLeft = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            if (timeLeft.count() <= 0) {
                errno = ETIMEDOUT;
                return false;
            }
            const int ready = poll(&watched, 1, static_cast<int>(timeLeft.count()));
            if (ready > 0) {
                break;
            }
            if (ready == 0) {
                errno = ETIMEDOUT;
                return false;
            }
            if (errno != EINTR) {
                return false;
            }
        }

        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == -1) {
            return false;
        }
        if (error != 0) {
            errno = error;
            return false;
        }
    }

    return fcntl(fd, F_SETFL, flags) != -1;
}

tls::Session connectTls(int fd, const sockaddr_in& address, const char* ca) {
    auto ctx = tls::context(TLS_client_method());
    if (!ctx) return {};
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
    if ((ca ? SSL_CTX_load_verify_locations(ctx.get(), ca, nullptr)
            : SSL_CTX_set_default_verify_paths(ctx.get())) != 1) return {};
    auto ssl = tls::session(ctx.get(), fd);
    if (!ssl || !X509_VERIFY_PARAM_set1_ip(SSL_get0_param(ssl.get()),
            reinterpret_cast<const unsigned char*>(&address.sin_addr), sizeof(address.sin_addr))) return {};
    timeval timeout{5, 0};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) ||
        SSL_connect(ssl.get()) != 1) return {};
    return ssl;
}

}  // namespace

TcpTransport::TcpTransport(const sockaddr_in& address) : fd(socket(AF_INET, SOCK_STREAM, 0)) {
    if (fd != -1 && !connectWithTimeout(fd, address)) {
        const int error = errno;
        close(fd);
        fd = -1;
        errno = error;
        return;
    }
    const char* ca = std::getenv("TERMESS_TLS_CA");
    if (fd != -1 && (ca || ntohl(address.sin_addr.s_addr) != INADDR_LOOPBACK)) {
        ssl = connectTls(fd, address, ca);
        if (!ssl) {
            std::fprintf(stderr, "TLS handshake or certificate verification failed.\n");
            ERR_print_errors_fp(stderr);
            close(fd);
            fd = -1;
            errno = EPROTO;
        }
    }
}

TcpTransport::~TcpTransport() {
    if (fd != -1) {
        if (ssl) SSL_shutdown(ssl.get());
        close(fd);
    }
}

ssize_t TcpTransport::receive(void* data, std::size_t size) const {
    if (ssl) {
        errno = 0;
        return SSL_read(ssl.get(), data, static_cast<int>(size));
    }
    return recv(fd, data, size, 0);
}

ssize_t TcpTransport::transmit(const void* data, std::size_t size) const {
    if (ssl) {
        errno = 0;
        return SSL_write(ssl.get(), data, static_cast<int>(size));
    }
    return send(fd, data, size, 0);
}
