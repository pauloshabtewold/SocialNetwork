#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "storage/page.h"
#include "storage/status.h"
#include "storage/wal.h"
#include "support/graph_fixture.h"

namespace {

using graphstore::storage::initPage;
using graphstore::storage::kPageSize;
using graphstore::storage::Lsn;
using graphstore::storage::PageId;
using graphstore::storage::PageImage;
using graphstore::storage::PageSpan;
using graphstore::storage::PageType;
using graphstore::storage::sealChecksum;
using graphstore::storage::setPageLsn;
using graphstore::storage::Status;
using graphstore::storage::WriteAheadLog;
using graphstore::test::TempDir;

using Record = std::vector<PageImage>;

// A sealed page image of id with seeded body bytes and page LSN lsn.
PageImage makeImage(PageId id, Lsn lsn, std::mt19937& rng) {
    PageImage image{id, {}};
    PageSpan span(image.bytes);
    initPage(span, id, PageType::UserRecords);
    for (std::size_t i = 32; i < kPageSize; ++i) {
        image.bytes[i] = static_cast<std::byte>(rng() & 0xFF);
    }
    setPageLsn(span, lsn);
    sealChecksum(span);
    return image;
}

Record makeRecord(Lsn lsn, std::mt19937& rng) {
    return Record{makeImage(rng() % 10000, lsn, rng)};
}

// M-001-S4-dsru
TEST(WalConcurrency, M_001_S4_dsru_oneAppenderThreeFlushersKeepDurableLsnOrdered) {
    TempDir dir;
    const std::string path = (dir.path() / "concurrent.wal").string();
    const Status fresh = WriteAheadLog::writeFresh(path, 1);
    ASSERT_TRUE(fresh.ok()) << fresh.message();

    constexpr std::size_t kRecords = 400;
    constexpr int kFlushers = 3;
    constexpr int kMaxFlusherRounds = 200000;
    {
        auto opened = WriteAheadLog::open(path);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        WriteAheadLog log = std::move(opened).value();

        std::atomic<bool> appenderDone{false};
        std::atomic<int> appendFailures{0};
        std::atomic<int> durableNotBelowNext{0};
        std::atomic<int> durableDecreased{0};
        std::atomic<int> flushFailures{0};
        std::atomic<int> flushBelowTarget{0};
        std::atomic<int> okFlushes{0};

        std::thread appender([&] {
            std::mt19937 rng(20261225u);
            for (std::size_t i = 0; i < kRecords; ++i) {
                const Record record = makeRecord(1 + i, rng);
                auto lsn = log.append(record);
                if (!lsn.ok() || lsn.value() != 1 + i) {
                    appendFailures.fetch_add(1);
                }
            }
            appenderDone.store(true);
        });

        std::vector<std::thread> flushers;
        for (int f = 0; f < kFlushers; ++f) {
            flushers.emplace_back([&] {
                Lsn lastSeen = 0;
                auto observe = [&] {
                    const Lsn durable = log.durableLsn();
                    const Lsn next = log.nextLsn();
                    if (durable >= next) {
                        durableNotBelowNext.fetch_add(1);
                    }
                    if (durable < lastSeen) {
                        durableDecreased.fetch_add(1);
                    }
                    lastSeen = durable;
                };
                for (int round = 0; round < kMaxFlusherRounds && !appenderDone.load();
                     ++round) {
                    observe();
                    const Lsn next = log.nextLsn();
                    if (next <= 1) {
                        continue;
                    }
                    const Lsn target = next - 1;
                    const Status flushed = log.flushTo(target);
                    if (!flushed.ok()) {
                        flushFailures.fetch_add(1);
                        continue;
                    }
                    okFlushes.fetch_add(1);
                    if (log.durableLsn() < target) {
                        flushBelowTarget.fetch_add(1);
                    }
                    observe();
                }
            });
        }
        appender.join();
        for (std::thread& t : flushers) {
            t.join();
        }

        EXPECT_EQ(appendFailures.load(), 0);
        EXPECT_EQ(durableNotBelowNext.load(), 0);
        EXPECT_EQ(durableDecreased.load(), 0);
        EXPECT_EQ(flushFailures.load(), 0);
        EXPECT_EQ(flushBelowTarget.load(), 0);
        EXPECT_GT(okFlushes.load(), 0);

        const Status last = log.flushTo(kRecords);
        ASSERT_TRUE(last.ok()) << last.message();
        EXPECT_EQ(log.durableLsn(), 400u);
        EXPECT_EQ(log.nextLsn(), 401u);
    }

    auto reopened = WriteAheadLog::open(path);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    EXPECT_EQ(reopened.value().recordCount(), 400u);
}

// M-001-S4-dsru (M-001-AC9): a record appended by the before-sync hook, after
// flushTo read its target, is not reported durable by that flushTo.
TEST(WalConcurrency, M_001_S4_dsru_recordAppendedBeforeSyncIsNotReportedDurable) {
    TempDir dir;
    const std::string path = (dir.path() / "seam.wal").string();
    const Status fresh = WriteAheadLog::writeFresh(path, 1);
    ASSERT_TRUE(fresh.ok()) << fresh.message();
    auto opened = WriteAheadLog::open(path);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    WriteAheadLog log = std::move(opened).value();

    std::mt19937 rng(9u);
    for (Lsn lsn = 1; lsn <= 3; ++lsn) {
        auto appended = log.append(makeRecord(lsn, rng));
        ASSERT_TRUE(appended.ok()) << appended.status().message();
    }
    const Lsn target = log.nextLsn() - 1;
    ASSERT_EQ(target, 3u);

    int hookRuns = 0;
    Lsn appended = 0;
    const Record extra = makeRecord(4, rng);
    log.setBeforeSyncHook([&] {
        if (hookRuns++ != 0) {
            return;
        }
        auto lsn = log.append(extra);
        EXPECT_TRUE(lsn.ok()) << lsn.status().message();
        if (lsn.ok()) {
            appended = lsn.value();
        }
    });

    const Status flushed = log.flushTo(target);
    ASSERT_TRUE(flushed.ok()) << flushed.message();
    ASSERT_EQ(hookRuns, 1);
    ASSERT_EQ(appended, 4u);
    EXPECT_EQ(log.durableLsn(), 3u);
    EXPECT_LT(log.durableLsn(), appended);

    log.setBeforeSyncHook({});
    const Status second = log.flushTo(appended);
    ASSERT_TRUE(second.ok()) << second.message();
    EXPECT_EQ(hookRuns, 1);
    EXPECT_EQ(log.durableLsn(), 4u);
}

}  // namespace
