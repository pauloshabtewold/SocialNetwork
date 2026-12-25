#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "storage/durable_store.h"
#include "storage/page.h"
#include "storage/status.h"
#include "storage/user_store.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"
#include "durable_test_support.h"
#include "index_test_support.h"

namespace {

using graphstore::storage::ConstPageSpan;
using graphstore::storage::DurableOptions;
using graphstore::storage::DurableStore;
using graphstore::storage::kPageSize;
using graphstore::storage::LookupPath;
using graphstore::storage::Lsn;
using graphstore::storage::PageImage;
using graphstore::storage::PageType;
using graphstore::storage::pageType;
using graphstore::storage::Status;
using graphstore::storage::StatusCode;
using graphstore::storage::UserRow;
using graphstore::storage::walPathFor;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;
using graphstore::test::durable::Bytes;
using graphstore::test::durable::copyFile;
using graphstore::test::durable::Model;
using graphstore::test::durable::mustOpen;
using graphstore::test::durable::pageTypesInFileOrder;
using graphstore::test::durable::readBytes;
using graphstore::test::durable::readNormalized;
using graphstore::test::index::applyToModel;
using graphstore::test::index::applyToStore;
using graphstore::test::index::idxPathOf;
using graphstore::test::index::lookupsMatch;
using graphstore::test::index::nextOp;
using graphstore::test::index::Op;
using graphstore::test::index::verifyOk;

constexpr std::uint64_t kNoCheckpoint = 1000000;
// Bit 63 of a page id marks a page of the index file (page.h).
constexpr std::uint64_t kIndexBit = std::uint64_t{1} << 63;

std::vector<std::vector<PageImage>> loggedRecords(const std::string& walPath) {
    std::vector<std::vector<PageImage>> records;
    auto log = WriteAheadLog::open(walPath);
    if (!log.ok()) {
        ADD_FAILURE() << "WriteAheadLog::open(" << walPath << "): " << log.status().message();
        return records;
    }
    const Status replayed = log.value().replay([&](Lsn, std::span<const PageImage> images) {
        records.emplace_back(images.begin(), images.end());
        return Status::okStatus();
    });
    EXPECT_TRUE(replayed.ok()) << replayed.message();
    return records;
}

// Every record holds at most 8 data images and 16 index images, and the index
// meta page (index page 0) is among them, because each mutation rebinds it.
void expectRecordImageBounds(const std::vector<std::vector<PageImage>>& records) {
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::size_t dataImages = 0;
        std::size_t indexImages = 0;
        bool hasIndexMeta = false;
        for (const PageImage& image : records[i]) {
            if ((image.id & kIndexBit) != 0) {
                ++indexImages;
                if (image.id == kIndexBit &&
                    pageType(ConstPageSpan(image.bytes)) == PageType::IndexMeta) {
                    hasIndexMeta = true;
                }
            } else {
                ++dataImages;
            }
        }
        EXPECT_LE(dataImages, 8u) << "record " << i;
        EXPECT_LE(indexImages, 16u) << "record " << i;
        EXPECT_TRUE(hasIndexMeta) << "record " << i << " holds no image of index page 0";
    }
}

void expectDataFileOrder(const std::string& path) {
    const std::vector<PageType> types = pageTypesInFileOrder(path);
    ASSERT_GE(types.size(), 2u);
    EXPECT_EQ(types.front(), PageType::Meta);
    EXPECT_EQ(types.back(), PageType::FriendRecords);
    bool seenFriendPage = false;
    for (std::size_t id = 1; id < types.size(); ++id) {
        if (types[id] == PageType::FriendRecords) {
            seenFriendPage = true;
        } else {
            EXPECT_EQ(types[id], PageType::UserRecords) << "page " << id;
            EXPECT_FALSE(seenFriendPage) << "user page " << id << " after a friend page";
        }
    }
}

