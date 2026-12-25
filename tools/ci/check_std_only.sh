#!/bin/sh
# Fails when a .h or .cpp file under the given directories (default: src)
# includes anything outside the C++20 standard library, the POSIX headers the
# storage engine needs, and the project itself. The engine must build with the
# standard library and the operating system only.
#
# Usage: sh tools/ci/check_std_only.sh [dir ...]
# Exit 0 when every include is allowed, 1 otherwise (each offender is printed
# as file:line: text).

set -u

STD_HEADERS="algorithm any array atomic barrier bit bitset cassert cctype cerrno
cfenv cfloat charconv chrono cinttypes climits clocale cmath codecvt compare
complex concepts condition_variable coroutine csetjmp csignal cstdarg cstddef
cstdint cstdio cstdlib cstring ctime cuchar cwchar cwctype deque exception
execution filesystem format forward_list fstream functional future
initializer_list iomanip ios iosfwd iostream istream iterator latch limits list
locale map memory memory_resource mutex new numbers numeric optional ostream
queue random ranges ratio regex scoped_allocator semaphore set shared_mutex
source_location span sstream stack stdexcept stop_token streambuf string
string_view syncstream system_error thread tuple type_traits typeindex typeinfo
unordered_map unordered_set utility valarray variant vector version"

# open/pread/pwrite/fsync, fcntl F_FULLFSYNC and flock for the storage engine.
OS_HEADERS="fcntl.h unistd.h sys/stat.h sys/types.h sys/file.h errno.h"

is_allowed_header() {
  for allowed in $STD_HEADERS $OS_HEADERS; do
    if [ "$allowed" = "$1" ]; then
      return 0
    fi
  done
  return 1
}

# Succeeds when $1 is an existing file whose physical path lies under the
# physical root directory $2. A ".." that leaves the root, or an absolute path,
# resolves outside it and fails.
is_inside_root() {
  [ -f "$1" ] || return 1
  candidate_dir=$(cd "$(dirname "$1")" 2>/dev/null && pwd -P) || return 1
  case "$candidate_dir/" in
    "$2"/*) return 0 ;;
  esac
  return 1
}

# Prints file:line: text for every include in $1 that is not allowed. A quoted
# include passes only when it names a file next to the including file or under
# the checked root $2 and that file resolves inside $2, so a quoted third-party
# header cannot slip through, not even by climbing out of the root with "..".
check_file() {
  file=$1
  root=$2
  root_abs=$(cd "$root" && pwd -P)
  dir=$(dirname "$file")
  grep -n '^[[:space:]]*#[[:space:]]*include' "$file" | while IFS= read -r hit; do
    line_no=${hit%%:*}
    text=${hit#*:}
    angle=$(printf '%s\n' "$text" | sed -n 's/^[^<"]*<\([^>]*\)>.*/\1/p')
    quoted=$(printf '%s\n' "$text" | sed -n 's/^[^<"]*"\([^"]*\)".*/\1/p')
    if [ -n "$angle" ] && is_allowed_header "$angle"; then
      continue
    fi
    if [ -n "$quoted" ] && { is_inside_root "$dir/$quoted" "$root_abs" || is_inside_root "$root/$quoted" "$root_abs"; }; then
      continue
    fi
    echo "$file:$line_no: $text"
  done
}

if [ "$#" -eq 0 ]; then
  set -- src
fi

hits=""
for root in "$@"; do
  if [ ! -d "$root" ]; then
    echo "check_std_only: not a directory: $root" >&2
    exit 1
  fi
  root_hits=$(find "$root" -type f \( -name '*.h' -o -name '*.cpp' \) | sort | while IFS= read -r file; do
    check_file "$file" "$root"
  done)
  if [ -n "$root_hits" ]; then
    hits="$hits$root_hits
"
  fi
done

if [ -n "$hits" ]; then
  printf '%s' "$hits"
  echo "check_std_only: includes outside the C++ standard library, the OS allow-list and the project" >&2
  exit 1
fi
exit 0
