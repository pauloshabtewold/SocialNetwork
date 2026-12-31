// The TLS side of tls_stream.h, compiled only with -DGRAPHSTORE_TLS=ON. It
// lives in its own directory: tools/server/*.cpp may include only standard
// and socket headers, which a locked server test checks.

#include "tls_stream.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <variant>

#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>

namespace graphstore::server {

struct TlsContext {
    explicit TlsContext(SSL_CTX* made) : ctx(made) {}
    TlsContext(const TlsContext&) = delete;
    TlsContext& operator=(const TlsContext&) = delete;
    ~TlsContext() { SSL_CTX_free(ctx); }
    SSL_CTX* ctx;
};

namespace {

using Clock = std::chrono::steady_clock;

// post: the reason of the oldest queued library error, the queue cleared
std::string libraryError() {
    const unsigned long code = ERR_get_error();
    std::array<char, 256> text{};
    if (code == 0) {
        return "unknown TLS error";
    }
    ERR_error_string_n(code, text.data(), text.size());
    ERR_clear_error();
    return text.data();
}

// post: Ok when fd has the events, Woken when wakeFd (not -1) is readable,
//       TimedOut after timeoutMs (-1 for no limit), Error when poll fails
IoResult waitFor(int fd, short events, int wakeFd, int timeoutMs) {
    std::array<pollfd, 2> fds{};
    fds[0].fd = fd;
    fds[0].events = events;
    fds[1].fd = wakeFd;
    fds[1].events = POLLIN;
    while (true) {
        const int ready = ::poll(fds.data(), wakeFd >= 0 ? 2 : 1, timeoutMs);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready < 0) {
            return IoResult::Error;
        }
        if (ready == 0) {
            return IoResult::TimedOut;
        }
        if (wakeFd >= 0 && (fds[1].revents & POLLIN) != 0) {
            return IoResult::Woken;
        }
        return IoResult::Ok;
    }
}

// post: the milliseconds left of timeoutMs since start, -1 for no limit, 0
//       when none is left
int remaining(Clock::time_point start, int timeoutMs) {
    if (timeoutMs < 0) {
        return -1;
    }
    const auto spent =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    return spent >= timeoutMs ? 0 : static_cast<int>(timeoutMs - spent);
}

// post: IoResult for an SSL call that failed with error, Ok meaning "wait
//       and retry" after the wait it asks for succeeded
IoResult retryOrFail(SSL* ssl, int fd, int error, int wakeFd, int waitMs) {
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
        if (waitMs == 0) {
            return IoResult::TimedOut;
        }
        return waitFor(fd, error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, wakeFd, waitMs);
    }
    ERR_clear_error();
    if (error == SSL_ERROR_ZERO_RETURN) {
        return IoResult::Closed;
    }
    if (error == SSL_ERROR_SYSCALL &&
        (errno == 0 || errno == EPIPE || errno == ECONNRESET || SSL_get_shutdown(ssl) != 0)) {
        return IoResult::Closed;
    }
    return IoResult::Error;
}

class TlsStream final : public Stream {
public:
    TlsStream(SSL* ssl, int fd) : ssl_(ssl), fd_(fd) {}
    ~TlsStream() override { SSL_free(ssl_); }

    IoResult sendAll(const std::string& bytes, int wakeFd, int timeoutMs) override {
        std::size_t sent = 0;
        auto progress = Clock::now();
        while (sent < bytes.size()) {
            std::size_t written = 0;
            if (SSL_write_ex(ssl_, bytes.data() + sent, bytes.size() - sent, &written) == 1) {
                sent += written;
                progress = Clock::now();
                continue;
            }
            const int error = SSL_get_error(ssl_, 0);
            const IoResult waited =
                retryOrFail(ssl_, fd_, error, wakeFd, remaining(progress, timeoutMs));
            if (waited != IoResult::Ok) {
                return waited;
            }
        }
        return IoResult::Ok;
    }

    // The library may hold decrypted bytes already, so a read is tried
    // before any wait, and the wait is per read as on the plain path.
    IoResult readExact(std::size_t n, int wakeFd, std::string& out, int timeoutMs) override {
        out.assign(n, '\0');
        std::size_t got = 0;
        while (got < n) {
            std::size_t read = 0;
            if (SSL_read_ex(ssl_, out.data() + got, n - got, &read) == 1) {
                got += read;
                continue;
            }
            const int error = SSL_get_error(ssl_, 0);
            const IoResult waited = retryOrFail(ssl_, fd_, error, wakeFd, timeoutMs);
            if (waited != IoResult::Ok) {
                return waited;
            }
        }
        return IoResult::Ok;
    }

    int fd() const override { return fd_; }

    void close() override {
        if (!closed_) {
            closed_ = true;
            SSL_shutdown(ssl_);
            ERR_clear_error();
        }
    }

private:
    SSL* ssl_;
    int fd_;
    bool closed_ = false;
};

