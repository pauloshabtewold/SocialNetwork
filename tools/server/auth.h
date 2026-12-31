#ifndef GRAPHSTORE_TOOLS_SERVER_AUTH_H
#define GRAPHSTORE_TOOLS_SERVER_AUTH_H

// The pre-shared token of graphstore_server, graphstore_client and a
// follower. The token comes from a file only, never from argv, and no
// message names its bytes.

#include <cstddef>
#include <string>
#include <variant>

namespace graphstore::server {

// Failed auth attempts are not rate limited, so the token alone must resist
// online guessing: 16 random printable non-space bytes from the 94-character
// set give about 104 bits. 'auth <token>' is one request frame, and 1024
// keeps it far below kMaxRequestBytes; a longer first line is more likely a
// wrong file, such as a pasted PEM block, than a token.
inline constexpr std::size_t kMinTokenBytes = 16;
inline constexpr std::size_t kMaxTokenBytes = 1024;

// post: the first line of path, opened without following a final symlink,
//       when path is a regular file with no permission bit for group or
//       others ((mode & 077) == 0, as ssh demands of a private key) and the
//       line holds kMinTokenBytes to kMaxTokenBytes printable non-space ASCII
//       bytes; otherwise one line naming path and the rule it breaks, never
//       any byte of the file
std::variant<std::string, std::string> loadTokenFile(const std::string& path);

// An early-exit compare would leak how long a matching prefix is through
// its timing; this one runs a fixed count set by the secret's length, which
// is fixed per deployment, and a volatile accumulator keeps the optimizer
// from shortening it.
// post: whether given equals expected, after one pass over expected.size()
//       bytes whatever given holds
bool tokensEqual(const std::string& given, const std::string& expected);

// Every copy of a token the programs make while loading, sending or
// checking it (the loader's read buffer, the client's auth line and its
// encoded frame, the server's auth request payload and its split words, the
// follower's per-connection copy) goes through wipeSecret once it is used.
// Not wiped: the one loaded token each program keeps in its options for the
// whole process lifetime, buffers inside the TLS library and the kernel,
// and the storage a std::string frees when it grows, which no caller can
// reach.
// post: size bytes at data set to 0 through volatile writes, which the
//       compiler may not drop as dead stores
void wipeSecret(char* data, std::size_t size) noexcept;

// post: every byte of text overwritten as above, then text emptied
void wipeSecret(std::string& text) noexcept;

}  // namespace graphstore::server

#endif
