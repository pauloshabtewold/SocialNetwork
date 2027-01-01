#ifndef GRAPHSTORE_TOOLS_SERVER_CLIENT_H
#define GRAPHSTORE_TOOLS_SERVER_CLIENT_H

// The client side of GSP1 (protocol.h), shared by graphstore_client and
// graphstore_loadgen.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "protocol.h"
#include "stream.h"
#include "tls_stream.h"

namespace graphstore::server {

// code is kExitBusy for a server at its connection cap, else kExitProtocol;
// message is one line, without a line end, naming the server as
// '<host>:<port>' unless it is the server's own busy line.
struct ClientError {
    int code = kExitProtocol;
    std::string message;
};

// How a connection reaches its server beyond host and port.
struct ClientOptions {
    // Sent as 'auth <token>' right after the greeting; empty sends none.
    std::string token;
    // With caFile, the connection is TLS and the server's certificate must
    // chain to it and name the dialed address.
    TlsConfig tls;
    // The connect, the greeting read and the auth answer each give up after
    // timeoutMs (-1 waits without limit), and every wait of open ends as
    // soon as wakeFd (-1 for none) is readable.
    int timeoutMs = -1;
    int wakeFd = -1;
    // The TLS handshake ends after handshakeTimeoutMs (-1 for no limit).
    int handshakeTimeoutMs = kClientHandshakeTimeoutMs;
};

// One connection that has passed the greeting. Movable, not copyable; closes
// its socket when destroyed.
class Connection {
public:
    // post: a connection to host (an IPv4 literal; names are not resolved)
    //       and port that sent kMagic and read a code 0 greeting; the error
    //       on a connect failure, a busy or error frame, a bad greeting or end
    //       of stream
    static std::variant<Connection, ClientError> open(const std::string& host,
                                                      std::uint16_t port);

    // post: what the two-argument open returns, except that the connect and
    //       the greeting read each give up after timeoutMs milliseconds (-1
    //       waits without limit) and as soon as wakeFd (-1 for none) is
    //       readable, with an error naming which; a replication follower
    //       opens this way so a stopped leader never holds its stop
    static std::variant<Connection, ClientError> open(const std::string& host,
                                                      std::uint16_t port, int timeoutMs,
                                                      int wakeFd);

    // post: open over TLS when options.tls has a caFile, and after the
    //       greeting the auth line when options.token is set; a refused auth
    //       or a failed or timed-out handshake is a code 6 error naming the
    //       server
    static std::variant<Connection, ClientError> open(const std::string& host,
                                                      std::uint16_t port,
                                                      const ClientOptions& options);

    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection();

    // post: the server's response to line; the error when the send fails,
    //       the server closes mid-frame, or the response is above
    //       kMaxResponseBytes or does not decode
    std::variant<Response, ClientError> call(const std::string& line);

    // A stream of responses after one request, as a replication follower
    // reads them, uses send once and then receive per frame.
    // post: the request frame of line sent; the error when the send fails
    std::optional<ClientError> send(const std::string& line);

    // post: the next response frame, decoded, with result Ok; otherwise the
    //       error and in result what the read returned: TimedOut after
    //       timeoutMs milliseconds with no byte (-1 waits without limit),
    //       Woken as soon as wakeFd (-1 for none) is readable, Closed,
    //       Error or TooLarge
    std::variant<Response, ClientError> receive(int timeoutMs, int wakeFd, IoResult& result);

private:
    Connection(int fd, std::string where);
    void closeAll();
    // post: the next response frame on fd_, decoded; nothing with error set
    //       otherwise, and in io what the frame read returned
    std::optional<Response> receive(ClientError& error, int timeoutMs = -1, int wakeFd = -1,
                                    IoResult* io = nullptr);
    // post: stream_ is TLS over fd_ after the handshake with host; the error
    //       otherwise, the server's plaintext reply included
    std::optional<ClientError> startTls(const std::string& host, const ClientOptions& options);
    // post: kMagic sent and a code 0 greeting read; the error otherwise, and
    //       an error before any request when the greeting says auth=token
    //       and haveToken is false
    std::optional<ClientError> greet(int timeoutMs, int wakeFd, bool haveToken);
    // post: 'auth <token>' sent and a code 0 answer read; the error otherwise
    std::optional<ClientError> sendAuth(const std::string& token, int timeoutMs, int wakeFd);

    int fd_ = -1;
    // The stream over fd_: plain, or TLS once the handshake is done.
    std::unique_ptr<Stream> stream_;
    // '<host>:<port>', the name every error message gives the server.
    std::string where_;
};

}  // namespace graphstore::server

#endif
