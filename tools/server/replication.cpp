// The code behind replication.h: the message codec, the leader stream and the
// follower thread.

#include "replication.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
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

#include "auth.h"
#include "client.h"
#include "protocol.h"
#include "server.h"
#include "storage/crc32.h"

namespace graphstore::server {

namespace {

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

namespace {

// One leader stream: the follower's stream, the store it ships from, and the
// wake fd and send bound every send obeys.
class LeaderStream {
public:
    enum class Shipped { Sent, Idle, NeedSnapshot, Ended };

    LeaderStream(Stream& stream, DurableNetwork& net, std::uint64_t epoch, int wakeFd,
                 int sendTimeoutMs)
        : stream_(stream), net_(net), epoch_(epoch), wakeFd_(wakeFd),
          sendTimeoutMs_(sendTimeoutMs) {}

    bool send(const std::string& message) {
        return stream_.sendAll(encodeResponse({cli::kExitOk, message, ""}), wakeFd_,
                               sendTimeoutMs_) == IoResult::Ok;
    }

    void refuse(int code, const std::string& line) {
        stream_.sendAll(encodeResponse({code, "", line + "\n"}), wakeFd_, sendTimeoutMs_);
    }

    // post: the follower's next LSN from request, wantSnapshot set when the
    //       epoch it names is not this run's, and the stream non-blocking;
    //       nothing after the refusal of a bad request
    std::optional<storage::Lsn> accept(std::string_view request, bool& wantSnapshot) {
        const std::vector<std::string> words = cli::splitWords(std::string(request));
        const std::optional<std::uint64_t> from =
            words.size() == 3 ? parseNumber(words[2], 10) : std::nullopt;
        if (!from) {
            refuse(cli::kExitUsage, "usage: repl-follow <epoch|-> <next-lsn>");
            return std::nullopt;
        }
        // sendBounded needs O_NONBLOCK as well as MSG_DONTWAIT (stream.h: on
        // macOS a large send blocks with the flag alone). The connection's own
        // thread owns fd and closes it after the stream ends, so the flag needs
        // no restoring.
        const int fd = stream_.fd();
        const int flags = ::fcntl(fd, F_GETFL);
        if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
            refuse(cli::kExitStore, "repl-follow: cannot make the stream non-blocking");
            return std::nullopt;
        }
        wantSnapshot = words[1] != epochText(epoch_);
        return *from;
    }

    IoResult idleWait() { return waitBetweenChecks(stream_.fd(), wakeFd_, kReplPollMs); }

    // post: a whole snapshot sent while holding snapshotSlot and next set to
    //       its next LSN; false when the stream ended first
    bool sendSnapshot(std::mutex& snapshotSlot, storage::Lsn& next) {
        // Declared before the snapshot, so the copy is freed before the slot
        // is released.
        std::unique_lock<std::mutex> slot(snapshotSlot, std::try_to_lock);
        while (!slot.owns_lock()) {
            if (idleWait() != IoResult::TimedOut) {
                return false;
            }
            (void)slot.try_lock();  // owns_lock() above reads the result
        }
        storage::Result<storage::DurableStore::DataSnapshot> snapshot = net_.snapshotData();
        if (!snapshot.ok()) {
            refuse(cli::kExitStore, snapshot.status().message());
            return false;
        }
        const std::string& bytes = snapshot.value().bytes;
        if (!send(encodeSnapshotBegin(snapshot.value().nextLsn, bytes.size(), epoch_))) {
            return false;
        }
        for (std::size_t at = 0; at < bytes.size(); at += kReplChunkBytes) {
            if (!send(encodeSnapshotChunk(std::string_view(bytes).substr(at, kReplChunkBytes)))) {
                return false;
            }
        }
        const std::uint32_t crc =
            storage::crc32(std::as_bytes(std::span(bytes.data(), bytes.size())));
        if (!send(encodeSnapshotEnd(crc))) {
            return false;
        }
        next = snapshot.value().nextLsn;
        return true;
    }

