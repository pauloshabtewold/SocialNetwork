#ifndef GRAPHSTORE_TOOLS_SERVER_STREAM_H
#define GRAPHSTORE_TOOLS_SERVER_STREAM_H

// The byte stream under GSP1: a plain socket or a TLS session over one
// (tls_stream.h). The server, the client and replication speak to a Stream,
// so none of them names a TLS type and the default build needs no TLS
// library.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#include "protocol.h"

namespace graphstore::server {

class Stream {
public:
    Stream() = default;
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
    virtual ~Stream() = default;

    // post: what protocol.h sendAll returns. With wakeFd (not -1) or a
    //       timeoutMs (not -1) the send never blocks: it waits for room in
    //       poll beside wakeFd and returns Woken when wakeFd is readable and
    //       TimedOut when no byte went out for timeoutMs
    virtual IoResult sendAll(const std::string& bytes, int wakeFd = -1, int timeoutMs = -1) = 0;

    // post: what protocol.h readExact returns for n bytes of this stream
    virtual IoResult readExact(std::size_t n, int wakeFd, std::string& out,
                               int timeoutMs = -1) = 0;

    // post: what protocol.h readExactWithin returns for n bytes of this
    //       stream: timeoutMs bounds the whole read from start
    virtual IoResult readExactWithin(std::size_t n, int wakeFd, std::string& out,
                                     std::chrono::steady_clock::time_point start,
                                     int timeoutMs) = 0;

    // post: the socket under the stream; the stream never closes it
    virtual int fd() const = 0;

    // post: the session ended for the peer (TLS sends its close alert); the
    //       socket stays open for its owner to close
    virtual void close() = 0;
};

// A stream straight over a connected socket.
class PlainStream final : public Stream {
public:
    explicit PlainStream(int fd) : fd_(fd) {}

    IoResult sendAll(const std::string& bytes, int wakeFd = -1, int timeoutMs = -1) override;
    IoResult readExact(std::size_t n, int wakeFd, std::string& out, int timeoutMs = -1) override;
    IoResult readExactWithin(std::size_t n, int wakeFd, std::string& out,
                             std::chrono::steady_clock::time_point start,
                             int timeoutMs) override;
    int fd() const override { return fd_; }
    void close() override {}

private:
    int fd_;
};

// A follower that stops reading without closing would block a plain send
// forever and hold its slot and stop(), so a bounded send is non-blocking,
// waits for room in poll beside the wake pipe and gives up when no byte has
// gone out for timeoutMs. MSG_DONTWAIT alone still blocked a large send on
// macOS, so a caller that bounds its sends also sets O_NONBLOCK on fd.
// post: Ok once every byte is sent; Woken when wakeFd is readable; TimedOut
//       after timeoutMs (-1 for no limit) with no progress; Closed when the
//       peer is gone; Error with errno set otherwise
IoResult sendBounded(int fd, const std::string& bytes, int wakeFd, int timeoutMs);

// post: readFrame of protocol.h over stream
IoResult readFrame(Stream& stream, std::uint32_t maxBytes, int wakeFd, std::string& payload,
                   std::uint32_t& length, int timeoutMs = -1);

// post: readFrame over stream with timeoutMs (-1 for no limit) bounding the
//       whole frame, length prefix and payload, counted from start
IoResult readFrameWithin(Stream& stream, std::uint32_t maxBytes, int wakeFd,
                         std::string& payload, std::uint32_t& length,
                         std::chrono::steady_clock::time_point start, int timeoutMs);

}  // namespace graphstore::server

#endif
