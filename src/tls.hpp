#pragma once

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <cstdio>
#include <memory>

namespace tls {
struct FreeContext { void operator()(SSL_CTX* p) const { SSL_CTX_free(p); } };
struct FreeSession { void operator()(SSL* p) const { SSL_free(p); } };
using Context = std::unique_ptr<SSL_CTX, FreeContext>;
using Session = std::unique_ptr<SSL, FreeSession>;

inline Context context(const SSL_METHOD* method) {
    Context ctx(SSL_CTX_new(method));
    if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION)) return {};
    SSL_CTX_set_options(ctx.get(), SSL_OP_NO_RENEGOTIATION);
    SSL_CTX_set_mode(ctx.get(), SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    return ctx;
}

inline Session session(SSL_CTX* ctx, int fd) {
    Session ssl(SSL_new(ctx));
    if (!ssl || !SSL_set_fd(ssl.get(), fd)) return {};
    return ssl;
}
}