// M-002-S1-jjoa
TEST(IndexStore, M_002_S1_jjoa_bplx_seededMixesKeepIndexVerifiedAndLookupsEqualModel) {
    for (std::uint32_t seed = 0; seed < 50; ++seed) {
        std::mt19937 rng(seed + 4000);
        const std::size_t opCount = 20 + rng() % 21;
        TempDir dir;
        const std::string path = (dir.path() / "store.db").string();
        Model model;
        {
            auto store = mustOpen(path);
            ASSERT_NE(store, nullptr) << "seed " << seed;
            ASSERT_TRUE(verifyOk(*store)) << "seed " << seed << " fresh store";
            for (std::size_t i = 0; i < opCount; ++i) {
                const Op op = nextOp(rng, model);
                const Status status = applyToStore(*store, op);
                ASSERT_TRUE(status.ok()) << "seed " << seed << " op " << i << ": "
                                         << status.message();
                applyToModel(model, op);
                ASSERT_TRUE(verifyOk(*store)) << "seed " << seed << " op " << i;
                ASSERT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, false))
                    << "seed " << seed << " op " << i;
            }
            const Status closed = store->close();
            ASSERT_TRUE(closed.ok()) << "seed " << seed << ": " << closed.message();
        }
        auto reopened = mustOpen(path);
        ASSERT_NE(reopened, nullptr) << "seed " << seed;
        ASSERT_TRUE(verifyOk(*reopened)) << "seed " << seed << " after reopen";
        EXPECT_EQ(readNormalized(*reopened), model.rows()) << "seed " << seed;
        ASSERT_TRUE(lookupsMatch(*reopened, model.rows(), LookupPath::Index, true))
            << "seed " << seed << " after reopen";
    }
}

// M-002-S5-jjoa
TEST(IndexStore, M_002_S5_jjoa_bplx_relocationAndSwapMoveKeepIndexAndRecordBounds) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);

    Model model;
    std::size_t mutations = 0;
    auto check = [&](const char* step) {
        ++mutations;
        EXPECT_TRUE(verifyOk(*store)) << step;
        EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, true)) << step;
    };
    // A 1000-byte name makes a 1028-byte user record: three fill a user page
    // and the fourth needs a new one, which takes the first friend page's place.
    auto addUser = [&](std::uint64_t id) {
        const UserRow row{id, std::string(1000, static_cast<char>('a' + id)), 1980 + id,
                          90000 + id, {}};
        const Status added = store->addUser(row);
        ASSERT_TRUE(added.ok()) << "addUser " << id << ": " << added.message();
        model.addUser(row);
        check(("addUser " + std::to_string(id)).c_str());
    };
    auto addFriendship = [&](std::uint64_t a, std::uint64_t b) {
        const Status added = store->addFriendship(a, b);
        ASSERT_TRUE(added.ok()) << "addFriendship " << a << "-" << b << ": " << added.message();
        model.addFriendship(a, b);
        check(("addFriendship " + std::to_string(a) + "-" + std::to_string(b)).c_str());
    };
    addUser(0);
    addUser(1);
    addFriendship(0, 1);
    addUser(2);
    const std::uint64_t recordsBefore = store->logRecordCount();
    addUser(3);
    EXPECT_EQ(store->logRecordCount(), recordsBefore + 1);
    addFriendship(0, 2);
    addFriendship(1, 3);
    addFriendship(2, 3);
    // (0, 1) and (1, 0) are the first records of the friend page, so the last
    // records move into their slots.
    const Status removed = store->removeFriendship(0, 1);
    ASSERT_TRUE(removed.ok()) << removed.message();
    model.removeFriendship(0, 1);
    check("removeFriendship 0-1");

    const std::string walCopy = (dir.path() / "copy.wal").string();
    copyFile(walPathFor(path), walCopy);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();

    const auto records = loggedRecords(walCopy);
    EXPECT_EQ(records.size(), mutations);
    expectRecordImageBounds(records);
    expectDataFileOrder(path);

    auto reopened = mustOpen(path);
    ASSERT_NE(reopened, nullptr);
    EXPECT_TRUE(verifyOk(*reopened));
    EXPECT_TRUE(lookupsMatch(*reopened, model.rows(), LookupPath::Index, true));
}

