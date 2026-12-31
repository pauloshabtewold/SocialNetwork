// PlainStream of stream.h; see stream.h for why a bounded send is
// non-blocking.

#include "stream.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>

namespace graphstore::server {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

using Clock = std::chrono::steady_clock;

std::uint32_t getU32(const char* at) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        value = (value << 8) | static_cast<unsigned char>(at[i]);
    }
    return value;
}

}  // namespace

IoResult sendBounded(int fd, const std::string& bytes, int wakeFd, int timeoutMs) {
    std::size_t sent = 0;
    auto progress = Clock::now();
    while (sent < bytes.size()) {
        const ssize_t n =
            ::send(fd, bytes.data() + sent, bytes.size() - sent, MSG_DONTWAIT | kSendFlags);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            progress = Clock::now();
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            return errno == EPIPE || errno == ECONNRESET ? IoResult::Closed : IoResult::Error;
        }
        int wait = -1;
        if (timeoutMs >= 0) {
            const auto waited =
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - progress)
                    .count();
            if (waited >= timeoutMs) {
                return IoResult::TimedOut;
            }
            wait = static_cast<int>(timeoutMs - waited);
        }
        std::array<pollfd, 2> fds{};
        fds[0].fd = fd;
        fds[0].events = POLLOUT;
        fds[1].fd = wakeFd;
        fds[1].events = POLLIN;
        const int ready = ::poll(fds.data(), wakeFd >= 0 ? 2 : 1, wait);
        if (ready < 0 && errno != EINTR) {
            return IoResult::Error;
        }
        if (ready > 0 && wakeFd >= 0 && (fds[1].revents & POLLIN) != 0) {
            return IoResult::Woken;
        }
    }
    return IoResult::Ok;
}

IoResult PlainStream::sendAll(const std::string& bytes, int wakeFd, int timeoutMs) {
    if (wakeFd < 0 && timeoutMs < 0) {
        return server::sendAll(fd_, bytes);
    }
    return sendBounded(fd_, bytes, wakeFd, timeoutMs);
}

IoResult PlainStream::readExact(std::size_t n, int wakeFd, std::string& out, int timeoutMs) {
    return server::readExact(fd_, n, wakeFd, out, timeoutMs);
}

IoResult PlainStream::readExactWithin(std::size_t n, int wakeFd, std::string& out,
                                      Clock::time_point start, int timeoutMs) {
    return server::readExactWithin(fd_, n, wakeFd, out, start, timeoutMs);
}

IoResult readFrame(Stream& stream, std::uint32_t maxBytes, int wakeFd, std::string& payload,
                   std::uint32_t& length, int timeoutMs) {
    std::string prefix;
    const IoResult read = stream.readExact(4, wakeFd, prefix, timeoutMs);
    if (read != IoResult::Ok) {
        return read;
    }
    length = getU32(prefix.data());
    if (length > maxBytes) {
        return IoResult::TooLarge;
    }
    return stream.readExact(length, wakeFd, payload, timeoutMs);
}

IoResult readFrameWithin(Stream& stream, std::uint32_t maxBytes, int wakeFd,
                         std::string& payload, std::uint32_t& length, Clock::time_point start,
                         int timeoutMs) {
    std::string prefix;
    const IoResult read = stream.readExactWithin(4, wakeFd, prefix, start, timeoutMs);
    if (read != IoResult::Ok) {
        return read;
    }
    length = getU32(prefix.data());
    if (length > maxBytes) {
        return IoResult::TooLarge;
    }
    return stream.readExactWithin(length, wakeFd, payload, start, timeoutMs);
}

}  // namespace graphstore::server
