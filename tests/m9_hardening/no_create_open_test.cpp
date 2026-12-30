#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "commands.h"
#include "db/durable_network.h"
#include "storage/durable_store.h"
#include "storage/status.h"

namespace {

using graphstore::DurableNetwork;
using graphstore::storage::DurableOptions;
using graphstore::storage::StatusCode;

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m9_open_test_" + std::to_string(rng()));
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

// The names of the entries of dir, sorted.
std::vector<std::string> entries(const fs::path& dir) {
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void writeFile(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

DurableOptions noCreate() {
    DurableOptions options;
    options.createIfMissing = false;
    return options;
}

// M-001-S1-dpvz normal: DurableNetwork::open with createIfMissing false on a
// path with no store returns NotFound '<path>: no store at this path' and the
// directory is still empty afterwards, lock file included.
TEST(NoCreateOpen, MissingPathIsNotFound_M_001_S1_dpvz) {
    ScratchDir dir;
    const std::string path = (dir.path() / "store.gsdb").string();

    auto opened = DurableNetwork::open(path, noCreate());

    ASSERT_FALSE(opened.ok()) << "open with createIfMissing false made a store at " << path;
    EXPECT_EQ(opened.status().code(), StatusCode::NotFound)
        << graphstore::storage::codeName(opened.status().code()) << ": "
        << opened.status().message();
    EXPECT_EQ(opened.status().message(), path + ": no store at this path");
    EXPECT_EQ(entries(dir.path()), std::vector<std::string>{});
}

// M-001-S3-dpvz edge: a store that passed checkStoreForOpen and then lost its
// data file, .wal and .idx opens with createIfMissing false as NotFound;
// none of the three files is recreated, and a <path>.lock that existed
// before the call is left in place.
TEST(NoCreateOpen, RemovedAfterCheckNotRecreated_M_001_S3_dpvz) {
    ScratchDir dir;
    const fs::path data = dir.path() / "store.gsdb";
    const std::string path = data.string();
    const fs::path wal = path + ".wal";
    const fs::path idx = path + ".idx";
    const fs::path lock = path + ".lock";
    {
        auto created = DurableNetwork::open(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        std::unique_ptr<DurableNetwork> net = std::move(created).value();
        auto added = net->addUser("Ann Lee", 1990, 12345);
        ASSERT_TRUE(added.ok()) << added.status().message();
        const auto closed = net->close();
        ASSERT_TRUE(closed.ok()) << closed.message();
    }

    std::ostringstream err;
    EXPECT_EQ(graphstore::cli::checkStoreForOpen(path, err), 0) << err.str();
    EXPECT_EQ(err.str(), "");

    ASSERT_TRUE(fs::exists(data));
    if (!fs::exists(lock)) {
        writeFile(lock, "");
    }
    ASSERT_TRUE(fs::exists(lock));
    fs::remove(data);
    fs::remove(wal);
    fs::remove(idx);

    auto opened = DurableNetwork::open(path, noCreate());

    ASSERT_FALSE(opened.ok()) << "open with createIfMissing false recreated the store";
    EXPECT_EQ(opened.status().code(), StatusCode::NotFound)
        << graphstore::storage::codeName(opened.status().code()) << ": "
        << opened.status().message();
    EXPECT_EQ(opened.status().message(), path + ": no store at this path");
    EXPECT_FALSE(fs::exists(data)) << "data file recreated";
    EXPECT_FALSE(fs::exists(wal)) << ".wal recreated";
    EXPECT_FALSE(fs::exists(idx)) << ".idx recreated";
    EXPECT_TRUE(fs::exists(lock)) << "the lock file that existed before the open was removed";
    EXPECT_EQ(entries(dir.path()), std::vector<std::string>{"store.gsdb.lock"});
}

// M-001-S7-dpvz error: with the data file missing while <path>.wal holds
// records, open with createIfMissing false returns the same Corruption
// status (code and message) as open with createIfMissing true.
TEST(NoCreateOpen, MissingDataWithLogRecordsStaysCorruption_M_001_S7_dpvz) {
    ScratchDir dir;
    const fs::path data = dir.path() / "store.gsdb";
    const std::string path = data.string();
    const fs::path wal = path + ".wal";
    {
        auto created = DurableNetwork::open(path);
        ASSERT_TRUE(created.ok()) << created.status().message();
        std::unique_ptr<DurableNetwork> net = std::move(created).value();
        auto added = net->addUser("Bo Rand", 1985, 54321);
        ASSERT_TRUE(added.ok()) << added.status().message();
        // Dropped without close: the destructor writes nothing, so the
        // logged record stays in <path>.wal as a crash would leave it.
    }
    ASSERT_TRUE(fs::exists(wal));
    ASSERT_GT(fs::file_size(wal), 0u);
    fs::remove(data);

    // Every file left, so the second open starts from the same bytes.
    std::vector<std::pair<std::string, std::string>> saved;
    for (const std::string& name : entries(dir.path())) {
        saved.emplace_back(name, readFile(dir.path() / name));
    }
    const auto restore = [&] {
        for (const std::string& name : entries(dir.path())) {
            fs::remove(dir.path() / name);
        }
        for (const auto& [name, bytes] : saved) {
            writeFile(dir.path() / name, bytes);
        }
    };

    auto withoutCreate = DurableNetwork::open(path, noCreate());
    ASSERT_FALSE(withoutCreate.ok());
    const StatusCode codeWithout = withoutCreate.status().code();
    const std::string messageWithout = withoutCreate.status().message();

    restore();
    auto withCreate = DurableNetwork::open(path);
    ASSERT_FALSE(withCreate.ok());

    EXPECT_EQ(withCreate.status().code(), StatusCode::Corruption)
        << graphstore::storage::codeName(withCreate.status().code()) << ": "
        << withCreate.status().message();
    EXPECT_EQ(codeWithout, StatusCode::Corruption)
        << graphstore::storage::codeName(codeWithout) << ": " << messageWithout;
    EXPECT_EQ(messageWithout, withCreate.status().message());
}

}  // namespace
