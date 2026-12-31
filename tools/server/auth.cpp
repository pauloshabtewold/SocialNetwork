#include "auth.h"

#include <utility>

namespace graphstore::server {

std::variant<std::string, std::string> loadTokenFile(const std::string&) {
    return std::variant<std::string, std::string>(std::in_place_index<1>, "not implemented");
}

bool tokensEqual(std::string_view, std::string_view) { return false; }

}  // namespace graphstore::server
