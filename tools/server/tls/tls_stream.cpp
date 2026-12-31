// The TLS side of tls_stream.h, compiled only with -DGRAPHSTORE_TLS=ON. It
// lives in its own directory: tools/server/*.cpp may include only standard
// and socket headers, which a locked server test checks.

#include "tls_stream.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <variant>

#include <fcntl.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>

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

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// The library's own socket BIO writes with write(), which raises SIGPIPE on
// a peer that is gone, so the library code inside a test process or a
// program that keeps SIGPIPE could die mid-write. This BIO sends with
// MSG_NOSIGNAL where the OS has it; newSession sets SO_NOSIGPIPE where the
// OS has that instead.
struct BioState {
    int fd = -1;
    // A client checks the first byte the server sends before the library
    // reads it.
    bool checkFirst = false;
    // Set when that byte opens no TLS record: the server answered in
    // plaintext GSP1, and the byte is left unread on fd.
    bool plaintext = false;
    // Set once recv returned 0: the library asks BIO_CTRL_EOF to tell a
    // peer that hung up from a failed read, and reports it as an
    // unexpected end of stream.
    bool eof = false;
    // The errno of the last recv or send that failed for a reason other
    // than a retry, saved at once: the library reports such a failure as
    // SSL_ERROR_SYSCALL with an empty error queue, and errno may be changed
    // by the time the handshake reads it.
    int osError = 0;
};

BioState& bioState(BIO* bio) {
    return *static_cast<BioState*>(BIO_get_data(bio));
}

int bioFd(BIO* bio) {
    return bioState(bio).fd;
}

int bioWrite(BIO* bio, const char* data, int size) {
    BIO_clear_retry_flags(bio);
    const ssize_t n = ::send(bioFd(bio), data, static_cast<std::size_t>(size), kSendFlags);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        BIO_set_retry_write(bio);
    } else if (n < 0) {
        bioState(bio).osError = errno;
    }
    return static_cast<int>(n);
}

// A server at its connection cap answers with a plaintext GSP1 busy frame
// before any handshake; its first byte is the high byte of a u32 length,
// never a TLS record type.
// post: whether byte opens a TLS record (change cipher spec, alert,
//       handshake or application data)
bool tlsRecordType(unsigned char byte) {
    return byte >= 0x14 && byte <= 0x17;
}

int bioRead(BIO* bio, char* data, int size) {
    BIO_clear_retry_flags(bio);
    BioState& state = bioState(bio);
    if (state.checkFirst) {
        unsigned char first = 0;
        const ssize_t peeked = ::recv(state.fd, &first, 1, MSG_PEEK);
        if (peeked < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            BIO_set_retry_read(bio);
            return -1;
        }
        state.checkFirst = false;
        if (peeked < 0) {
            // Linux hands a pending reset to this peek and clears it, so the
            // next recv would see a plain end of stream; keep the reason here.
            state.osError = errno;
            return -1;
        }
        if (peeked == 1 && !tlsRecordType(first)) {
            // A failed read with no retry ends the handshake, and the
            // handshake reports kTlsPlaintextReply from this flag.
            state.plaintext = true;
            return -1;
        }
    }
    const ssize_t n = ::recv(bioFd(bio), data, static_cast<std::size_t>(size), 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        BIO_set_retry_read(bio);
    } else if (n < 0) {
        state.osError = errno;
    }
    if (n == 0) {
        state.eof = true;
    }
    return static_cast<int>(n);
}

// The library asks this BIO type for a flush and for end of stream; every
// other control answers 0, which it treats as unsupported.
long bioCtrl(BIO* bio, int cmd, long, void*) {
    if (cmd == BIO_CTRL_FLUSH) {
        return 1;
    }
    if (cmd == BIO_CTRL_EOF) {
        return bioState(bio).eof ? 1 : 0;
    }
    return 0;
}

int bioDestroy(BIO* bio) {
    delete static_cast<BioState*>(BIO_get_data(bio));
    BIO_set_data(bio, nullptr);
    return 1;
}

