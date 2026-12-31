#ifndef GRAPHSTORE_TESTS_M12_AUTH_M12_SUPPORT_H
#define GRAPHSTORE_TESTS_M12_AUTH_M12_SUPPORT_H

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "protocol.h"

extern char** environ;

// Helpers shared by the M12 auth and TLS tests: scratch dirs, random tokens,
// token files, child processes of the real programs and a raw GSP1 socket.
// Nothing here calls the code under test except the GSP1 framing helpers of
// protocol.h, which predate M12.
namespace graphstore::test::m12 {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

inline constexpr const char* kHost = "127.0.0.1";
inline constexpr auto kStartWait = std::chrono::seconds(20);
inline constexpr auto kRunWait = std::chrono::seconds(60);

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m12_auth_test_" + std::to_string(rng()));
        fs::create_directories(path_);
    }
    ~ScratchDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

inline bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

inline std::string fileText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// post: n lower-case hex characters drawn from std::random_device
inline std::string randomToken(std::size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device device;
    std::string token;
    token.reserve(n);
    while (token.size() < n) {
        unsigned value = device();
        for (int i = 0; i < 8 && token.size() < n; ++i) {
            token.push_back(kHex[value & 0xFu]);
            value >>= 4;
        }
    }
    return token;
}

// post: path holds firstLine and a newline, with exactly mode as its
//       permission bits; false when a call failed
inline bool writeTokenFile(const fs::path& path, const std::string& firstLine, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const std::string bytes = firstLine + "\n";
    std::size_t sent = 0;
    bool ok = true;
    while (ok && sent < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + sent, bytes.size() - sent);
        if (n <= 0) {
            ok = false;
        } else {
            sent += static_cast<std::size_t>(n);
        }
    }
    if (ok && ::fchmod(fd, mode) != 0) {
        ok = false;
    }
    if (::close(fd) != 0) {
        ok = false;
    }
    return ok;
}

// A child process with stdin /dev/null and stdout and stderr in files.
struct Child {
    pid_t pid = -1;
    fs::path out;
    fs::path err;
};

// post: the child running argv, or pid -1
inline Child spawnChild(const std::vector<std::string>& argv, const fs::path& out,
                        const fs::path& err) {
    Child child{-1, out, err};
    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const std::string& arg : argv) {
        args.push_back(const_cast<char*>(arg.c_str()));
    }
    args.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        return child;
    }
    const bool set =
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0) == 0 &&
        posix_spawn_file_actions_addopen(&actions, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
                                         0600) == 0 &&
        posix_spawn_file_actions_addopen(&actions, 2, err.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
                                         0600) == 0;
    pid_t pid = -1;
    if (set && posix_spawn(&pid, args[0], &actions, nullptr, args.data(), environ) == 0) {
        child.pid = pid;
    }
    posix_spawn_file_actions_destroy(&actions);
    return child;
}

// post: the exit code, 128 + signal for a signalled child, nothing while it
//       still runs
inline std::optional<int> reapNoWait(pid_t pid) {
    int status = 0;
    const pid_t done = ::waitpid(pid, &status, WNOHANG);
    if (done != pid) {
        return std::nullopt;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

// post: the child's exit code within limit; -1 after a SIGKILL on timeout.
//       The child is reaped either way
inline int waitExit(Child& child, std::chrono::milliseconds limit) {
    const auto deadline = Clock::now() + limit;
    while (Clock::now() < deadline) {
        if (std::optional<int> code = reapNoWait(child.pid)) {
            child.pid = -1;
            return *code;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::kill(child.pid, SIGKILL);
    int status = 0;
    ::waitpid(child.pid, &status, 0);
    child.pid = -1;
    return -1;
}

// post: argv run to its end (killed after kRunWait), its exit code; stdout
//       and stderr in out and err
inline int runToEnd(const std::vector<std::string>& argv, const fs::path& out,
                    const fs::path& err) {
    Child child = spawnChild(argv, out, err);
    if (child.pid < 0) {
        ADD_FAILURE() << "spawn " << argv[0] << " failed";
        return -2;
    }
    return waitExit(child, kRunWait);
}

// post: the child SIGTERMed and reaped, SIGKILLed after 10 s; nothing when
//       it already ended
inline void stopChild(Child& child) {
    if (child.pid < 0) {
        return;
    }
    ::kill(child.pid, SIGTERM);
    waitExit(child, std::chrono::seconds(10));
}

// The lines of text.
inline std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> result;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        result.push_back(line);
    }
    return result;
}

// post: the value of the key=value word key in line, nothing when absent
inline std::optional<std::string> field(const std::string& line, const std::string& key) {
    std::istringstream words(line);
    std::string word;
    while (words >> word) {
        if (word.rfind(key + "=", 0) == 0) {
            return word.substr(key.size() + 1);
        }
    }
    return std::nullopt;
}

// post: the port of the 'listening ... port=<p> ...' line the child wrote
//       to its stdout within kStartWait; nothing when the child exited
//       first (its exit code in exitCode) or the wait ran out
inline std::optional<std::uint16_t> waitListening(Child& child, int& exitCode) {
    exitCode = -1;
    const auto deadline = Clock::now() + kStartWait;
    while (Clock::now() < deadline) {
        for (const std::string& line : lines(fileText(child.out))) {
            if (line.rfind("listening ", 0) == 0) {
                if (std::optional<std::string> port = field(line, "port")) {
                    return static_cast<std::uint16_t>(std::stoul(*port));
                }
            }
        }
        if (std::optional<int> code = reapNoWait(child.pid)) {
            child.pid = -1;
            exitCode = *code;
            return std::nullopt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

// post: whether some line of text starts with prefix
inline bool hasLineStarting(const std::string& text, const std::string& prefix) {
    for (const std::string& line : lines(text)) {
        if (line.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

// post: a loopback socket connected to port that sent kMagic; -1 on failure
inline int rawConnect(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 ||
        !server::configureSocket(fd) ||
        server::sendAll(fd, std::string(server::kMagic.begin(), server::kMagic.end())) !=
            server::IoResult::Ok) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// post: the next response frame on fd within timeoutMs, decoded; nothing
//       otherwise, with what the read returned in io
inline std::optional<server::Response> rawFrame(int fd, server::IoResult& io, int timeoutMs) {
    std::string payload;
    io = server::readFrame(fd, std::size_t{server::kMaxResponseBytes}, -1, payload, timeoutMs);
    if (io != server::IoResult::Ok) {
        return std::nullopt;
    }
    return server::decodeResponse(payload);
}

// post: the response to line on fd; code -1 with the failure in err
inline server::Response rawCall(int fd, const std::string& line) {
    if (server::sendAll(fd, server::encodeRequest(line)) != server::IoResult::Ok) {
        return {-1, "", "send failed"};
    }
    server::IoResult io = server::IoResult::Ok;
    std::optional<server::Response> response = rawFrame(fd, io, 10000);
    if (!response) {
        return {-1, "", "no response frame, io " + std::to_string(static_cast<int>(io))};
    }
    return *response;
}

}  // namespace graphstore::test::m12

#endif
