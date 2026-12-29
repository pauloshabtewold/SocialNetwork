# Documentation and raw-file checks for milestone 7 (M-004). Each M7_M004_Sn
# test runs m7_docs_test.cmake for one scenario against the source tree, with
# its own work dir under this build dir.

function(graphstore_m7_docs_test name scenario)
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCENARIO=${scenario}
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${name}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/m7_docs_test.cmake
  )
endfunction()

# M-004-S1-pnvy: every number of two or more digits in the milestone 7
# sections of docs/measurements.md is a whole number in an m7 raw file they
# name; a generated tree holding 7654321 reports exactly that number.
graphstore_m7_docs_test(M7_M004_S1_M-004-S1-pnvy_numbersTraceToRaw S1)

# M-004-S2-pnvy: the 43 rows of '## Summary, milestone 7' match their raw
# lines; a generated tree with two swapped values reports exactly those rows.
graphstore_m7_docs_test(M7_M004_S2_M-004-S2-pnvy_summaryRowsMatchRaw S2)

# M-004-S3-pnvy: the after and baseline raw files hold the documented args
# and Release info lines, the nine exit=0 steps, equal per-kind warm hashes
# and no pool reads on the graphstore warm lines.
graphstore_m7_docs_test(M7_M004_S3_M-004-S3-pnvy_afterAndBaselineRawFiles S3)

# M-004-S4-pnvy: the after warm medians are below 10000 and at most the
# before ones; the after open summary medians are at most the before ones.
graphstore_m7_docs_test(M7_M004_S4_M-004-S4-pnvy_afterNotSlowerThanBefore S4)

# M-004-S5-pnvy: on generated trees the trace check reports exactly 4242421,
# found only in an m6 raw file, and the row check exactly the row whose line
# text starts two raw lines.
graphstore_m7_docs_test(M7_M004_S5_M-004-S5-pnvy_checkersReportBoundaryDefects S5)

# M-004-S6-pnvy: README '## Numbers' links every m6 and m7 raw file, Roadmap
# item 7 is done, and tools/bench/README.md has the M8 layout and no sqlite3.
graphstore_m7_docs_test(M7_M004_S6_M-004-S6-pnvy_readmeLinksAndBenchLayout S6)

# M-004-S7-pnvy: readme_numbers.sh without the milestone 7 summary exits 1
# naming it and --write leaves README.md unchanged.
graphstore_m7_docs_test(M7_M004_S7_M-004-S7-pnvy_generatorRefusesMissingSummary S7)

# M-004-S9-pnvy: the D4 README checks read the milestone 7 summary and the m7
# raw files.
graphstore_m7_docs_test(M7_M004_S9_M-004-S9-pnvy_readmeChecksReadMilestone7 S8)

# M-004-S8-pnvy (keep): the locked docs ctests pass, and docs/measurements.md
# begins with its milestone 6 bytes (30523 bytes, SHA-256 below) and the m6
# raw files keep their bytes, so the m3 to m6 sections and raw files are
# unchanged. RUN_SERIAL keeps the nested ctest runs from sharing work dirs
# with a parallel run of the same tests.
add_test(NAME M7_M004_S8_M-004-S8-pnvy_lockedDocsTestsKeepPassing
  COMMAND sh -c [=[
ctest=$1; B=$2; D=$3; S=$4; cmake=$5
rm -rf -- "$D" && mkdir -p -- "$D" || { echo "FAIL setup"; exit 1; }
sha() { "$cmake" -E sha256sum "$1" | cut -d' ' -f1; }
head -c 30523 "$S/docs/measurements.md" > "$D/m6-prefix.md"
[ "$(sha "$D/m6-prefix.md")" = a89215d1426b19121da47a0023ff9b5a037b4ab4aaa47d0622382994493a5d4d ] ||
  echo "FAIL docs/measurements.md does not begin with its milestone 6 bytes"
while read -r name want; do
  [ "$(sha "$S/docs/measurements/$name")" = "$want" ] || echo "FAIL docs/measurements/$name changed"
done <<'EOF'
m6-graph-large.txt 18361c92acb0807648387d50ebfd717b0118d193452308f4795be04f9a45a83f
m6-graph-small.txt 89603d39cf6bf6e50f88de94b08b10e9257d0da22a5fe45db55d604e2f6de929
m6-load.txt 680e3267bd35aef4dbb23c5bb5d8f32d9c4a33dca5bff01303607ce005920954
m6-lookup-time.txt bbe74853f33880aeba636b3eb5a07b3ecc3fe899e44e48bd8d54a8971316913e
m6-read-threads.txt 75a2bd8c4129446c78afa7da293389966bc565546ed9d301e48cbdd11292f490
m6-recovery-large.txt be4ed847b234d33e550d2674a2e934651673fd9cf4b30fad53cd70cb5afa6a03
m6-recovery-time.txt 5e1f56627ba141d4b4ac610502753c3bfdc1f9b38d2f3e49f49d2155e1d8245b
m6-suite.txt 9000b4e06c78cfb8b73feb21f36380fedbc21453ce642a93c58565b7417a2dd7
EOF
run() {
  "$ctest" "$@" --no-tests=error --output-on-failure > "$D/run.txt" 2>&1
  rc=$?
  sed 's/FAIL/F_AIL/g' "$D/run.txt"
  [ "$rc" -eq 0 ] || echo "FAIL ctest $* exit $rc"
  grep -qE '^100% tests passed' "$D/run.txt" || echo "FAIL ctest $* did not pass every test"
}
run --test-dir "$B" -R '^(M_004_S3_rzxd_measurementsTraceToRaw|M_004_S3_xfkd_docsStateOnlyDesignConstants)$'
grep -qE '^100% tests passed(, 0 tests failed)? out of 2$' "$D/run.txt" || echo "FAIL not 2 of 2 named locked docs ctests passed"
for dir in docs_measure docs_final docs_concurrency docs_index; do
  run --test-dir "$B/tests/$dir"
done
echo "M-004-S8-pnvy done"
]=] sh
    ${CMAKE_CTEST_COMMAND}
    ${CMAKE_BINARY_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/M7_M004_S8_M-004-S8-pnvy_lockedDocsTestsKeepPassing
    ${PROJECT_SOURCE_DIR}
    ${CMAKE_COMMAND}
)
set_tests_properties(M7_M004_S8_M-004-S8-pnvy_lockedDocsTestsKeepPassing PROPERTIES
  TIMEOUT 600
  RUN_SERIAL TRUE
  PASS_REGULAR_EXPRESSION "M-004-S8-pnvy done"
  FAIL_REGULAR_EXPRESSION "FAIL")