// post: the BIO method over a connected socket, made once per process and
//       never freed; nullptr when the library cannot make it
BIO_METHOD* socketMethod() {
    static BIO_METHOD* const method = [] {
        const int index = BIO_get_new_index();
        BIO_METHOD* made =
            index < 0 ? nullptr : BIO_meth_new(index | BIO_TYPE_SOURCE_SINK, "graphstore socket");
        if (made != nullptr &&
            (BIO_meth_set_write(made, bioWrite) != 1 || BIO_meth_set_read(made, bioRead) != 1 ||
             BIO_meth_set_ctrl(made, bioCtrl) != 1 ||
             BIO_meth_set_destroy(made, bioDestroy) != 1)) {
            BIO_meth_free(made);
            made = nullptr;
        }
        return made;
    }();
    return method;
}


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
    // A peer that hangs up without its close alert makes recv return 0; the
    // library reports that as an unexpected end of stream (SSL_ERROR_SSL, or
    // SSL_ERROR_SYSCALL on older versions), which protocol.h calls Closed.
    const BioState& state = bioState(SSL_get_rbio(ssl));
    if ((error == SSL_ERROR_SSL || error == SSL_ERROR_SYSCALL) && state.eof) {
        return IoResult::Closed;
    }
    if (error == SSL_ERROR_SYSCALL) {
        const int osError = state.osError;
        if (osError == 0 || osError == EPIPE || osError == ECONNRESET ||
            SSL_get_shutdown(ssl) != 0) {
            return IoResult::Closed;
        }
        // Error promises errno set, and errno may have changed since the BIO
        // saved the reason.
        errno = osError;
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

    // The wait is per read as on the plain path.
    IoResult readExact(std::size_t n, int wakeFd, std::string& out, int timeoutMs) override {
        return readLoop(n, wakeFd, out, [timeoutMs] { return timeoutMs; });
    }

    IoResult readExactWithin(std::size_t n, int wakeFd, std::string& out, Clock::time_point start,
                             int timeoutMs) override {
        return readLoop(n, wakeFd, out, [start, timeoutMs] { return remaining(start, timeoutMs); });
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
    // The library may hold decrypted bytes already, so a read is tried
    // before any wait; each wait gets waitMs() milliseconds.
    template <typename WaitMs>
    IoResult readLoop(std::size_t n, int wakeFd, std::string& out, WaitMs waitMs) {
        out.clear();
        std::size_t got = 0;
        while (got < n) {
            if (out.size() == got) {
                out.resize(got + std::min(n - got, kReadChunkBytes));
            }
            std::size_t read = 0;
            if (SSL_read_ex(ssl_, out.data() + got, out.size() - got, &read) == 1) {
                got += read;
                continue;
            }
            const int error = SSL_get_error(ssl_, 0);
            const IoResult waited = retryOrFail(ssl_, fd_, error, wakeFd, waitMs());
            if (waited != IoResult::Ok) {
                return waited;
            }
        }
        return IoResult::Ok;
    }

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

// post: the stream once the handshake on ssl is done; the reason otherwise,
//       kTlsPlaintextReply when client is set and the server's first byte
//       opens no TLS record. ssl is freed on failure
std::variant<std::unique_ptr<Stream>, std::string> handshake(SSL* ssl, int fd, int wakeFd,
                                                             int timeoutMs, bool client) {
    const auto start = Clock::now();
    while (true) {
        const int done = SSL_do_handshake(ssl);
        if (done == 1) {
            return std::unique_ptr<Stream>(std::make_unique<TlsStream>(ssl, fd));
        }
        const int error = SSL_get_error(ssl, done);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
            if (client && bioState(SSL_get_rbio(ssl)).plaintext) {
                ERR_clear_error();
                SSL_free(ssl);
                return std::string(kTlsPlaintextReply);
            }
            const long verified = SSL_get_verify_result(ssl);
            const int osError = bioState(SSL_get_rbio(ssl)).osError;
            std::string reason;
            if (verified != X509_V_OK) {
                reason = std::string("certificate verify failed: ") +
                         X509_verify_cert_error_string(verified);
            } else if (error == SSL_ERROR_SYSCALL && ERR_peek_error() == 0 && osError != 0) {
                reason = std::string("TLS handshake failed: ") + std::strerror(osError);
            } else {
                reason = "TLS handshake failed: " + libraryError();
            }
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

// post: SSL for fd on a non-blocking socket, over a BIO that checks the
//       server's first byte when client is set; the reason otherwise
std::variant<SSL*, std::string> newSession(int fd, TlsContext& context, bool client) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return std::string("cannot make the socket non-blocking");
    }
#if defined(SO_NOSIGPIPE)
    const int on = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) != 0) {
        return std::string("cannot set SO_NOSIGPIPE on the socket");
    }
#endif
    BIO_METHOD* method = socketMethod();
    if (method == nullptr) {
        return "cannot make the socket BIO: " + libraryError();
    }
    SSL* ssl = SSL_new(context.ctx);
    BIO* bio = ssl == nullptr ? nullptr : BIO_new(method);
    if (bio == nullptr) {
        SSL_free(ssl);
        return libraryError();
    }
    auto* state = new BioState;
    state->fd = fd;
    state->checkFirst = client;
    BIO_set_data(bio, state);
    BIO_set_init(bio, 1);
    // One BIO for both directions: SSL_set_bio takes its one reference.
    SSL_set_bio(ssl, bio, bio);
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
    std::variant<SSL*, std::string> session = newSession(fd, context, false);
    if (auto* error = std::get_if<std::string>(&session)) {
        return *error;
    }
    SSL* ssl = std::get<SSL*>(session);
    SSL_set_accept_state(ssl);
    return handshake(ssl, fd, wakeFd, timeoutMs, false);
}

std::variant<std::unique_ptr<Stream>, std::string> wrapClient(int fd, TlsContext& context,
                                                              const std::string& ipLiteral,
                                                              int wakeFd, int timeoutMs) {
    std::variant<SSL*, std::string> session = newSession(fd, context, true);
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
    return handshake(ssl, fd, wakeFd, timeoutMs, true);
}

}  // namespace graphstore::server