std::variant<std::shared_ptr<TlsContext>, std::string> newContext(const SSL_METHOD* method) {
    SSL_CTX* ctx = SSL_CTX_new(method);
    if (ctx == nullptr) {
        return libraryError();
    }
    auto context = std::make_shared<TlsContext>(ctx);
    if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION) != 1) {
        return libraryError();
    }
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    return context;
}

// post: the stream once the handshake on ssl is done; the reason otherwise.
//       ssl is freed on failure
std::variant<std::unique_ptr<Stream>, std::string> handshake(SSL* ssl, int fd, int wakeFd,
                                                             int timeoutMs) {
    const auto start = Clock::now();
    while (true) {
        const int done = SSL_do_handshake(ssl);
        if (done == 1) {
            return std::unique_ptr<Stream>(std::make_unique<TlsStream>(ssl, fd));
        }
        const int error = SSL_get_error(ssl, done);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
            const long verified = SSL_get_verify_result(ssl);
            std::string reason = verified != X509_V_OK
                                     ? std::string("certificate verify failed: ") +
                                           X509_verify_cert_error_string(verified)
                                     : "TLS handshake failed: " + libraryError();
            ERR_clear_error();
            SSL_free(ssl);
            return reason;
        }
        const IoResult waited = retryOrFail(ssl, fd, error, wakeFd, remaining(start, timeoutMs));
        if (waited != IoResult::Ok) {
            SSL_free(ssl);
            if (waited == IoResult::Woken) {
                return std::string("TLS handshake stopped");
            }
            if (waited == IoResult::TimedOut) {
                return "TLS handshake timed out after " + std::to_string(timeoutMs) + " ms";
            }
            return std::string("TLS handshake failed: the connection closed");
        }
    }
}

// post: SSL for fd on a non-blocking socket; the reason otherwise
std::variant<SSL*, std::string> newSession(int fd, TlsContext& context) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return std::string("cannot make the socket non-blocking");
    }
    SSL* ssl = SSL_new(context.ctx);
    if (ssl == nullptr || SSL_set_fd(ssl, fd) != 1) {
        SSL_free(ssl);
        return libraryError();
    }
    return ssl;
}

}  // namespace

bool tlsBuilt() {
    return true;
}

std::variant<std::shared_ptr<TlsContext>, std::string> makeServerTls(const TlsConfig& config) {
    auto made = newContext(TLS_server_method());
    if (std::holds_alternative<std::string>(made)) {
        return made;
    }
    SSL_CTX* ctx = std::get<std::shared_ptr<TlsContext>>(made)->ctx;
    if (SSL_CTX_use_certificate_chain_file(ctx, config.certFile.c_str()) != 1) {
        return config.certFile + ": cannot load the certificate: " + libraryError();
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, config.keyFile.c_str(), SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(ctx) != 1) {
        return config.keyFile + ": cannot load the key for the certificate: " + libraryError();
    }
    return made;
}

std::variant<std::shared_ptr<TlsContext>, std::string> makeClientTls(const TlsConfig& config) {
    auto made = newContext(TLS_client_method());
    if (std::holds_alternative<std::string>(made)) {
        return made;
    }
    SSL_CTX* ctx = std::get<std::shared_ptr<TlsContext>>(made)->ctx;
    if (SSL_CTX_load_verify_locations(ctx, config.caFile.c_str(), nullptr) != 1) {
        return config.caFile + ": cannot load the CA certificate: " + libraryError();
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    return made;
}

std::variant<std::unique_ptr<Stream>, std::string> wrapServer(int fd, TlsContext& context,
                                                              int wakeFd, int timeoutMs) {
    std::variant<SSL*, std::string> session = newSession(fd, context);
    if (auto* error = std::get_if<std::string>(&session)) {
        return *error;
    }
    SSL* ssl = std::get<SSL*>(session);
    SSL_set_accept_state(ssl);
    return handshake(ssl, fd, wakeFd, timeoutMs);
}

std::variant<std::unique_ptr<Stream>, std::string> wrapClient(int fd, TlsContext& context,
                                                              const std::string& ipLiteral,
                                                              int wakeFd, int timeoutMs) {
    std::variant<SSL*, std::string> session = newSession(fd, context);
    if (auto* error = std::get_if<std::string>(&session)) {
        return *error;
    }
    SSL* ssl = std::get<SSL*>(session);
    // The programs dial IPv4 literals only, so the certificate must name that
    // address in its subject alternative names.
    if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), ipLiteral.c_str()) != 1) {
        SSL_free(ssl);
        return ipLiteral + ": not an address a certificate can name";
    }
    SSL_set_connect_state(ssl);
    return handshake(ssl, fd, wakeFd, timeoutMs);
}

}  // namespace graphstore::server
