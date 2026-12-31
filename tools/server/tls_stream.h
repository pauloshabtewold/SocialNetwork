#ifndef GRAPHSTORE_TOOLS_SERVER_TLS_STREAM_H
#define GRAPHSTORE_TOOLS_SERVER_TLS_STREAM_H

// TLS for graphstore_server, graphstore_client and a follower, behind the
// Stream of stream.h. This header names no TLS library type: the
// implementation (tls/tls_stream.cpp) is compiled only with
// -DGRAPHSTORE_TLS=ON, and tls_stub.cpp, which refuses every call, otherwise,
// so the default build and the engine need nothing beyond the standard
// library and the OS.
//
// TLS 1.3 only, which leaves no cipher configuration. A server presents
// certFile and keyFile; a client verifies the server against caFile and the
// IPv4 literal it dialed, the only address form the programs take. Every
// handshake, read and write runs on a non-blocking socket in a poll loop over
// the socket, a wake fd and a timeout, so a silent peer can hold a thread no
// longer than the plain path allows and stop() still ends it.

#include <memory>
#include <string>
#include <variant>

#include "stream.h"

namespace graphstore::server {

struct TlsConfig {
    // Server: its certificate chain and private key, PEM.
    std::string certFile;
    std::string keyFile;
    // Client: the CA certificate, PEM, the server's certificate must chain to.
    std::string caFile;

    bool serverEnabled() const { return !certFile.empty(); }
    bool clientEnabled() const { return !caFile.empty(); }
};

// A loaded TLS configuration, shared by every connection that uses it.
struct TlsContext;

// graphstore_client has no wake pipe, and a TLS handshake against a wrong
// port is a likely operator mistake, so its handshake is bounded: 10 s turns
// it into exit 6 naming the server instead of a hang.
inline constexpr int kClientHandshakeTimeoutMs = 10000;

// The refusal every TLS call returns in a build without TLS.
inline constexpr const char* kTlsNotBuilt = "built without TLS (configure with -DGRAPHSTORE_TLS=ON)";

// What wrapClient returns when the server's first bytes are not TLS: a
// plaintext GSP1 frame, such as the busy frame a server at its connection
// cap sends before any handshake. The frame is left unread on the socket
// for the caller to read and report.
inline constexpr const char* kTlsPlaintextReply = "the server answered without TLS";

// post: whether this build has TLS
bool tlsBuilt();

// post: a server context presenting config.certFile and config.keyFile, or
//       one line naming the file and the reason it was refused
std::variant<std::shared_ptr<TlsContext>, std::string> makeServerTls(const TlsConfig& config);

// post: a client context that trusts config.caFile, or one line naming the
//       file and the reason
std::variant<std::shared_ptr<TlsContext>, std::string> makeClientTls(const TlsConfig& config);

// pre: fd is a connected socket the caller keeps owning
// post: a TLS stream over fd once the server handshake is done; otherwise a
//       line saying the handshake was woken, timed out (timeoutMs, -1 for no
//       limit) or failed and why. fd is left non-blocking
std::variant<std::unique_ptr<Stream>, std::string> wrapServer(int fd, TlsContext& context,
                                                              int wakeFd, int timeoutMs);

// pre: fd is a connected socket the caller keeps owning
// post: a TLS stream over fd once the client handshake is done and the
//       server's certificate chains to the CA and names ipLiteral; otherwise
//       a line as for wrapServer, a verify failure naming the reason, or
//       kTlsPlaintextReply with the server's plaintext frame unread on fd
std::variant<std::unique_ptr<Stream>, std::string> wrapClient(int fd, TlsContext& context,
                                                              const std::string& ipLiteral,
                                                              int wakeFd, int timeoutMs);

}  // namespace graphstore::server

#endif
