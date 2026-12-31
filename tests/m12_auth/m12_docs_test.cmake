# Checks the M12 docs and the raw output of tools/server/m12_check.sh
# committed as docs/measurements/m12-auth-tls.txt. Run with
# -DSOURCE_DIR=<repo root>. Each failure prints a FAIL line; prints
# 'M12_docs PASS' when none fails.
#
#   - README.md '## Roadmap' holds an item '12. ... (done)';
#   - SECURITY.md names the token, TLS and the 1024-byte token bound;
#   - docs/measurements-m9-m12.md has a heading 'Auth and TLS (milestone 12)'
#     naming m12-auth-tls.txt and the command that wrote it;
#   - m12-auth-tls.txt starts with an 'args ' line, holds each of the eight
#     check names on exactly one 'check <name> ' line ending ' PASS', no line
#     ending ' FAIL', the line 'SUMMARY checks=8 pass=8 fail=0', and no
#     absolute or home-dir path.

set(failures 0)
macro(fail detail)
  message("FAIL ${detail}")
  math(EXPR failures "${failures} + 1")
endmacro()

# Split so this file holds no home-dir path itself.
set(home_users "/Use")
string(APPEND home_users "rs/")
set(home_linux "/ho")
string(APPEND home_linux "me/")

macro(read_doc var rel)
  if(EXISTS "${SOURCE_DIR}/${rel}")
    file(READ "${SOURCE_DIR}/${rel}" ${var})
  else()
    fail("${rel} is missing")
    set(${var} "")
  endif()
endmacro()

# README Roadmap item 12 done.
read_doc(readme README.md)
string(FIND "${readme}" "\n## Roadmap\n" roadmap_at)
if(roadmap_at EQUAL -1)
  fail("README.md has no '## Roadmap' section")
else()
  string(SUBSTRING "${readme}" ${roadmap_at} -1 roadmap)
  string(SUBSTRING "${roadmap}" 1 -1 roadmap)
  string(FIND "${roadmap}" "\n## " end)
  if(NOT end EQUAL -1)
    string(SUBSTRING "${roadmap}" 0 ${end} roadmap)
  endif()
  if(NOT roadmap MATCHES "\n12\\. [^\n]*\\(done\\)")
    fail("README.md Roadmap has no '12. ... (done)' item")
  endif()
endif()

# SECURITY.md names the token and TLS.
read_doc(security SECURITY.md)
foreach(word token TLS 1024)
  string(FIND "${security}" "${word}" at)
  if(at EQUAL -1)
    fail("SECURITY.md does not name '${word}'")
  endif()
endforeach()

# docs/measurements-m9-m12.md section.
read_doc(measurements docs/measurements-m9-m12.md)
string(FIND "${measurements}" "Auth and TLS (milestone 12)" heading_at)
if(heading_at EQUAL -1)
  fail("docs/measurements-m9-m12.md has no 'Auth and TLS (milestone 12)' section")
else()
  string(SUBSTRING "${measurements}" ${heading_at} -1 section)
  foreach(part "m12-auth-tls.txt"
      "sh tools/server/m12_check.sh build-tls build-tls/m12meas > docs/measurements/m12-auth-tls.txt")
    string(FIND "${section}" "${part}" at)
    if(at EQUAL -1)
      fail("docs/measurements-m9-m12.md M12 section does not name '${part}'")
    endif()
  endforeach()
endif()

# The raw file.
set(raw "${SOURCE_DIR}/docs/measurements/m12-auth-tls.txt")
if(NOT EXISTS "${raw}")
  fail("docs/measurements/m12-auth-tls.txt is missing")
else()
  file(STRINGS "${raw}" lines)
  list(LENGTH lines count)
  if(count EQUAL 0)
    fail("m12-auth-tls.txt is empty")
  else()
    list(GET lines 0 first)
    if(NOT first MATCHES "^args ")
      fail("m12-auth-tls.txt does not start with an 'args ' line")
    endif()
  endif()
  foreach(name plaintext_refused no_auth_first wrong_token right_token tls_round_trip bad_ca
      plaintext_client_vs_tls token_not_logged)
    set(n 0)
    foreach(line IN LISTS lines)
      if(line MATCHES "^check ${name} ")
        math(EXPR n "${n} + 1")
        if(NOT line MATCHES " PASS$")
          fail("m12-auth-tls.txt check ${name} line does not end ' PASS': ${line}")
        endif()
      endif()
    endforeach()
    if(NOT n EQUAL 1)
      fail("m12-auth-tls.txt holds ${n} 'check ${name} ' lines, want 1")
    endif()
  endforeach()
  set(summary 0)
  foreach(line IN LISTS lines)
    if(line MATCHES " FAIL$")
      fail("m12-auth-tls.txt line ends ' FAIL': ${line}")
    endif()
    if(line STREQUAL "SUMMARY checks=8 pass=8 fail=0")
      math(EXPR summary "${summary} + 1")
    endif()
    string(FIND "${line}" "${home_users}" u)
    string(FIND "${line}" "${home_linux}" h)
    if(NOT u EQUAL -1 OR NOT h EQUAL -1 OR line MATCHES "(^| |=)/")
      fail("m12-auth-tls.txt line holds an absolute or home-dir path")
    endif()
  endforeach()
  if(NOT summary EQUAL 1)
    fail("m12-auth-tls.txt has no line 'SUMMARY checks=8 pass=8 fail=0'")
  endif()
endif()

if(failures EQUAL 0)
  message("M12_docs PASS")
endif()
