#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"

namespace {

using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::PageSpan;
using graphstore::storage::putU32;
using graphstore::storage::sealChecksum;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::writeBytes;

// Index meta page fields, from the layout in index_file.h.
constexpr std::size_t kMagicOffset = 32;
constexpr std::size_t kVersionOffset = 40;
constexpr std::size_t kPageSizeOffset = 44;

// post: a closed store at path with two users and one friendship, so
//       <path>.idx holds a checkpointed index meta on page 0
void writeStore(const std::string& path) {
    auto store = mustOpen(path);
    ASSERT_NE(store, nullptr);
    ASSERT_TRUE(store->addUser({0, "ada", 1990, 10001, {}}).ok());
    ASSERT_TRUE(store->addUser({1, "bo", 1991, 10002, {}}).ok());
    ASSERT_TRUE(store->addFriendship(0, 1).ok());
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
}

// post: index page 0 of idxPath has the u32 at offset set to value and a
//       valid CRC32, so only the meta field check can reject it
void resealMetaU32(const std::string& idxPath, std::size_t offset, std::uint32_t value) {
    Bytes bytes = readBytes(idxPath);
    ASSERT_GE(bytes.size(), kPageSize);
    const PageSpan page(bytes.data(), kPageSize);
    putU32(page, offset, value);
    sealChecksum(page);
    writeBytes(idxPath, bytes);
}

// post: the status DurableStore::open returns for the store at path
Status openStatus(const std::string& path) {
    auto opened = DurableStore::open(path);
    return opened.ok() ? Status::okStatus() : opened.status();
}

TEST(IndexMetaFormat, M_002_QR_lcm001_bplx_wrongMagicIsCorruption) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idxPath = path + ".idx";
    writeStore(path);
    // Little-endian 0x50415258 is "XRAP", so the magic reads "XRAPHIDX".
    resealMetaU32(idxPath, kMagicOffset, 0x50415258);

    const Status opened = openStatus(path);
    EXPECT_EQ(opened.code(), StatusCode::Corruption);
    EXPECT_EQ(opened.message(), idxPath + ": not a GraphStore index file");
}

TEST(IndexMetaFormat, M_002_QR_lcm001_bplx_otherVersionIsUnsupported) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idxPath = path + ".idx";
    writeStore(path);
    resealMetaU32(idxPath, kVersionOffset, 2);

    const Status opened = openStatus(path);
    EXPECT_EQ(opened.code(), StatusCode::UnsupportedFormat);
    EXPECT_EQ(opened.message(), idxPath + ": unsupported index format version 2");
}

TEST(IndexMetaFormat, M_002_QR_lcm001_bplx_otherPageSizeIsUnsupported) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idxPath = path + ".idx";
    writeStore(path);
    resealMetaU32(idxPath, kPageSizeOffset, static_cast<std::uint32_t>(2 * kPageSize));

    const Status opened = openStatus(path);
    EXPECT_EQ(opened.code(), StatusCode::UnsupportedFormat);
    EXPECT_EQ(opened.message(), idxPath + ": unsupported page size " +
                                    std::to_string(2 * kPageSize));
}

}  // namespace
