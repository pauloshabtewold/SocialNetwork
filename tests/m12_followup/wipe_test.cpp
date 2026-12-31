#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <string>

#include "auth.h"

// wipeSecret (auth.h) zeroes every byte of a buffer and empties a string.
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

// The bytes of the string overload are zeroed by the raw-buffer overload,
// checked above; reading a std::string's buffer past its size after the
// clear would not be defined, so this checks only the emptying.
TEST(TokenWipe, StringIsEmptied) {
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
