#pragma once

#include <netinet/in.h>
#include <sys/types.h>

#include <cstddef>
#include "tls.hpp"

class Transport {
public:
    virtual ~Transport() = default;
    virtual bool pending() const = 0;
    virtual int descriptor() const = 0;
    virtual ssize_t receive(void* data, std::size_t size) const = 0;
    virtual ssize_t transmit(const void* data, std::size_t size) const = 0;
};

class TcpTransport final : public Transport {
public:
    explicit TcpTransport(const sockaddr_in& address);
    ~TcpTransport() override;

    TcpTransport(const TcpTransport&) = delete;
    TcpTransport& operator=(const TcpTransport&) = delete;

    bool pending() const override { return ssl && SSL_pending(ssl.get()) > 0; }
    int descriptor() const override { return fd; }
    ssize_t receive(void* data, std::size_t size) const override;
    ssize_t transmit(const void* data, std::size_t size) const override;

private:
    int fd = -1;
    tls::Session ssl;
};