// M-002-S5-jjoa: a store large enough to split index leaves keeps every
// record within the image bounds.
TEST(IndexStore, M_002_S5_jjoa_bplx_leafSplitsStayWithinRecordImageBounds) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);

    std::mt19937 rng(515);
    Model model;
    std::size_t mutations = 0;
    for (std::uint64_t id = 0; id < 60; ++id) {
        const UserRow row{id, "member " + std::to_string(id), 1960 + id, 40000 + id, {}};
        ASSERT_TRUE(store->addUser(row).ok()) << "addUser " << id;
        model.addUser(row);
        ++mutations;
    }
    // 400 friendships are 800 friendship keys, more than three friends leaves hold.
    std::size_t added = 0;
    while (added < 400) {
        const std::uint64_t a = rng() % 60;
        const std::uint64_t b = rng() % 60;
        if (a == b || model.hasFriendship(a, b)) {
            continue;
        }
        const Status status = store->addFriendship(a, b);
        ASSERT_TRUE(status.ok()) << "addFriendship " << a << "-" << b << ": " << status.message();
        model.addFriendship(a, b);
        ++mutations;
        ++added;
    }
    for (int i = 0; i < 50; ++i) {
        const auto pairs = model.friendships();
        const auto [a, b] = pairs[rng() % pairs.size()];
        const Status status = store->removeFriendship(a, b);
        ASSERT_TRUE(status.ok()) << "removeFriendship " << a << "-" << b << ": "
                                 << status.message();
        model.removeFriendship(a, b);
        ++mutations;
    }
    EXPECT_TRUE(verifyOk(*store));
    EXPECT_TRUE(lookupsMatch(*store, model.rows(), LookupPath::Index, true));

    const std::string walCopy = (dir.path() / "copy.wal").string();
    copyFile(walPathFor(path), walCopy);
    const Status closed = store->close();
    ASSERT_TRUE(closed.ok()) << closed.message();
    store.reset();

    const auto records = loggedRecords(walCopy);
    EXPECT_EQ(records.size(), mutations);
    expectRecordImageBounds(records);
    expectDataFileOrder(path);
}

// M-002-S11-jjoa
TEST(IndexStore, M_002_S11_jjoa_bplx_fullFriendshipsRootAtHeightCapRefusesBeforeWriting) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();
    const std::string idx = idxPathOf(path);
    DurableOptions options;
    options.checkpointRecords = kNoCheckpoint;
    options.indexMaxHeight = 1;
    auto store = mustOpen(path, options);
    ASSERT_NE(store, nullptr);

    for (std::uint64_t id = 0; id < 20; ++id) {
        const Status added = store->addUser({id, "member " + std::to_string(id), 1990, 30000, {}});
        ASSERT_TRUE(added.ok()) << "addUser " << id << ": " << added.message();
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
    for (std::uint64_t a = 0; a < 20; ++a) {
        for (std::uint64_t b = a + 1; b < 20; ++b) {
            pairs.emplace_back(a, b);
        }
    }
    // A friendships leaf holds (4096 - 48) / 16 = 253 keys. 126 friendships
    // are 252 keys, which leaves 1 free entry for the 2 keys of the next one.
    for (std::size_t i = 0; i < 126; ++i) {
        const Status added = store->addFriendship(pairs[i].first, pairs[i].second);
        ASSERT_TRUE(added.ok()) << "friendship " << i << ": " << added.message();
    }
    ASSERT_TRUE(verifyOk(*store));

    const std::uint64_t walBytes = std::filesystem::file_size(walPathFor(path));
    const std::uint64_t logRecords = store->logRecordCount();
    const Bytes dataBytes = readBytes(path);
    const Bytes idxBytes = readBytes(idx);

    const auto [a, b] = pairs[126];
    const Status refused = store->addFriendship(a, b);
    EXPECT_EQ(refused.code(), StatusCode::InvalidArgument) << refused.message();
    EXPECT_NE(refused.message().find(idx), std::string::npos) << refused.message();
    EXPECT_NE(refused.message().find("the friendships index is full"), std::string::npos)
        << refused.message();

    EXPECT_EQ(std::filesystem::file_size(walPathFor(path)), walBytes);
    EXPECT_EQ(store->logRecordCount(), logRecords);
    EXPECT_EQ(readBytes(path), dataBytes);
    EXPECT_EQ(readBytes(idx), idxBytes);

    // The refusal changed nothing: the store still answers and verifies.
    auto present = store->isFriend(a, b);
    ASSERT_TRUE(present.ok()) << present.status().message();
    EXPECT_FALSE(present.value());
    EXPECT_TRUE(verifyOk(*store));
}