    // post: Sent with next moved past the records sent, Idle when the log
    //       holds nothing from next, NeedSnapshot when next is not in the
    //       log, Ended when the send or the store failed
    Shipped shipOnce(storage::Lsn& next) {
        storage::Result<storage::Shippable> shipped = net_.shipRecords(next, kReplBatchBytes);
        if (!shipped.ok()) {
            // A follower ahead of this log, such as one that followed a
            // different store before, starts over from a snapshot.
            if (shipped.status().code() == storage::StatusCode::InvalidArgument) {
                return Shipped::NeedSnapshot;
            }
            refuse(cli::kExitStore, shipped.status().message());
            return Shipped::Ended;
        }
        if (shipped.value().needSnapshot) {
            return Shipped::NeedSnapshot;
        }
        if (shipped.value().bytes.empty()) {
            return Shipped::Idle;
        }
        const auto count = static_cast<std::uint32_t>(shipped.value().next - next);
        if (!send(encodeRecords(count, shipped.value().bytes))) {
            return Shipped::Ended;
        }
        next = shipped.value().next;
        return Shipped::Sent;
    }

private:
    Stream& stream_;
    DurableNetwork& net_;
    const std::uint64_t epoch_;
    const int wakeFd_;
    const int sendTimeoutMs_;
};

}  // namespace

void streamToFollower(Stream& stream, cli::Session& session, std::uint64_t epoch,
                      std::string_view request, int wakeFd, int sendTimeoutMs,
                      std::mutex& snapshotSlot) {
    LeaderStream leader(stream, session.net, epoch, wakeFd, sendTimeoutMs);
    bool wantSnapshot = false;
    const std::optional<storage::Lsn> from = leader.accept(request, wantSnapshot);
    if (!from) {
        return;
    }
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
            if (!leader.sendSnapshot(snapshotSlot, next)) {
                return;
            }
            wantSnapshot = false;
            lastSend = heartbeatDue();
        }
        const LeaderStream::Shipped shipped = leader.shipOnce(next);
        if (shipped == LeaderStream::Shipped::Ended) {
            return;
        }
        if (shipped == LeaderStream::Shipped::NeedSnapshot) {
            wantSnapshot = true;
            continue;
        }
        if (shipped == LeaderStream::Shipped::Sent) {
            lastSend = Clock::now();
            continue;
        }
        if (Clock::now() - lastSend >= std::chrono::milliseconds(kReplHeartbeatMs)) {
            if (!leader.send(encodeHeartbeat(session.net.nextLsn(), epoch))) {
                return;
            }
            lastSend = Clock::now();
        }
        if (leader.idleWait() != IoResult::TimedOut) {
            return;
        }
    }
}

