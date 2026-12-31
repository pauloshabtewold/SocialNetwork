#ifndef GRAPHSTORE_TOOLS_SERVER_PROTOCOL_H
#define GRAPHSTORE_TOOLS_SERVER_PROTOCOL_H

// GSP1, the wire protocol of graphstore_server, and the socket calls the
// server, the client and the load generator share.
//
// A client opens with the four bytes of kMagic. After them every message in
// either direction is a frame: a u32 big-endian payload length, then the
// payload. The server's first frame is a greeting response. A request payload
// is one command line without the store word, split on spaces, tabs and CRs
// as graphstore shell splits it, with no quoting. A response payload is a u8
// exit code, a u32 big-endian stdout length, the stdout bytes and then the
// stderr bytes (the rest of the payload). The CLI prints a command's answer
// as one or more lines on two streams with no end marker, so a length prefix
// is what tells a client where one answer ends, and one frame carrying code,
// stdout and stderr together lets a client print exactly what the graphstore
// CLI prints for the same line.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace graphstore::server {

inline constexpr std::array<char, 4> kMagic = {'G', 'S', 'P', '1'};

// A command line is short. The cap is checked before the payload is read, so
// a peer cannot make the server allocate an arbitrary buffer.
inline constexpr std::uint32_t kMaxRequestBytes = 65536;
// groups --list on a large store prints every user id, so a client accepts
// far larger frames than the server; the cap still bounds a corrupt length.
inline constexpr std::uint32_t kMaxResponseBytes = 268435456;
// A read buffer grows by at most this much before the bytes arrive, so a
// peer that declares a large length and sends little holds little memory.
inline constexpr std::size_t kReadChunkBytes = std::size_t{1} << 20;

// Codes 0 to 4 are the graphstore CLI exit codes (tools/cli/commands.h).
// Busy and network failure are failure classes an operator acts on
// differently (retry later, check the address), so each has its own code.
inline constexpr int kExitBusy = 5;
inline constexpr int kExitProtocol = 6;

// The largest TCP port the programs' --port flags accept.
inline constexpr std::uint64_t kMaxPort = 65535;

struct Response {
    int code = 0;
    std::string out;
    std::string err;
};

// post: the frame of a request holding line
std::string encodeRequest(const std::string& line);

// pre: 0 <= response.code <= 255 and the payload fits a u32 length
// post: the frame of response
std::string encodeResponse(const Response& response);

// post: the response a frame payload holds; nothing when the payload is
//       shorter than the code and the stdout length, or the stdout length
//       runs past its end
std::optional<Response> decodeResponse(const std::string& payload);

enum class IoResult { Ok, Closed, Woken, Error, TooLarge, TimedOut };

// post: Ok once every byte of bytes is sent, retrying partial sends and
//       EINTR; Closed with errno set when the peer is gone (EPIPE or
//       ECONNRESET); Error with errno set on any other socket error. A peer
//       that is gone raises no SIGPIPE: MSG_NOSIGNAL where the OS defines it,
//       and configureSocket sets SO_NOSIGPIPE where the OS defines that
//       instead
IoResult sendAll(int fd, const std::string& bytes);

// timeoutMs defaults to -1, which waits without limit.
// post: Ok with exactly n bytes in out; Woken as soon as wakeFd is readable
//       (wakeFd -1 waits on fd alone); Closed at end of stream, mid-read
//       included; TimedOut when one wait for bytes of fd lasts timeoutMs
//       milliseconds (-1 waits without limit); Error with errno set on a
//       socket error
IoResult readExact(int fd, std::size_t n, int wakeFd, std::string& out, int timeoutMs = -1);

// post: the milliseconds left of timeoutMs since start: -1 when timeoutMs is
//       -1 (no limit), 0 when none is left
int msLeft(std::chrono::steady_clock::time_point start, int timeoutMs);

// post: what readExact returns, except that timeoutMs (-1 for no limit)
//       bounds the whole read counted from start, not each wait, so a peer
//       that trickles one byte at a time cannot stretch it
IoResult readExactWithin(int fd, std::size_t n, int wakeFd, std::string& out,
                         std::chrono::steady_clock::time_point start, int timeoutMs);

// post: Ok with one frame's payload in payload; TooLarge with the frame's
//       length in length and its payload left unread when length is above
//       maxBytes; otherwise what readExact returned
IoResult readFrame(int fd, std::uint32_t maxBytes, int wakeFd, std::string& payload,
                   std::uint32_t& length, int timeoutMs = -1);

// post: the five-argument readFrame without the length; a maxBytes above the
//       largest u32 length sets no cap
IoResult readFrame(int fd, std::size_t maxBytes, int wakeFd, std::string& payload,
                   int timeoutMs = -1);

// post: FD_CLOEXEC set on fd, so a program the process starts does not keep
//       it open; false with errno set when fcntl failed
bool setCloseOnExec(int fd);

// Each request and response is one small frame written with one send; with
// Nagle's algorithm and the peer's delayed acknowledgement a small write can
// wait for a TCP timer, and the load test would time that timer, not the
// store.
// post: TCP_NODELAY, SO_NOSIGPIPE where defined, and FD_CLOEXEC set on the
//       connected socket fd; false with errno set when a setting failed
bool configureSocket(int fd);

// Closing a socket whose receive buffer still holds unread bytes makes TCP
// send a reset, and a reset can destroy a reply the peer has not read yet.
// post: the reply already sent stays readable for the peer: fd's write side
//       is shut down, bytes the peer sends are read and dropped until it
//       closes, wakeFd is readable or lingerMs milliseconds have passed (0
//       drops only what has arrived), then fd is closed
void closeAfterReply(int fd, int wakeFd, int lingerMs);

// post: whether text is an IPv4 address in dotted-decimal form; names are
//       not resolved, so no resolver call is needed
bool isIpv4Literal(const std::string& text);

}  // namespace graphstore::server

#endif
