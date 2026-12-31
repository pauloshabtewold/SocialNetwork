#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <thread>

#include <sys/socket.h>
#include <unistd.h>

#include "protocol.h"

// readExact (protocol.h) grows its buffer with the bytes that arrive, not to
// the length a peer declares, and still returns every byte of a long read.
namespace {

namespace server = graphstore::server;

class SocketPair : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds_), 0); }
    void TearDown() override {
        for (const int fd : fds_) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
    }

    int fds_[2] = {-1, -1};
};

// A peer that declares 200 MiB and sends 10 bytes leaves a buffer of at most
// two read chunks, not one of 200 MiB.
TEST_F(SocketPair, ShortPeerHoldsAtMostTwoChunks) {
    ASSERT_EQ(server::sendAll(fds_[1], "0123456789"), server::IoResult::Ok);
    ::close(fds_[1]);
    fds_[1] = -1;
    std::string out;
    EXPECT_EQ(server::readExact(fds_[0], std::size_t{200} << 20, -1, out, 5000),
              server::IoResult::Closed);
    EXPECT_LE(out.capacity(), 2 * server::kReadChunkBytes);
}

// A read of three chunks and 7 bytes returns exactly the bytes sent.
TEST_F(SocketPair, LongReadReturnsEveryByte) {
    std::string sent(3 * server::kReadChunkBytes + 7, '\0');
    for (std::size_t i = 0; i < sent.size(); ++i) {
        sent[i] = static_cast<char>((i * 131) % 251);
    }
    server::IoResult wrote = server::IoResult::Error;
    std::thread writer([&] { wrote = server::sendAll(fds_[1], sent); });
    std::string out;
    const server::IoResult read = server::readExact(fds_[0], sent.size(), -1, out, 10000);
    writer.join();
    EXPECT_EQ(wrote, server::IoResult::Ok);
    ASSERT_EQ(read, server::IoResult::Ok);
    EXPECT_EQ(out.size(), sent.size());
    EXPECT_TRUE(out == sent);
}

}  // namespace
