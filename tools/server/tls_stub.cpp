#include "tls_stream.h"

// The build without TLS: every call refuses with kTlsNotBuilt, so the
// programs can report the missing option instead of failing to link.

namespace graphstore::server {

struct TlsContext {};

bool tlsBuilt() {
    return false;
}

std::variant<std::shared_ptr<TlsContext>, std::string> makeServerTls(const TlsConfig&) {
    return std::string(kTlsNotBuilt);
}

std::variant<std::shared_ptr<TlsContext>, std::string> makeClientTls(const TlsConfig&) {
    return std::string(kTlsNotBuilt);
}

std::variant<std::unique_ptr<Stream>, std::string> wrapServer(int, TlsContext&, int, int) {
    return std::string(kTlsNotBuilt);
}

std::variant<std::unique_ptr<Stream>, std::string> wrapClient(int, TlsContext&,
                                                              const std::string&, int, int) {
    return std::string(kTlsNotBuilt);
}

}  // namespace graphstore::server
