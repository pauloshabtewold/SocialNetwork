// Token file loading and comparison for auth.h. No refusal message holds any
// byte of the file.

#include "auth.h"

#include <array>
#include <cerrno>
#include <cstring>
#include <string>
#include <utility>
#include <variant>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphstore::server {

namespace {

using Loaded = std::variant<std::string, std::string>;

Loaded refused(const std::string& path, const std::string& rule) {
    return Loaded(std::in_place_index<1>, path + ": " + rule);
}

// post: the bytes read from fd into data, up to size, until end of file or a
//       read error
std::size_t readUpTo(int fd, char* data, std::size_t size) {
    std::size_t got = 0;
    while (got < size) {
        const ssize_t n = ::read(fd, data + got, size - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    return got;
}

// post: whether length is in the token bounds and every byte is printable
//       non-space ASCII
bool tokenShaped(const char* data, std::size_t length) {
    if (length < kMinTokenBytes || length > kMaxTokenBytes) {
        return false;
    }
    for (std::size_t i = 0; i < length; ++i) {
        const auto c = static_cast<unsigned char>(data[i]);
        if (c < 0x21 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::variant<std::string, std::string> loadTokenFile(const std::string& path) {
    // O_NOFOLLOW refuses a symlink as the last path component and O_NONBLOCK
    // keeps a FIFO from blocking the open; fstat then checks the file that is
    // read, not the path.
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return refused(path, std::string("cannot open the token file: ") + std::strerror(errno));
    }
    struct stat info {};
    const bool statted = ::fstat(fd, &info) == 0;
    if (!statted || !S_ISREG(info.st_mode)) {
        ::close(fd);
        return refused(path, "the token file must be a regular file");
    }
    if ((info.st_mode & 077) != 0) {
        ::close(fd);
        return refused(path, "the token file must have no permission bits for group or others"
                             " (chmod 600)");
    }
    // One byte past the longest token plus its line end tells a long first
    // line from an allowed one.
    std::array<char, kMaxTokenBytes + 2> buffer{};
    const std::size_t got = readUpTo(fd, buffer.data(), buffer.size());
    ::close(fd);
    std::size_t length = 0;
    while (length < got && buffer[length] != '\n') {
        ++length;
    }
    const std::string rule = "the first line must hold " + std::to_string(kMinTokenBytes) +
                             " to " + std::to_string(kMaxTokenBytes) +
                             " printable non-space ASCII bytes";
    if (!tokenShaped(buffer.data(), length)) {
        wipeSecret(buffer.data(), buffer.size());
        return refused(path, rule);
    }
    std::string token(buffer.data(), length);
    wipeSecret(buffer.data(), buffer.size());
    return Loaded(std::in_place_index<0>, std::move(token));
}

void wipeSecret(char* data, std::size_t size) noexcept {
    volatile char* bytes = data;
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = '\0';
    }
}

void wipeSecret(std::string& text) noexcept {
    wipeSecret(text.data(), text.size());
    text.clear();
}

bool tokensEqual(const std::string& given, const std::string& expected) {
    // A length mismatch only sets the accumulator, so the loop below still
    // runs over every byte of expected; bytes past the end of given compare
    // as 0.
    volatile unsigned char difference = given.size() == expected.size() ? 0 : 1;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const unsigned char other =
            i < given.size() ? static_cast<unsigned char>(given[i]) : static_cast<unsigned char>(0);
        difference = static_cast<unsigned char>(difference |
                                                (other ^ static_cast<unsigned char>(expected[i])));
    }
    return difference == 0;
}

}  // namespace graphstore::server
