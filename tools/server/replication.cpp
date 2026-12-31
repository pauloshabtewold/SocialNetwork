// The code behind replication.h: the message codec, the leader stream and the
// follower thread.

#include "replication.h"

#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "client.h"
#include "protocol.h"
#include "server.h"
#include "storage/crc32.h"

namespace graphstore::server {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

using Clock = std::chrono::steady_clock;

void putU32(std::string& to, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        to += static_cast<char>((value >> shift) & 0xFFu);
    }
}

void putU64(std::string& to, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        to += static_cast<char>((value >> shift) & 0xFFu);
    }
}

std::uint64_t getBig(std::string_view at, std::size_t bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
        value = (value << 8) | static_cast<unsigned char>(at[i]);
    }
    return value;
}

std::optional<std::uint64_t> parseNumber(std::string_view text, int base) {
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (error != std::errc() || end != text.data() + text.size() || text.empty()) {
        return std::nullopt;
    }
    return value;
}

// A follower that stops reading without closing would block a plain send
// forever and hold its slot and stop(), so every leader send is
// non-blocking, waits for room in poll beside the wake pipe and gives up when
// no byte has gone out for timeoutMs. MSG_DONTWAIT alone still blocked a
// large send on macOS, so the stream also sets O_NONBLOCK on the socket.
// post: Ok once every byte is sent; Woken when wakeFd is readable; TimedOut
//       after timeoutMs with no progress; Closed when the peer is gone; Error
//       with errno set otherwise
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
        const auto waited =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - progress).count();
        if (waited >= timeoutMs) {
            return IoResult::TimedOut;
        }
        std::array<pollfd, 2> fds{};
        fds[0].fd = fd;
        fds[0].events = POLLOUT;
        fds[1].fd = wakeFd;
        fds[1].events = POLLIN;
        const int ready = ::poll(fds.data(), wakeFd >= 0 ? 2 : 1,
                                 static_cast<int>(timeoutMs - waited));
        if (ready < 0 && errno != EINTR) {
            return IoResult::Error;
        }
        if (ready > 0 && wakeFd >= 0 && (fds[1].revents & POLLIN) != 0) {
            return IoResult::Woken;
        }
    }
    return IoResult::Ok;
}

// post: Ok when wakeFd is readable or the follower closed, which ends the
//       stream; TimedOut after waitMs with neither
IoResult waitBetweenChecks(int fd, int wakeFd, int waitMs) {
    std::array<pollfd, 2> fds{};
    fds[0].fd = wakeFd;
    fds[0].events = POLLIN;
    fds[1].fd = fd;
    fds[1].events = POLLIN;
    const int ready = ::poll(fds.data(), fds.size(), waitMs);
    if (ready <= 0) {
        return IoResult::TimedOut;
    }
    if ((fds[0].revents & POLLIN) != 0) {
        return IoResult::Woken;
    }
    // A follower sends nothing after its request, so a readable socket means
    // it closed or broke the protocol; either way the stream ends.
    std::array<char, 256> sink{};
    const ssize_t r = ::recv(fd, sink.data(), sink.size(), 0);
    return r > 0 ? IoResult::Error : IoResult::Closed;
}

}  // namespace

std::string encodeRecords(std::uint32_t count, std::string_view rawRecords) {
    std::string out(1, static_cast<char>(ReplKind::Records));
    putU32(out, count);
    out += rawRecords;
    return out;
}

std::string encodeSnapshotBegin(std::uint64_t nextLsn, std::uint64_t totalBytes,
                                std::uint64_t epoch) {
    std::string out(1, static_cast<char>(ReplKind::SnapshotBegin));
    putU64(out, nextLsn);
    putU64(out, totalBytes);
    putU64(out, epoch);
    return out;
}

std::string encodeSnapshotChunk(std::string_view bytes) {
    std::string out(1, static_cast<char>(ReplKind::SnapshotChunk));
    out += bytes;
    return out;
}

std::string encodeSnapshotEnd(std::uint32_t crc32) {
    std::string out(1, static_cast<char>(ReplKind::SnapshotEnd));
    putU32(out, crc32);
    return out;
}

std::string encodeHeartbeat(std::uint64_t leaderNextLsn, std::uint64_t epoch) {
    std::string out(1, static_cast<char>(ReplKind::Heartbeat));
    putU64(out, leaderNextLsn);
    putU64(out, epoch);
    return out;
}

