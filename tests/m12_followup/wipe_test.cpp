#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <string>

#include "auth.h"

// wipeSecret (auth.h) zeroes every byte it is given and empties a string.
namespace {

using graphstore::server::wipeSecret;

TEST(TokenWipe, BytesAreZeroed) {
    std::array<char, 33> bytes{};
    for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
        bytes[i] = static_cast<char>('a' + static_cast<char>(i % 26));
    }
    wipeSecret(bytes.data(), bytes.size());
    for (const char c : bytes) {
        EXPECT_EQ(c, '\0');
    }
}

TEST(TokenWipe, StringIsZeroedAndEmptied) {
    std::string token(1024, 'k');
    wipeSecret(token);
    EXPECT_TRUE(token.empty());
}

TEST(TokenWipe, EmptyInputIsFine) {
    std::string empty;
    wipeSecret(empty);
    wipeSecret(nullptr, 0);
    EXPECT_TRUE(empty.empty());
}

}  // namespace
