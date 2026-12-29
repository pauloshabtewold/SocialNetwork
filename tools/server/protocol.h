#ifndef GRAPHSTORE_TOOLS_SERVER_PROTOCOL_H
#define GRAPHSTORE_TOOLS_SERVER_PROTOCOL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace graphstore::server {

inline constexpr std::array<char, 4> kMagic = {'G', 'S', 'P', '1'};
inline constexpr std::size_t kMaxRequestBytes = 65536;
inline constexpr std::size_t kMaxResponseBytes = 268435456;
inline constexpr int kExitBusy = 5;
inline constexpr int kExitProtocol = 6;

struct Response {
    int code = 0;
    std::string out;
    std::string err;
};

std::string encodeRequest(const std::string& line);

std::string encodeResponse(const Response& response);

std::optional<Response> decodeResponse(const std::string& payload);

enum class IoResult { Ok, Closed, Woken, Error, TooLarge };

IoResult sendAll(int fd, const std::string& bytes);

IoResult readExact(int fd, std::size_t n, int wakeFd, std::string& bytes);

IoResult readFrame(int fd, std::size_t maxBytes, int wakeFd, std::string& payload);

void configureSocket(int fd);

}  // namespace graphstore::server

#endif