std::optional<ReplMessage> decodeReplMessage(std::string_view out) {
    if (out.empty()) {
        return std::nullopt;
    }
    ReplMessage message;
    const std::string_view body = out.substr(1);
    switch (static_cast<unsigned char>(out[0])) {
        case static_cast<unsigned char>(ReplKind::Records):
            if (body.size() < 4) {
                return std::nullopt;
            }
            message.kind = ReplKind::Records;
            message.count = static_cast<std::uint32_t>(getBig(body, 4));
            message.bytes = std::string(body.substr(4));
            return message;
        case static_cast<unsigned char>(ReplKind::SnapshotBegin):
            if (body.size() != 24) {
                return std::nullopt;
            }
            message.kind = ReplKind::SnapshotBegin;
            message.nextLsn = getBig(body, 8);
            message.totalBytes = getBig(body.substr(8), 8);
            message.epoch = getBig(body.substr(16), 8);
            return message;
        case static_cast<unsigned char>(ReplKind::SnapshotChunk):
            message.kind = ReplKind::SnapshotChunk;
            message.bytes = std::string(body);
            return message;
        case static_cast<unsigned char>(ReplKind::SnapshotEnd):
            if (body.size() != 4) {
                return std::nullopt;
            }
            message.kind = ReplKind::SnapshotEnd;
            message.crc32 = static_cast<std::uint32_t>(getBig(body, 4));
            return message;
        case static_cast<unsigned char>(ReplKind::Heartbeat):
            if (body.size() != 16) {
                return std::nullopt;
            }
            message.kind = ReplKind::Heartbeat;
            message.nextLsn = getBig(body, 8);
            message.epoch = getBig(body.substr(8), 8);
            return message;
        default:
            return std::nullopt;
    }
}

std::string epochText(std::uint64_t epoch) {
    std::array<char, 17> text{};
    std::snprintf(text.data(), text.size(), "%016llx", static_cast<unsigned long long>(epoch));
    return std::string(text.data());
}

void streamToFollower(int fd, cli::Session& session, std::uint64_t epoch,
                      std::string_view request, int wakeFd, int sendTimeoutMs,
                      std::mutex& snapshotSlot) {
    const auto send = [&](const std::string& message) {
        return sendBounded(fd, encodeResponse({cli::kExitOk, message, ""}), wakeFd,
                           sendTimeoutMs) == IoResult::Ok;
    };
    const auto refuse = [&](int code, const std::string& line) {
        sendBounded(fd, encodeResponse({code, "", line + "\n"}), wakeFd, sendTimeoutMs);
    };
    const std::vector<std::string> words = cli::splitWords(std::string(request));
    const std::optional<std::uint64_t> from =
        words.size() == 3 ? parseNumber(words[2], 10) : std::nullopt;
    if (!from) {
        refuse(cli::kExitUsage, "usage: repl-follow <epoch|-> <next-lsn>");
        return;
    }
    // The connection's own thread owns fd and closes it after this returns,
    // so the flag needs no restoring.
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        refuse(cli::kExitStore, "repl-follow: cannot make the stream non-blocking");
        return;
    }
    DurableNetwork& net = session.net;
    bool wantSnapshot = words[1] != epochText(epoch);
    storage::Lsn next = *from;
    // A heartbeat is due at once, so a follower that is already level learns
    // that this leader run accepted its subscription without waiting
    // kReplHeartbeatMs.
    const auto heartbeatDue = [] {
        return Clock::now() - std::chrono::milliseconds(kReplHeartbeatMs);
    };
    auto lastSend = heartbeatDue();
    while (true) {
        if (wantSnapshot) {
            // Declared before the snapshot, so the copy is freed before the
            // slot is released.
            std::unique_lock<std::mutex> slot(snapshotSlot, std::try_to_lock);
            while (!slot.owns_lock()) {
                if (waitBetweenChecks(fd, wakeFd, kReplPollMs) != IoResult::TimedOut) {
                    return;
                }
                (void)slot.try_lock();  // owns_lock() above reads the result
            }
            storage::Result<storage::DurableStore::DataSnapshot> snapshot = net.snapshotData();
            if (!snapshot.ok()) {
                refuse(cli::kExitStore, snapshot.status().message());
                return;
            }
            const std::string& bytes = snapshot.value().bytes;
            if (!send(encodeSnapshotBegin(snapshot.value().nextLsn, bytes.size(), epoch))) {
                return;
            }
            for (std::size_t at = 0; at < bytes.size(); at += kReplChunkBytes) {
                if (!send(encodeSnapshotChunk(std::string_view(bytes).substr(at, kReplChunkBytes)))) {
                    return;
                }
            }
            const std::uint32_t crc =
                storage::crc32(std::as_bytes(std::span(bytes.data(), bytes.size())));
            if (!send(encodeSnapshotEnd(crc))) {
                return;
            }
            next = snapshot.value().nextLsn;
            wantSnapshot = false;
            lastSend = heartbeatDue();
        }
        storage::Result<storage::Shippable> shipped = net.shipRecords(next, kReplBatchBytes);
        if (!shipped.ok()) {
            // A follower ahead of this log, such as one that followed a
            // different store before, starts over from a snapshot.
            if (shipped.status().code() == storage::StatusCode::InvalidArgument) {
                wantSnapshot = true;
                continue;
            }
            refuse(cli::kExitStore, shipped.status().message());
            return;
        }
        if (shipped.value().needSnapshot) {
            wantSnapshot = true;
            continue;
        }
        if (!shipped.value().bytes.empty()) {
            const auto count = static_cast<std::uint32_t>(shipped.value().next - next);
            if (!send(encodeRecords(count, shipped.value().bytes))) {
                return;
            }
            next = shipped.value().next;
            lastSend = Clock::now();
            continue;
        }
        if (Clock::now() - lastSend >= std::chrono::milliseconds(kReplHeartbeatMs)) {
            if (!send(encodeHeartbeat(net.nextLsn(), epoch))) {
                return;
            }
            lastSend = Clock::now();
        }
        if (waitBetweenChecks(fd, wakeFd, kReplPollMs) != IoResult::TimedOut) {
            return;
        }
    }
}

