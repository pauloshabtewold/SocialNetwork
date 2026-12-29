#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <random>
#include <string>

#include "protocol.h"

namespace {

using graphstore::server::decodeResponse;
using graphstore::server::encodeRequest;
using graphstore::server::encodeResponse;
using graphstore::server::Response;

// The u32 big-endian value of the 4 bytes of text at at.
std::uint32_t bigEndianAt(const std::string& text, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value = (value << 8) | static_cast<unsigned char>(text[at + i]);
    }
    return value;
}

// A string of 0 to maxLength bytes drawn over every byte value, so 0 and 255
// appear among them.
std::string randomBytes(std::mt19937_64& rng, std::size_t maxLength) {
    std::uniform_int_distribution<std::size_t> lengthOf(0, maxLength);
    std::uniform_int_distribution<int> byteOf(0, 255);
    std::string text(lengthOf(rng), '\0');
    for (char& c : text) {
        c = static_cast<char>(byteOf(rng));
    }
    return text;
}

// M-001-S2-gjiu normal: seeded random request lines and responses with codes
// 0 to 6 and empty or non-empty stdout and stderr encode then decode to equal
// values and every length prefix is big-endian.
TEST(ServerProtocol, M8FrameRoundTrip_M_001_S2_gjiu) {
    EXPECT_EQ(graphstore::server::kMaxRequestBytes, 65536u);
    EXPECT_EQ(graphstore::server::kMaxResponseBytes, 268435456u);
    EXPECT_EQ(graphstore::server::kExitBusy, 5);
    EXPECT_EQ(graphstore::server::kExitProtocol, 6);

    const std::string abc = encodeRequest("abc");
    ASSERT_EQ(abc.size(), 7u);
    EXPECT_EQ(abc, std::string("\x00\x00\x00\x03" "abc", 7));

    const std::string greeting = encodeResponse({0, "graphstore_server protocol=1\n", ""});
    EXPECT_EQ(greeting, std::string("\x00\x00\x00\x22\x00\x00\x00\x00\x1d", 9) +
                            "graphstore_server protocol=1\n");

    std::mt19937_64 rng(20261229);
    std::uniform_int_distribution<int> codeOf(0, 6);
    bool sawZero = false;
    bool saw255 = false;
    bool sawEmptyOut = false;
    bool sawEmptyErr = false;
    for (int round = 0; round < 500; ++round) {
        const std::string line = randomBytes(rng, 4096);
        const std::string request = encodeRequest(line);
        ASSERT_EQ(request.size(), line.size() + 4) << "round " << round;
        EXPECT_EQ(bigEndianAt(request, 0), line.size()) << "round " << round;
        EXPECT_EQ(request.substr(4), line) << "round " << round;

        Response response{codeOf(rng), randomBytes(rng, 4096), randomBytes(rng, 4096)};
        if (round % 50 == 0) {
            response.out.clear();
        }
        if (round % 50 == 25) {
            response.err.clear();
        }
        for (const std::string* text :
             std::initializer_list<const std::string*>{&line, &response.out, &response.err}) {
            sawZero = sawZero || text->find('\0') != std::string::npos;
            saw255 = saw255 || text->find('\xff') != std::string::npos;
        }
        sawEmptyOut = sawEmptyOut || response.out.empty();
        sawEmptyErr = sawEmptyErr || response.err.empty();

        const std::string frame = encodeResponse(response);
        const std::size_t payloadSize = 1 + 4 + response.out.size() + response.err.size();
        ASSERT_EQ(frame.size(), 4 + payloadSize) << "round " << round;
        EXPECT_EQ(bigEndianAt(frame, 0), payloadSize) << "round " << round;
        EXPECT_EQ(static_cast<unsigned char>(frame[4]), response.code) << "round " << round;
        EXPECT_EQ(bigEndianAt(frame, 5), response.out.size()) << "round " << round;

        const std::optional<Response> decoded = decodeResponse(frame.substr(4));
        ASSERT_TRUE(decoded.has_value()) << "round " << round;
        EXPECT_EQ(decoded->code, response.code) << "round " << round;
        EXPECT_EQ(decoded->out, response.out) << "round " << round;
        EXPECT_EQ(decoded->err, response.err) << "round " << round;
    }
    EXPECT_TRUE(sawZero);
    EXPECT_TRUE(saw255);
    EXPECT_TRUE(sawEmptyOut);
    EXPECT_TRUE(sawEmptyErr);

    // Under 5 bytes there is no room for the code and the out length.
    EXPECT_FALSE(decodeResponse(std::string("\x00\x00\x00\x00", 4)).has_value());
    // The out length 4 is beyond the 2 bytes that follow it.
    EXPECT_FALSE(decodeResponse(std::string("\x00\x00\x00\x00\x04" "ab", 7)).has_value());
    // The smallest payload: code 3, empty out and empty err.
    const std::optional<Response> smallest = decodeResponse(std::string("\x03\x00\x00\x00\x00", 5));
    ASSERT_TRUE(smallest.has_value());
    EXPECT_EQ(smallest->code, 3);
    EXPECT_EQ(smallest->out, "");
    EXPECT_EQ(smallest->err, "");
}

}  // namespace
