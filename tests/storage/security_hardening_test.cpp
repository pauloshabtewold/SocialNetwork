#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "storage/disk_manager.h"
#include "storage/page.h"
#include "storage/slotted_page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::DiskManager;
using graphstore::storage::getU16;
using graphstore::storage::initPage;
using graphstore::storage::kFreeSpaceEndOffset;
using graphstore::storage::kMetaFriendCountOffset;
using graphstore::storage::kMetaMagicOffset;
using graphstore::storage::kMetaPageSizeOffset;
using graphstore::storage::kMetaUserCountOffset;
using graphstore::storage::kMetaVersionOffset;
using graphstore::storage::kPageSize;
using graphstore::storage::kSlotArrayOffset;
using graphstore::storage::kSlotCountOffset;
using graphstore::storage::kSlotSize;
using graphstore::storage::kStoreFormatVersion;
using graphstore::storage::kStoreMagic;
using graphstore::storage::kUserRecordFixedBytes;
using graphstore::storage::loadUsers;
using graphstore::storage::PageId;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::putU16;
using graphstore::storage::putU32;
using graphstore::storage::putU64;
using graphstore::storage::saveUsers;
using graphstore::storage::sealChecksum;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::test::TempDir;

using PageBuffer = std::array<std::byte, kPageSize>;

constexpr std::size_t kDefaultCache = 64 * 4096;
constexpr auto kFifoWait = std::chrono::seconds(5);

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.rfind(prefix, 0) == 0;
}

std::vector<char> fileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Two users on one UserRecords page: slot 0 holds Ada at [4059,4096), slot 1
// holds Bram at [4020,4059), and the free-space end is 4020.
std::vector<UserRow> twoRows() {
    return {{0, "Ada Quill", 1990, 90210, {}}, {1, "Bram Ostler", 1985, 10001, {}}};
}

std::uint16_t slotOffset(const PageBuffer& page, std::uint16_t slot) {
    return getU16(page, kSlotArrayOffset + kSlotSize * slot);
}

std::uint16_t slotLength(const PageBuffer& page, std::uint16_t slot) {
    return getU16(page, kSlotArrayOffset + kSlotSize * slot + 2);
}