Follower::Follower(Server& server, std::string store, std::string host, std::uint16_t port,
                   FollowerOptions options)
    : server_(server),
      store_(std::move(store)),
      host_(std::move(host)),
      port_(port),
      options_(std::move(options)) {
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

// A fault that outlasts one subscription (a full disk, a refused token, a
// leader that is down) would otherwise cost a reconnect, and possibly a whole
// snapshot from the leader, every kReplReconnectMs, so the wait doubles after
// each subscription that made no progress, up to kReplMaxReconnectMs.
void Follower::run() {
    int delayMs = kReplReconnectMs;
    while (!stopping_.load()) {
        progressed_ = false;
        follow();
        setConnected(false);
        if (status().broken) {
            break;
        }
        if (progressed_) {
            delayMs = kReplReconnectMs;
        }
        pollfd wake{wakeRead_, POLLIN, 0};
        if (::poll(&wake, 1, delayMs) > 0 && (wake.revents & POLLIN) != 0) {
            break;
        }
        if (!progressed_) {
            delayMs = std::min(delayMs * 2, kReplMaxReconnectMs);
        }
    }
}

void Follower::madeProgress() {
    progressed_ = true;
    lastFailure_.clear();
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
// absent marker only costs one more snapshot. The temp file is synced before
// the rename and the directory after it, so after a power loss the marker is
// the old one or the new one, never empty: without it the store would lose
// its read-only guard.
bool Follower::writeMarker(std::uint64_t epoch) const {
    const std::string path = cli::replicaPathFor(store_);
    const std::string temp = path + ".tmp";
    const std::string text =
        "epoch=" + epochText(epoch) + " leader=" + host_ + ":" + std::to_string(port_) + "\n";
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    std::size_t written = 0;
    while (written < text.size()) {
        const ssize_t n = ::write(fd, text.data() + written, text.size() - written);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
        ::close(fd);
        return false;
    }
    if (::close(fd) != 0) {
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        return false;
    }
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (parent.empty()) {
        parent = ".";
    }
    const int dir = ::open(parent.c_str(), O_RDONLY | O_CLOEXEC);
    if (dir < 0) {
        return false;
    }
    const bool synced = ::fsync(dir) == 0;
    return ::close(dir) == 0 && synced;
}

// The snapshot a subscription is receiving: the file its chunks go to, the
// SnapshotBegin that opened it, and the bytes and CRC32 so far.
struct Follower::SnapshotReceipt {
    std::string path;
    std::ofstream file;
    ReplMessage begun;
    std::uint64_t received = 0;
    std::uint32_t crc = storage::crc32Init();
};

void Follower::reportFailure(const std::string& why) const {
    std::cerr << host_ << ":" << port_ << ": replication: " << why << "\n";
}

// A fault that ends every subscription the same way is written once, not on
// every retry, until a subscription makes progress again.
void Follower::reportFailureOnce(const std::string& why) {
    if (why == lastFailure_) {
        return;
    }
    lastFailure_ = why;
    reportFailure(why);
}

// A follower retries after every failure, so a cause is written once when
// it first appears, not on every retry. The connection error names the server
// and the reason. For a message that holds the token, a fixed line is written,
// so the token never reaches stderr.
void Follower::reportOpenError(const std::string& message) {
    if (message == lastOpenError_) {
        return;
    }
    lastOpenError_ = message;
    if (!options_.token.empty() && message.find(options_.token) != std::string::npos) {
        reportFailure("cannot connect to the leader (its reason is not shown: it holds the token)");
        return;
    }
    reportFailure("cannot connect to the leader: " + message);
}

std::optional<Connection> Follower::connectToLeader() {
    // The TLS handshake obeys the same stop and silence rules as the stream
    // after it, so a leader that accepts but never answers cannot hold
    // stop() or the reconnect.
    ClientOptions client;
    client.token = options_.token;
    client.tls = options_.tls;
    client.timeoutMs = kReplReadTimeoutMs;
    client.wakeFd = wakeRead_;
    client.handshakeTimeoutMs = kReplReadTimeoutMs;
    std::variant<Connection, ClientError> opened = Connection::open(host_, port_, client);
    // The connection's copy of the token is not needed past the auth line;
    // options_.token stays for the next subscribe.
    wipeSecret(client.token);
    if (const ClientError* error = std::get_if<ClientError>(&opened)) {
        if (!stopping_.load()) {
            reportOpenError(error->message);
        }
        return std::nullopt;
    }
    lastOpenError_.clear();
    return std::move(std::get<Connection>(opened));
}

void Follower::follow() {
    std::optional<Connection> opened = connectToLeader();
    if (!opened) {
        return;
    }
    Connection& connection = *opened;
    const std::optional<std::uint64_t> epoch = markerEpoch();
    const std::string request = "repl-follow " + (epoch ? epochText(*epoch) : std::string("-")) +
                                " " + std::to_string(server_.session().net.nextLsn());
    if (connection.send(request)) {
        return;
    }
    // The epoch this subscription holds: the one sent until a snapshot
    // installs another.
    std::uint64_t held = epoch.value_or(0);
    SnapshotReceipt receipt;
    receipt.path = store_ + ".repl-snapshot";
    while (!stopping_.load()) {
        IoResult read = IoResult::Ok;
        std::variant<Response, ClientError> got =
            connection.receive(kReplReadTimeoutMs, wakeRead_, read);
        if (std::holds_alternative<ClientError>(got)) {
            return;
        }
        const Response& response = std::get<Response>(got);
        if (response.code != cli::kExitOk) {
            reportFailureOnce("the leader refused: " + response.err);
            return;
        }
        std::optional<ReplMessage> message = decodeReplMessage(response.out);
        if (!message) {
            reportFailureOnce("a message does not decode");
            return;
        }
        if (!handleMessage(*message, receipt, held)) {
            return;
        }
    }
}

bool Follower::handleMessage(const ReplMessage& message, SnapshotReceipt& receipt,
                             std::uint64_t& held) {
    switch (message.kind) {
        case ReplKind::Records:
            return applyRecords(message.count, message.bytes, held);
        case ReplKind::Heartbeat:
            madeProgress();
            setConnected(true, message.epoch);
            return true;
        case ReplKind::SnapshotBegin: {
            receipt.begun = message;
            receipt.received = 0;
            receipt.crc = storage::crc32Init();
            errno = 0;
            receipt.file = std::ofstream(receipt.path, std::ios::binary | std::ios::trunc);
            if (!receipt.file.is_open()) {
                const int failure = errno;
                reportFailureOnce("cannot open " + receipt.path + " for the snapshot" +
                                  (failure != 0 ? std::string(": ") + std::strerror(failure)
                                                : std::string()));
                return false;
            }
            return true;
        }
        case ReplKind::SnapshotChunk:
            return receiveSnapshotChunk(receipt, message.bytes);
        case ReplKind::SnapshotEnd:
            return installReceivedSnapshot(receipt, message.crc32, held);
    }
    return true;
}

// The leader sets count to the LSNs the batch spans, so a batch that
// appended another number of records ends the subscription; the records it
// did append passed the store's own checks and stay.
bool Follower::applyRecords(std::uint32_t count, const std::string& bytes, std::uint64_t held) {
    storage::Status applied = storage::Status::okStatus();
    storage::Lsn before = 0;
    storage::Lsn after = 0;
    {
        const std::unique_lock<storage::SharedLatch> gate(server_.gate());
        before = server_.session().net.nextLsn();
        applied = server_.session().net.applyShipped(bytes);
        after = server_.session().net.nextLsn();
    }
    if (!applied.ok()) {
        reportFailureOnce(applied.message());
        stopIfBroken();
        return false;
    }
    if (after - before != count) {
        setApplied(false);
        reportFailureOnce("a batch announced " + std::to_string(count) + " records and held " +
                          std::to_string(after - before));
        return false;
    }
    madeProgress();
    setApplied(false);
    setConnected(true, held);
    return true;
}

bool Follower::receiveSnapshotChunk(SnapshotReceipt& receipt, const std::string& bytes) {
    receipt.received += bytes.size();
    if (!receipt.file.is_open() || receipt.received > receipt.begun.totalBytes) {
        reportFailureOnce("a snapshot chunk arrived outside a snapshot");
        return false;
    }
    receipt.crc =
        storage::crc32Update(receipt.crc, std::as_bytes(std::span(bytes.data(), bytes.size())));
    receipt.file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return true;
}

bool Follower::installReceivedSnapshot(SnapshotReceipt& receipt, std::uint32_t crc32,
                                       std::uint64_t& held) {
    receipt.file.close();
    if (receipt.received != receipt.begun.totalBytes ||
        storage::crc32Final(receipt.crc) != crc32 || receipt.file.fail()) {
        reportFailureOnce("the snapshot arrived damaged");
        return false;
    }
    storage::Status installed = storage::Status::okStatus();
    {
        const std::unique_lock<storage::SharedLatch> gate(server_.gate());
        installed = server_.session().net.installSnapshot(receipt.path, receipt.begun.nextLsn);
    }
    if (!installed.ok()) {
        reportFailureOnce(installed.message());
        stopIfBroken();
        return false;
    }
    madeProgress();
    if (!writeMarker(receipt.begun.epoch)) {
        reportFailure("cannot write " + cli::replicaPathFor(store_));
    }
    held = receipt.begun.epoch;
    setApplied(true);
    setConnected(true, held);
    return true;
}

}  // namespace graphstore::server
