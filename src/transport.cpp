#include "transport.hpp"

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

}  // namespace

TcpTransport::TcpTransport(const sockaddr_in& address) : fd(socket(AF_INET, SOCK_STREAM, 0)) {
    if (fd != -1 && !connectWithTimeout(fd, address)) {
        const int error = errno;
        close(fd);
        fd = -1;
        errno = error;
    }
}

TcpTransport::~TcpTransport() {
    if (fd != -1) {
        close(fd);
    }
}

ssize_t TcpTransport::receive(void* data, std::size_t size) const {
    return recv(fd, data, size, 0);
}

ssize_t TcpTransport::transmit(const void* data, std::size_t size) const {
    return send(fd, data, size, 0);
}
