#include "protocol.h"

namespace graphstore::server {

std::string encodeRequest(const std::string&) { return {}; }

std::string encodeResponse(const Response&) { return {}; }

std::optional<Response> decodeResponse(const std::string&) { return std::nullopt; }

IoResult sendAll(int, const std::string&) { return IoResult::Error; }

IoResult readExact(int, std::size_t, int, std::string&) { return IoResult::Error; }

IoResult readFrame(int, std::size_t, int, std::string&) { return IoResult::Error; }

void configureSocket(int) {}

}  // namespace graphstore::server
