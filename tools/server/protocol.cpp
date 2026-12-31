#include "protocol.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace graphstore::server {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// Explicit shifts write big-endian whatever the host order is.
void putU32(std::string& to, std::uint32_t value) {
    to += static_cast<char>((value >> 24) & 0xFFu);
    to += static_cast<char>((value >> 16) & 0xFFu);
    to += static_cast<char>((value >> 8) & 0xFFu);
    to += static_cast<char>(value & 0xFFu);
}

// pre: at points to at least four bytes
std::uint32_t getU32(const char* at) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        value = (value << 8) | static_cast<unsigned char>(at[i]);
    }
    return value;
}

// A peer that keeps sending must not hold a closing thread forever, so a
// lingering close reads at most this many chunks: enough for a request just
// above kMaxRequestBytes.
constexpr int kMaxDrainReads = 64;

// post: Ok when fd has data, end of stream or an error to report through
//       recv; Woken when wakeFd (if not -1) is readable, checked first so a
//       stop is seen even while the peer keeps sending; TimedOut when
//       timeoutMs (-1 waits without limit) passed with nothing to read; Error
//       with errno set when poll failed
IoResult waitReadable(int fd, int wakeFd, int timeoutMs) {
    std::array<pollfd, 2> fds{};
    fds[0].fd = fd;
    fds[0].events = POLLIN;
    fds[1].fd = wakeFd;
    fds[1].events = POLLIN;
    const nfds_t count = wakeFd >= 0 ? 2 : 1;
    while (true) {
        const int ready = ::poll(fds.data(), count, timeoutMs);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return IoResult::Error;
        }
        if (ready == 0) {
            return IoResult::TimedOut;
        }
        if (count == 2 && (fds[1].revents & POLLIN) != 0) {
            return IoResult::Woken;
        }
        return IoResult::Ok;
    }
}

}  // namespace

std::string encodeRequest(const std::string& line) {
    std::string frame;
    frame.reserve(4 + line.size());
    putU32(frame, static_cast<std::uint32_t>(line.size()));
    frame += line;
    return frame;
}

std::string encodeResponse(const Response& response) {
    const std::size_t payload = 1 + 4 + response.out.size() + response.err.size();
    assert(payload <= std::numeric_limits<std::uint32_t>::max());
    std::string frame;
    frame.reserve(4 + payload);
    putU32(frame, static_cast<std::uint32_t>(payload));
    frame += static_cast<char>(static_cast<unsigned char>(response.code));
    putU32(frame, static_cast<std::uint32_t>(response.out.size()));
    frame += response.out;
    frame += response.err;
    return frame;
}

std::optional<Response> decodeResponse(const std::string& payload) {
    if (payload.size() < 5) {
        return std::nullopt;
    }
    const std::uint32_t outBytes = getU32(payload.data() + 1);
    if (outBytes > payload.size() - 5) {
        return std::nullopt;
    }
    Response response;
    response.code = static_cast<unsigned char>(payload[0]);
    response.out = payload.substr(5, outBytes);
    response.err = payload.substr(5 + outBytes);
    return response;
}

IoResult sendAll(int fd, const std::string& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t n = ::send(fd, bytes.data() + sent, bytes.size() - sent, kSendFlags);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return errno == EPIPE || errno == ECONNRESET ? IoResult::Closed : IoResult::Error;
        }
        sent += static_cast<std::size_t>(n);
    }
    return IoResult::Ok;
}

namespace {

// post: readExact with each wait given waitMs() milliseconds
template <typename WaitMs>
IoResult readLoop(int fd, std::size_t n, int wakeFd, std::string& out, WaitMs waitMs) {
    out.clear();
    std::size_t got = 0;
    while (got < n) {
        const IoResult ready = waitReadable(fd, wakeFd, waitMs());
        if (ready != IoResult::Ok) {
            return ready;
        }
        if (out.size() == got) {
            out.resize(got + std::min(n - got, kReadChunkBytes));
        }
        const ssize_t r = ::recv(fd, out.data() + got, out.size() - got, 0);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r == 0) {
            return IoResult::Closed;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            return IoResult::Error;
        }
    }
    return IoResult::Ok;
}

}  // namespace

int msLeft(std::chrono::steady_clock::time_point start, int timeoutMs) {
    if (timeoutMs < 0) {
        return -1;
    }
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
    return spent >= timeoutMs ? 0 : static_cast<int>(timeoutMs - spent);
}

IoResult readExact(int fd, std::size_t n, int wakeFd, std::string& out, int timeoutMs) {
    return readLoop(fd, n, wakeFd, out, [timeoutMs] { return timeoutMs; });
}

IoResult readExactWithin(int fd, std::size_t n, int wakeFd, std::string& out,
                         std::chrono::steady_clock::time_point start, int timeoutMs) {
    return readLoop(fd, n, wakeFd, out, [start, timeoutMs] { return msLeft(start, timeoutMs); });
}

IoResult readFrame(int fd, std::uint32_t maxBytes, int wakeFd, std::string& payload,
                   std::uint32_t& length, int timeoutMs) {
    std::string prefix;
    const IoResult read = readExact(fd, 4, wakeFd, prefix, timeoutMs);
    if (read != IoResult::Ok) {
        return read;
    }
    length = getU32(prefix.data());
    if (length > maxBytes) {
        return IoResult::TooLarge;
    }
    return readExact(fd, length, wakeFd, payload, timeoutMs);
}

IoResult readFrame(int fd, std::size_t maxBytes, int wakeFd, std::string& payload,
                   int timeoutMs) {
    const auto cap = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        maxBytes, std::numeric_limits<std::uint32_t>::max()));
    std::uint32_t length = 0;
    return readFrame(fd, cap, wakeFd, payload, length, timeoutMs);
}

bool setCloseOnExec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD);
    return flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

bool configureSocket(int fd) {
    const int on = 1;
    if (::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) != 0) {
        return false;
    }
#if defined(SO_NOSIGPIPE)
    if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) != 0) {
        return false;
    }
#endif
    return setCloseOnExec(fd);
}

void closeAfterReply(int fd, int wakeFd, int lingerMs) {
    ::shutdown(fd, SHUT_WR);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(lingerMs);
    std::array<char, 4096> sink{};
    for (int reads = 0; reads < kMaxDrainReads; ++reads) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                              deadline - std::chrono::steady_clock::now())
                              .count();
        if (waitReadable(fd, wakeFd, left > 0 ? static_cast<int>(left) : 0) != IoResult::Ok) {
            break;
        }
        const ssize_t r = ::recv(fd, sink.data(), sink.size(), 0);
        if (r <= 0 && !(r < 0 && errno == EINTR)) {
            break;
        }
    }
    ::close(fd);
}

bool isIpv4Literal(const std::string& text) {
    in_addr address{};
    return ::inet_pton(AF_INET, text.c_str(), &address) == 1;
}

}  // namespace graphstore::server