// Reads page id of path, applies edit, reseals the checksum and writes it back.
void rewritePage(const std::string& path, PageId id, const std::function<void(PageBuffer&)>& edit) {
    auto opened = DiskManager::openReadWrite(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    DiskManager disk = std::move(opened).value();
    PageBuffer page{};
    const Status read = disk.readPage(id, PageSpan(page));
    ASSERT_TRUE(read.ok()) << read.message();
    edit(page);
    sealChecksum(PageSpan(page));
    const Status written = disk.writePage(id, PageSpan(page));
    ASSERT_TRUE(written.ok()) << written.message();
    const Status synced = disk.sync();
    ASSERT_TRUE(synced.ok()) << synced.message();
}

void saveTwoRows(const std::string& path) {
    const Status saved = saveUsers(path, twoRows(), kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    auto opened = DiskManager::openReadOnly(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    ASSERT_EQ(opened.value().pageCount(), 2u) << "expected meta and one user page";
}

void expectPageCorruption(const std::string& path, PageId id) {
    auto loaded = loadUsers(path, kDefaultCache);
    ASSERT_FALSE(loaded.ok()) << "loadUsers returned " << loaded.value().size() << " rows";
    EXPECT_EQ(loaded.status().code(), StatusCode::Corruption) << loaded.status().message();
    EXPECT_TRUE(startsWith(loaded.status().message(), path + ": page " + std::to_string(id) + ": "))
        << loaded.status().message();
}

// The review's proof-of-concept shape: a valid meta page claiming
// pages * slots users, then pages UserRecords pages whose slots all point at
// one record that fills the record area. Every page passes its checksum.
void writeOverlappingSlotStore(const std::string& path, PageId pages, std::uint16_t slots) {
    auto created = DiskManager::create(path);
    ASSERT_TRUE(created.ok()) << created.status().message();
    DiskManager disk = std::move(created).value();
    PageBuffer page{};
    const PageSpan span(page);

    ASSERT_EQ(disk.allocatePage(), 0u);
    initPage(span, 0, PageType::Meta);
    for (std::size_t i = 0; i < kStoreMagic.size(); ++i) {
        page[kMetaMagicOffset + i] = static_cast<std::byte>(kStoreMagic[i]);
    }
    putU32(span, kMetaVersionOffset, kStoreFormatVersion);
    putU32(span, kMetaPageSizeOffset, static_cast<std::uint32_t>(kPageSize));
    putU64(span, kMetaUserCountOffset, static_cast<std::uint64_t>(pages) * slots);
    putU64(span, kMetaFriendCountOffset, 0);
    Status status = disk.writePage(0, span);
    ASSERT_TRUE(status.ok()) << status.message();

    const std::size_t arrayEnd = kSlotArrayOffset + kSlotSize * slots;
    const std::size_t length = kPageSize - arrayEnd;
    for (PageId id = 1; id <= pages; ++id) {
        ASSERT_EQ(disk.allocatePage(), id);
        page.fill(std::byte{0});
        initPage(span, id, PageType::UserRecords);
        putU16(span, kSlotCountOffset, slots);
        putU16(span, kFreeSpaceEndOffset, static_cast<std::uint16_t>(arrayEnd));
        for (std::uint16_t s = 0; s < slots; ++s) {
            putU16(span, kSlotArrayOffset + kSlotSize * s, static_cast<std::uint16_t>(arrayEnd));
            putU16(span, kSlotArrayOffset + kSlotSize * s + 2,
                   static_cast<std::uint16_t>(length));
        }
        putU32(span, arrayEnd + 24, static_cast<std::uint32_t>(length - kUserRecordFixedBytes));
        status = disk.writePage(id, span);
        ASSERT_TRUE(status.ok()) << status.message();
    }
    status = disk.sync();
    ASSERT_TRUE(status.ok()) << status.message();
}

// Runs call on another thread. When it is still blocked after kFifoWait, a
// writer opens and closes the FIFO so a reader stuck in open(2) returns and
// the test can fail instead of hanging.
template <typename Call>
bool finishesWithoutBlocking(const std::string& fifo, Call call) {
    auto done = std::async(std::launch::async, std::move(call));
    if (done.wait_for(kFifoWait) == std::future_status::ready) {
        done.get();
        return true;
    }
    const int writer = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK);
    if (writer >= 0) {
        ::close(writer);
    }
    done.wait();
    return false;
}

TEST(SecurityHardening, duplicateSlotsAreCorruptionNamingThePage) {
    TempDir dir;
    const std::string path = (dir.path() / "duplicate.gsdb").string();
    saveTwoRows(path);
    rewritePage(path, 1, [](PageBuffer& page) {
        ASSERT_EQ(pageType(page), PageType::UserRecords);
        ASSERT_EQ(slotOffset(page, 0), 4059u);
        ASSERT_EQ(slotLength(page, 0), 37u);
        // Slot 1 now names exactly the bytes of slot 0; the free-space end
        // still lies below both records.
        PageSpan span(page);
        putU16(span, kSlotArrayOffset + kSlotSize, slotOffset(page, 0));
        putU16(span, kSlotArrayOffset + kSlotSize + 2, slotLength(page, 0));
    });

    expectPageCorruption(path, 1);
}

TEST(SecurityHardening, partlyOverlappingSlotsAreCorruptionNamingThePage) {
    TempDir dir;
    const std::string path = (dir.path() / "overlap.gsdb").string();
    saveTwoRows(path);
    rewritePage(path, 1, [](PageBuffer& page) {
        ASSERT_EQ(slotOffset(page, 1), 4020u);
        ASSERT_EQ(slotLength(page, 1), 39u);
        // Bram's record grows by one byte into Ada's first byte at 4059. The
        // name length field is patched to match so the record itself decodes.
        PageSpan span(page);
        putU16(span, kSlotArrayOffset + kSlotSize + 2, 40);
        putU32(span, 4020 + 24, 40 - kUserRecordFixedBytes);
    });

    expectPageCorruption(path, 1);
}

TEST(SecurityHardening, recordBelowFreeSpaceEndIsCorruptionNamingThePage) {
    TempDir dir;
    const std::string path = (dir.path() / "free-end.gsdb").string();
    saveTwoRows(path);
    rewritePage(path, 1, [](PageBuffer& page) {
        ASSERT_EQ(getU16(page, kFreeSpaceEndOffset), 4020u);
        // The free-space end moves up to slot 0's record, leaving slot 1's
        // record at 4020 inside the free space.
        putU16(PageSpan(page), kFreeSpaceEndOffset, 4059);
    });

    expectPageCorruption(path, 1);
}

TEST(SecurityHardening, reviewProofOfConceptIsCorruptionOnItsFirstPage) {
    TempDir dir;
    const std::string path = (dir.path() / "poc.gsdb").string();
    // 64 pages of 504 slots: 266,240 bytes that decoded into 32,256 rows
    // before slots were checked for overlap.
    writeOverlappingSlotStore(path, 64, 504);
    ASSERT_EQ(std::filesystem::file_size(path), 266240u);

    expectPageCorruption(path, 1);
}

TEST(SecurityHardening, userRecordsPastMetaCountStopDecodingOnThatPage) {
    TempDir dir;
    const std::string path = (dir.path() / "users-over.gsdb").string();
    saveTwoRows(path);
    rewritePage(path, 0, [](PageBuffer& page) {
        putU64(PageSpan(page), kMetaUserCountOffset, 1);
    });

    // Without a running check the overflow is only seen after every page, in a
    // message that names no page.
    expectPageCorruption(path, 1);
}

TEST(SecurityHardening, friendshipRecordsPastMetaCountStopDecodingOnThatPage) {
    TempDir dir;
    const std::string path = (dir.path() / "friends-over.gsdb").string();
    const std::vector<UserRow> rows = {{0, "Ada Quill", 1990, 90210, {1}},
                                       {1, "Bram Ostler", 1985, 10001, {0}}};
    const Status saved = saveUsers(path, rows, kDefaultCache);
    ASSERT_TRUE(saved.ok()) << saved.message();
    rewritePage(path, 0, [](PageBuffer& page) {
        putU64(PageSpan(page), kMetaFriendCountOffset, 1);
    });

    expectPageCorruption(path, 2);
}

TEST(SecurityHardening, symlinkedStoreIsRefusedAndItsTargetIsUntouched) {
    TempDir dir;
    const std::string target = (dir.path() / "target.gsdb").string();
    const std::string link = (dir.path() / "link.gsdb").string();
    saveTwoRows(target);
    const std::vector<char> before = fileBytes(target);
    std::filesystem::create_symlink(target, link);

    auto readOnly = DiskManager::openReadOnly(link);
    EXPECT_FALSE(readOnly.ok()) << "openReadOnly followed the symlink";
    if (!readOnly.ok()) {
        EXPECT_EQ(readOnly.status().code(), StatusCode::IoError) << readOnly.status().message();
    }
    auto readWrite = DiskManager::openReadWrite(link);
    EXPECT_FALSE(readWrite.ok()) << "openReadWrite followed the symlink";

    auto loaded = loadUsers(link, kDefaultCache);
    EXPECT_FALSE(loaded.ok()) << "loadUsers followed the symlink";

    const Status saved = saveUsers(link, {{7, "Mallory", 2000, 1, {}}}, kDefaultCache);
    EXPECT_FALSE(saved.ok()) << "saveUsers followed the symlink";
    if (!saved.ok()) {
        EXPECT_EQ(saved.code(), StatusCode::IoError) << saved.message();
        EXPECT_TRUE(startsWith(saved.message(), link + ": ")) << saved.message();
    }
    EXPECT_EQ(fileBytes(target), before) << "the symlink target was rewritten";
}

TEST(SecurityHardening, fifoStoreIsIoErrorWithoutBlocking) {
    TempDir dir;
    const std::string fifo = (dir.path() / "pipe.gsdb").string();
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);

    Status opened = Status::okStatus();
    const bool openReturned = finishesWithoutBlocking(fifo, [&] {
        auto result = DiskManager::openReadOnly(fifo);
        opened = result.status();
    });
    EXPECT_TRUE(openReturned) << "openReadOnly blocked on a FIFO";
    EXPECT_EQ(opened.code(), StatusCode::IoError) << opened.message();

    Status loaded = Status::okStatus();
    const bool loadReturned = finishesWithoutBlocking(fifo, [&] {
        auto result = loadUsers(fifo, kDefaultCache);
        loaded = result.status();
    });
    EXPECT_TRUE(loadReturned) << "loadUsers blocked on a FIFO";
    EXPECT_EQ(loaded.code(), StatusCode::IoError) << loaded.message();

    Status created = Status::okStatus();
    const bool createReturned = finishesWithoutBlocking(fifo, [&] {
        auto result = DiskManager::create(fifo);
        created = result.status();
    });
    EXPECT_TRUE(createReturned) << "create blocked on a FIFO";
    EXPECT_EQ(created.code(), StatusCode::IoError) << created.message();
}

}  // namespace