Follower::Follower(Server& server, std::string store, std::string host, std::uint16_t port)
    : server_(server), store_(std::move(store)), host_(std::move(host)), port_(port) {
    status_.leader = host_ + ":" + std::to_string(port_);
}

Follower::~Follower() {
    stop();
    for (const int fd : {wakeRead_, wakeWrite_}) {
        if (fd >= 0) {
            ::close(fd);
        }
    }
}

void Follower::start() {
    std::array<int, 2> wake{-1, -1};
    if (::pipe(wake.data()) != 0 || !setCloseOnExec(wake[0]) || !setCloseOnExec(wake[1])) {
        const int err = errno;
        for (const int fd : wake) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        throw std::system_error(err, std::generic_category(), "follower wake pipe");
    }
    wakeRead_ = wake[0];
    wakeWrite_ = wake[1];
    setApplied(false);
    thread_ = std::thread(&Follower::run, this);
}

void Follower::stop() {
    if (!stopping_.exchange(true) && wakeWrite_ >= 0) {
        const char byte = 's';
        while (::write(wakeWrite_, &byte, 1) < 0 && errno == EINTR) {
        }
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

FollowerStatus Follower::status() const {
    const std::lock_guard<std::mutex> lock(statusMutex_);
    return status_;
}

void Follower::setConnected(bool connected, std::uint64_t epoch) {
    const std::lock_guard<std::mutex> lock(statusMutex_);
    status_.connected = connected;
    status_.epoch = connected ? epoch : 0;
}

bool Follower::stopIfBroken() {
    const storage::Status broken = server_.session().net.brokenStatus();
    if (broken.ok()) {
        return false;
    }
    std::cerr << host_ << ":" << port_ << ": replication stopped until the server is restarted: "
              << broken.message() << "\n";
    const std::lock_guard<std::mutex> lock(statusMutex_);
    status_.broken = true;
    return true;
}

void Follower::setApplied(bool snapshot) {
    const storage::Lsn next = server_.session().net.nextLsn();
    const std::lock_guard<std::mutex> lock(statusMutex_);
    status_.appliedLsn = next == 0 ? 0 : next - 1;
    if (snapshot) {
        ++status_.snapshots;
    }
}

void Follower::run() {
    while (!stopping_.load()) {
        follow();
        setConnected(false);
        if (status().broken) {
            break;
        }
        pollfd wake{wakeRead_, POLLIN, 0};
        if (::poll(&wake, 1, kReplReconnectMs) > 0 && (wake.revents & POLLIN) != 0) {
            break;
        }
    }
}

std::optional<std::uint64_t> Follower::markerEpoch() const {
    std::ifstream marker(cli::replicaPathFor(store_));
    std::string word;
    if (!(marker >> word) || word.rfind("epoch=", 0) != 0) {
        return std::nullopt;
    }
    return parseNumber(std::string_view(word).substr(6), 16);
}

// The marker goes in by rename, so it names a whole epoch or is absent; an
// absent marker only costs one more snapshot.
bool Follower::writeMarker(std::uint64_t epoch) const {
    const std::string path = cli::replicaPathFor(store_);
    const std::string temp = path + ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        out << "epoch=" << epochText(epoch) << " leader=" << host_ << ":" << port_ << "\n";
        if (!out.flush()) {
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    return !ec;
}

void Follower::follow() {
    std::variant<Connection, ClientError> opened =
        Connection::open(host_, port_, kReplReadTimeoutMs, wakeRead_);
    if (std::holds_alternative<ClientError>(opened)) {
        return;
    }
    Connection& connection = std::get<Connection>(opened);
    DurableNetwork& net = server_.session().net;
    const std::optional<std::uint64_t> epoch = markerEpoch();
    const std::string request = "repl-follow " + (epoch ? epochText(*epoch) : std::string("-")) +
                                " " + std::to_string(net.nextLsn());
    if (connection.send(request)) {
        return;
    }
    // The epoch this subscription holds: the one sent until a snapshot
    // installs another.
    std::uint64_t held = epoch.value_or(0);
    const std::string snapshotPath = store_ + ".repl-snapshot";
    std::ofstream snapshot;
    ReplMessage begun;
    std::uint64_t received = 0;
    std::uint32_t crc = storage::crc32Init();
    const auto failed = [&](const std::string& why) {
        std::cerr << host_ << ":" << port_ << ": replication: " << why << "\n";
    };
    while (!stopping_.load()) {
        IoResult read = IoResult::Ok;
        std::variant<Response, ClientError> got =
            connection.receive(kReplReadTimeoutMs, wakeRead_, read);
        if (std::holds_alternative<ClientError>(got)) {
            return;
        }
        const Response& response = std::get<Response>(got);
        if (response.code != cli::kExitOk) {
            failed("the leader refused: " + response.err);
            return;
        }
        std::optional<ReplMessage> message = decodeReplMessage(response.out);
        if (!message) {
            failed("a message does not decode");
            return;
        }
        if (message->kind == ReplKind::Records) {
            storage::Status applied = storage::Status::okStatus();
            {
                const std::unique_lock<storage::SharedLatch> gate(server_.gate());
                applied = net.applyShipped(message->bytes);
            }
            if (!applied.ok()) {
                failed(applied.message());
                stopIfBroken();
                return;
            }
            setApplied(false);
            setConnected(true, held);
        } else if (message->kind == ReplKind::Heartbeat) {
            setConnected(true, message->epoch);
        } else if (message->kind == ReplKind::SnapshotBegin) {
            begun = *message;
            received = 0;
            crc = storage::crc32Init();
            snapshot = std::ofstream(snapshotPath, std::ios::binary | std::ios::trunc);
        } else if (message->kind == ReplKind::SnapshotChunk) {
            received += message->bytes.size();
            if (!snapshot.is_open() || received > begun.totalBytes) {
                failed("a snapshot chunk arrived outside a snapshot");
                return;
            }
            crc = storage::crc32Update(
                crc, std::as_bytes(std::span(message->bytes.data(), message->bytes.size())));
            snapshot.write(message->bytes.data(),
                           static_cast<std::streamsize>(message->bytes.size()));
        } else if (message->kind == ReplKind::SnapshotEnd) {
            snapshot.close();
            if (received != begun.totalBytes || storage::crc32Final(crc) != message->crc32 ||
                snapshot.fail()) {
                failed("the snapshot arrived damaged");
                return;
            }
            storage::Status installed = storage::Status::okStatus();
            {
                const std::unique_lock<storage::SharedLatch> gate(server_.gate());
                installed = net.installSnapshot(snapshotPath, begun.nextLsn);
            }
            if (!installed.ok()) {
                failed(installed.message());
                stopIfBroken();
                return;
            }
            if (!writeMarker(begun.epoch)) {
                failed("cannot write " + cli::replicaPathFor(store_));
            }
            held = begun.epoch;
            setApplied(true);
            setConnected(true, held);
        }
    }
}

}  // namespace graphstore::server