// M-002-S12-jjoa
TEST(IndexStore, M_002_S12_jjoa_bplx_indexCacheAndHeightBoundsAtOpen) {
    TempDir dir;
    const std::string path = (dir.path() / "store.db").string();

    auto expectRefused = [&](DurableOptions options, const char* bound, const char* what) {
        auto opened = DurableStore::open(path, options);
        ASSERT_FALSE(opened.ok()) << what;
        EXPECT_EQ(opened.status().code(), StatusCode::InvalidArgument)
            << what << ": " << opened.status().message();
        EXPECT_NE(opened.status().message().find(bound), std::string::npos)
            << what << ": " << opened.status().message();
    };
    auto expectOpens = [&](DurableOptions options, const char* what) {
        auto opened = DurableStore::open(path, options);
        ASSERT_TRUE(opened.ok()) << what << ": " << opened.status().message();
        DurableStore& store = *opened.value();
        const std::uint64_t id = store.userCount();
        const Status added = store.addUser({id, "user " + std::to_string(id), 2000, 12345, {}});
        EXPECT_TRUE(added.ok()) << what << ": " << added.message();
        EXPECT_TRUE(verifyOk(store)) << what;
        EXPECT_TRUE(store.close().ok()) << what;
    };

    DurableOptions options;
    options.indexCacheBytes = 15 * kPageSize;
    expectRefused(options, "16", "indexCacheBytes 15 pages");
    options.indexCacheBytes = 16 * kPageSize - 1;
    expectRefused(options, "16", "indexCacheBytes one byte under 16 pages");
    options.indexCacheBytes = 16 * kPageSize;
    expectOpens(options, "indexCacheBytes 16 pages");

    options = {};
    options.indexMaxHeight = 0;
    expectRefused(options, "4", "indexMaxHeight 0");
    options.indexMaxHeight = 5;
    expectRefused(options, "4", "indexMaxHeight 5");
    options.indexMaxHeight = 1;
    expectOpens(options, "indexMaxHeight 1");
    options.indexMaxHeight = 4;
    expectOpens(options, "indexMaxHeight 4");

    options = {};
    options.cacheBytes = 8 * kPageSize;
    expectOpens(options, "cacheBytes 8 pages");
}

// FNV-1a 64 of a file's bytes.
std::uint64_t fnv1a(const Bytes& bytes) {
    std::uint64_t hash = 14695981039346656037ull;
    for (std::byte b : bytes) {
        hash ^= static_cast<std::uint64_t>(b);
        hash *= 1099511628211ull;
    }
    return hash;
}

// M-002-S14-jjoa: the locked storage suites run in this binary unchanged
// (ctest -R 'DurableStore|DurableCrash|DurableProperty|Recovery|DurableNetwork|
// StoreContents|AtomicSave|UserStore'); this test pins their bytes as committed
// at the start of milestone 4.
TEST(IndexStore, M_002_S14_jjoa_bplx_lockedStorageSuitesUnchanged) {
    struct Locked {
        const char* file;
        std::uint64_t hash;
    };
    const Locked locked[] = {
        {"durable_store_test.cpp", 16721897039741020524ull},
        {"durable_crash_test.cpp", 16763721496868529217ull},
        {"durable_property_test.cpp", 6814538788594518126ull},
        {"recovery_test.cpp", 3634729471498652170ull},
        {"durable_network_test.cpp", 4512290576329351469ull},
        {"store_contents_test.cpp", 15699472079018559291ull},
        {"atomic_save_test.cpp", 16590897208550962394ull},
        {"user_store_test.cpp", 9135762477857673575ull},
        {"durable_test_support.h", 18217012708693141347ull},
    };
    const std::filesystem::path dir =
        std::filesystem::path(GRAPHSTORE_TEST_DATA_DIR) / ".." / "storage";
    for (const Locked& entry : locked) {
        const std::filesystem::path file = dir / entry.file;
        ASSERT_TRUE(std::filesystem::exists(file)) << file;
        EXPECT_EQ(fnv1a(readBytes(file)), entry.hash) << entry.file << " changed";
    }
}

}  // namespace
