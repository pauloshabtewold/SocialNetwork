#!/bin/sh
# The milestone 12 checks on real programs: the plaintext token refusal, and
# a TLS graphstore_server with a token against graphstore_client with no
# token, the wrong token, the right token, a CA that did not sign the server
# and no TLS at all; then a scan of every captured output for the tokens.
#
# Usage: sh tools/server/m12_check.sh <build-dir> <workdir>
#   <build-dir>  a build tree configured with -DGRAPHSTORE_TLS=ON holding
#                tools/cli/graphstore, tools/server/graphstore_server and
#                graphstore_client and tests/m12_auth/graphstore_make_test_certs
#   <workdir>    <workdir>/m12 is created fresh; it must not exist yet
# Give both as relative paths: they are printed as given, and the raw file
# must hold no absolute path. Prints 'args <build-dir> <workdir>',
# 'info build_type=<type>' and 'info tls=on', one
# 'check <name> <key>=<value>... PASS|FAIL' line per check and
# 'SUMMARY checks=8 pass=<p> fail=<f>'. It never prints a token, key or
# certificate, and removes the token, key and certificate files on exit. Exit
# 0 when every check passed, 1 when one failed, 2 on a usage error.

set -u

me=m12_check.sh
if [ "$#" -ne 2 ]; then
  echo "usage: $me <build-dir> <workdir>" >&2
  exit 2
fi
build=$1
workdir=$2
cache=$build/CMakeCache.txt
if ! grep -q '^GRAPHSTORE_TLS:BOOL=ON$' "$cache" 2> /dev/null; then
  echo "$me: $build was not configured with -DGRAPHSTORE_TLS=ON" >&2
  exit 2
fi
w=$workdir/m12
if [ -e "$w" ]; then
  echo "$me: $w exists; it is created fresh" >&2
  exit 2
fi
mkdir -p -- "$w" || exit 2

G=$build/tools/cli/graphstore
SV=$build/tools/server/graphstore_server
CL=$build/tools/server/graphstore_client
CERTS=$build/tests/m12_auth/graphstore_make_test_certs
users=$(dirname -- "$0")/../../tests/data/small_users.txt

server=
cleanup() {
  [ -n "$server" ] && kill "$server" 2> /dev/null && wait "$server" 2> /dev/null
  rm -f -- "$w/token" "$w/other-token" "$w/server.key" "$w/server.pem" "$w/ca.pem" \
    "$w/other-ca.pem"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

echo "args $*"
echo "info build_type=$(sed -n 's/^CMAKE_BUILD_TYPE:STRING=//p' "$cache")"
echo "info tls=on"

(
  umask 077
  od -An -tx1 -N16 /dev/urandom | tr -d ' \n' > "$w/token"
  od -An -tx1 -N16 /dev/urandom | tr -d ' \n' > "$w/other-token"
) || exit 1
"$CERTS" "$w" || exit 1
"$G" load "$w/store.gsdb" "$users" > "$w/load.out" 2> "$w/load.err" || exit 1

pass=0
fail=0
# post: 'check <name> <fields> PASS' when $3 is 0, else FAIL, counted
report() {
  if [ "$3" -eq 0 ]; then
    echo "check $1 $2 PASS"
    pass=$((pass + 1))
  else
    echo "check $1 $2 FAIL"
    fail=$((fail + 1))
  fi
}

# post: rc holds the client's exit code for the named run $1 and the
#       remaining arguments, with its output in $w/$1.out and $w/$1.err
client() {
  name=$1
  shift
  "$CL" "$@" > "$w/$name.out" 2> "$w/$name.err"
  rc=$?
}

# post: yes when the stderr of run $1 holds 'auth: refused', else no
refused_line() {
  if grep -q 'auth: refused' "$w/$1.err"; then echo yes; else echo no; fi
}

# post: yes when the stderr of run $1 holds 'the server needs a token' and not
#       'auth: refused' (the client stopped before sending a request), else no
needs_token_line() {
  if grep -q 'the server needs a token' "$w/$1.err" && ! grep -q 'auth: refused' "$w/$1.err"; then
    echo yes
  else
    echo no
  fi
}

"$SV" "$w/store.gsdb" --token-file "$w/token" > "$w/plain-server.out" 2> "$w/plain-server.err"
sexit=$?
client plain-client --port 1 --token-file "$w/token" stats
bound=no
grep -q '^listening' "$w/plain-server.out" && bound=yes
[ "$sexit" -eq 2 ] && [ "$rc" -eq 2 ] && [ "$bound" = no ]
report plaintext_refused "server_exit=$sexit client_exit=$rc bound=$bound" $?

"$SV" "$w/store.gsdb" --token-file "$w/token" --tls-cert "$w/server.pem" \
  --tls-key "$w/server.key" > "$w/server.out" 2> "$w/server.err" &
server=$!
port=
i=0
while [ "$i" -lt 600 ] && [ -z "$port" ]; do
  port=$(sed -n 's/^listening host=[0-9.]* port=\([0-9][0-9]*\) .*/\1/p' "$w/server.out")
  [ -n "$port" ] && break
  kill -0 "$server" 2> /dev/null || break
  sleep 0.1
  i=$((i + 1))
done
if [ -z "$port" ]; then
  echo "$me: the TLS server printed no listening line" >&2
  exit 1
fi

client no-auth --port "$port" --tls-ca "$w/ca.pem" stats
line=$(needs_token_line no-auth)
[ "$rc" -ne 0 ] && [ "$line" = yes ]
report no_auth_first "client_exit=$rc needs_token_line=$line" $?

client wrong-token --port "$port" --tls-ca "$w/ca.pem" --token-file "$w/other-token" stats
line=$(refused_line wrong-token)
[ "$rc" -ne 0 ] && [ "$line" = yes ]
report wrong_token "client_exit=$rc refused_line=$line" $?

client right-token --port "$port" --tls-ca "$w/ca.pem" --token-file "$w/token" stats
[ "$rc" -eq 0 ]
report right_token "stats_exit=$rc" $?

client add-user --port "$port" --tls-ca "$w/ca.pem" --token-file "$w/token" add-user Cy Moss 1970 11111
added=$rc
client query --port "$port" --tls-ca "$w/ca.pem" --token-file "$w/token" friends 0
[ "$added" -eq 0 ] && [ "$rc" -eq 0 ]
report tls_round_trip "add_user_exit=$added query_exit=$rc" $?

client bad-ca --port "$port" --tls-ca "$w/other-ca.pem" --token-file "$w/token" stats
[ "$rc" -eq 6 ]
report bad_ca "client_exit=$rc" $?

client plaintext-client --port "$port" stats
[ "$rc" -eq 6 ]
report plaintext_client_vs_tls "client_exit=$rc" $?

kill -TERM "$server"
wait "$server"
server=
files=0
matches=0
for f in "$w"/*.out "$w"/*.err; do
  files=$((files + 1))
  for t in "$w/token" "$w/other-token"; do
    if grep -qF -- "$(cat "$t")" "$f"; then
      matches=$((matches + 1))
    fi
  done
done
[ "$matches" -eq 0 ]
report token_not_logged "files=$files matches=$matches" $?

echo "SUMMARY checks=8 pass=$pass fail=$fail"
[ "$fail" -eq 0 ]
