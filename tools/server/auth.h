#ifndef GRAPHSTORE_TOOLS_SERVER_AUTH_H
#define GRAPHSTORE_TOOLS_SERVER_AUTH_H

#include <string>
#include <string_view>
#include <variant>

namespace graphstore::server {

// post: index 0 holds the token in the file at path; index 1 holds an error
//       naming the file and the rule it breaks, never its content
std::variant<std::string, std::string> loadTokenFile(const std::string& path);

// post: whether given equals expected, in time that depends only on
//       expected.size()
bool tokensEqual(std::string_view given, std::string_view expected);

}  // namespace graphstore::server

#endif
