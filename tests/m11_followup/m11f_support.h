#ifndef GRAPHSTORE_TESTS_M11_FOLLOWUP_M11F_SUPPORT_H
#define GRAPHSTORE_TESTS_M11_FOLLOWUP_M11F_SUPPORT_H

#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

// Helpers shared by the M11 followup tests.
namespace graphstore::test::m11f {

namespace fs = std::filesystem;

// Unique directory under the system temp path, removed with its contents.
class ScratchDir {
public:
    ScratchDir() {
        std::random_device device;
        std::mt19937_64 rng((static_cast<std::uint64_t>(device()) << 32) ^ device());
        path_ = fs::temp_directory_path() / ("graphstore_m11f_" + std::to_string(rng()));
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

}  // namespace graphstore::test::m11f

#endif
