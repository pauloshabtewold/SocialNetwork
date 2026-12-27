# GraphStore study guide, part 1: modern base

This guide covers milestone 1: the CMake build and the Qt removal, ownership with
`std::unique_ptr`, the GoogleTest suite, and sanitizer CI. Each part says how the code works,
why it was built that way, what else was considered, likely interview questions with answers,
and exercises to code yourself. Run the quickstart in the README first, so a configured `build`
directory exists before you try the Check commands.

## Part 1: Build and the Qt removal

### How it works here

The top-level `CMakeLists.txt` asks for C++20 with `CMAKE_CXX_STANDARD_REQUIRED ON` and
`CMAKE_CXX_EXTENSIONS OFF`, defines the `GRAPHSTORE_WERROR` option, includes
`cmake/GraphStoreBuild.cmake` and adds the `src/storage`, `src/graph`, `src/db` and `tests`
subdirectories (`src/storage` and `src/db` arrive in milestone 2; part 2 covers them).
`src/graph/CMakeLists.txt` builds the static library `graphstore_graph`, which links nothing
beyond the standard library. `tests/CMakeLists.txt` fetches GoogleTest and builds
`graphstore_tests` against `graphstore_graph`, and its `tests/storage` subdirectory builds
`graphstore_storage_tests`. The warning set (`-Wall -Wextra -Wpedantic`,
plus `-Werror` when `GRAPHSTORE_WERROR` is on) comes from the `graphstore_target_warnings`
function in `cmake/GraphStoreBuild.cmake`, applied to each project target.

The Qt desktop app (main.cpp, socialnetworkwindow.h, socialnetworkwindow.cpp,
socialnetwork.ui), the qmake file network.pro, the translation file network_en_US.ts and the
old console program social_network.cpp were removed with `git rm`. They are still in git
history. CMake is now the only build and no target uses Qt. The include check
`tools/ci/check_std_only.sh` scans only the `.h` and `.cpp` files under `src`. It fails on an
angle-bracket include outside the C++ standard library and a short list of POSIX headers, and on
a quoted include that does not resolve to a file inside the checked root, so a path that climbs
out with `..` is rejected even when the file exists.

### Why this way

One build is easier to keep correct than two. With the engine in its own directory, the
standard-library-only rule can be checked by path: every `.h` and `.cpp` file under `src` must
pass `tools/ci/check_std_only.sh`. The Qt app was the only Qt user, and the demo moved to the
command-line shell planned for milestone 6, so dropping Qt removed a large dependency without
losing a demo. social_network.cpp did not compile as written (social_network.cpp:254 in git
history), so it was removed rather than added as a broken target. Turning compiler extensions
off makes the build use `-std=c++20`, not `-std=gnu++20`, so code that only compiles
with GNU extensions fails early on both clang and gcc.

### Alternatives considered

- Keep the flat layout and add a CMakeLists.txt beside network.pro. Rejected: two builds drift
  apart, the standard-library-only rule cannot be enforced by path, and there is no clean home
  for the storage engine library that comes next.
- Keep the Qt app as the demo and install Qt with aqtinstall plus a Qt CI job. Rejected when
  Qt was dropped from the project: the milestone 6 command-line shell is the demo instead.

### Interview questions

1. **Why did you remove the Qt app and not port it to CMake?**
   The project's goal is a storage engine and its tests, and the Qt window was the only code
   that needed Qt. Removing it with `git rm` keeps the history, leaves `src/graph` with no
   third-party dependency, and lets the milestone 6 shell serve as the demo.
2. **What does `CMAKE_CXX_EXTENSIONS OFF` change?**
   It makes CMake pass `-std=c++20` rather than `-std=gnu++20`, so compiler-specific
   extensions are not silently accepted. The setting is in the top-level `CMakeLists.txt`, and
   it matters because CI builds with both clang and gcc.
3. **Why are warnings applied per target and not with a global flag?**
   `graphstore_target_warnings` in `cmake/GraphStoreBuild.cmake` adds the flags to every
   project library and test suite (`graphstore_graph`, `graphstore_storage`, `graphstore_db`, `graphstore_tests`,
   `graphstore_storage_tests`) and not to GoogleTest. GoogleTest is fetched code that we do not own,
   and holding it to `-Werror` could break the build on a compiler upgrade for reasons we
   cannot fix.
4. **How do you keep GoogleTest out of the engine?**
   GoogleTest is fetched only in `tests/CMakeLists.txt` and linked only into the test
   executables `graphstore_tests` and `graphstore_storage_tests`. `src/graph/CMakeLists.txt`
   links nothing, no library under `src` links GoogleTest, and
   `tools/ci/check_std_only.sh` would reject a GoogleTest include under `src`.
5. **How do you prove the engine has no Qt or third-party includes?**
   `tools/ci/check_std_only.sh` reads the includes of every `.h` and `.cpp` file under `src`
   and fails on anything outside the allow-list, including quoted includes that do not resolve
   to a file inside the checked root (`..` escapes included). The test in
   `tests/tools/check_std_only_test.cmake` proves the check really fails by adding a Qt header,
   a Boost header and a quoted Qt include to temporary copies of `src/graph`, and
   `tests/tools/check_std_only_escape_test.cmake` covers the escapes by `..` and by absolute
   path.

### Exercises

1. **Goal:** add a `GRAPHSTORE_BUILD_TESTS` option, on by default, that skips the `tests`
   subdirectory when it is off, so the engine can be built without fetching GoogleTest.
   **Files:** `CMakeLists.txt`.
   **Check:** `cmake -S . -B build-notests -G Ninja -DGRAPHSTORE_BUILD_TESTS=OFF && cmake --build build-notests -j2 && ctest --test-dir build-notests -N`
   Done when the build succeeds and ctest lists no tests.
2. **Goal:** add `-Wshadow` to the shared warning set and fix every warning it reports in the
   engine. Leave the test files alone: several are locked (see Part 3).
   **Files:** `cmake/GraphStoreBuild.cmake` and the files under `src` that warn.
   **Check:** `cmake -S . -B build-werror -G Ninja -DGRAPHSTORE_WERROR=ON && cmake --build build-werror -j2 --target graphstore_graph graphstore_storage graphstore_db`
   Done when the engine libraries build with no errors.
3. **Goal:** add a new test source file to the `tests/graph` folder, named
   build_smoke_test.cpp, holding one test named `BuildSmoke.LinksEngine` that creates an empty
   `Network`, and confirm the glob in `tests/CMakeLists.txt` picks it up without editing CMake.
   **Files:** the new file in `tests/graph`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R BuildSmoke --output-on-failure`
   Done when ctest runs `BuildSmoke.LinksEngine` and reports it passed.

## Part 2: Ownership with unique_ptr

### How it works here

`Network` in `src/graph/network.h` holds its users as `std::vector<std::unique_ptr<User>>`,
and `User` in `src/graph/user.h` holds its posts as `std::vector<std::unique_ptr<Post>>`.
`addUser` and `User::addPost` take a `std::unique_ptr` by value, so the caller hands ownership
over with `std::move`. `addUser` returns an `int`: it returns 0 and keeps the user when the
pointer is not null and the user's id equals `numUsers()`, its position in `users_`; otherwise
it returns -1 and the user is destroyed. `getUser` and `displayPosts` return plain pointers that do not own
anything; the header comment says the pointer from `getUser` stays valid while the `Network`
lives and is not reloaded. `Network` and `User` delete their copy constructor and copy
assignment and default their move operations, so they are move-only. `Post` in
`src/graph/post.h` has a virtual destructor because `IncomingPost` derives from it and is
destroyed through a `Post` pointer. `tests/graph/ownership_test.cpp` asserts, with
`static_assert` and again in the `Ownership` test, that `User` and `Network` are not copy
constructible or copy assignable but are move constructible, and that `Post` has a virtual
destructor; the run-time test also asserts this for `IncomingPost`.

The loaders follow one reporting rule. `readUsers` and `readPosts` return 0 and write nothing to
the diagnostic stream, or return -1 and write one line per problem. `readUsers` stops at a
record whose id is not its position, so a bad file cannot break the id rule that `addUser`
enforces.

### Why this way

Ownership in this code is single: the network owns its users and each user owns its posts.
`std::unique_ptr` states that in the type, frees memory automatically and costs nothing at run
time beyond a raw pointer. Before this change `Post` objects were never freed, and the Qt
window copied `User` objects shallowly (socialnetworkwindow.cpp:158 in git history), so just
adding a `delete` to the `User` destructor would have freed the same posts twice. Deleting the
copy operations makes any accidental copy a compile error, so it cannot cause a double free.
Callers that only look at a user or post get a non-owning pointer, which makes it clear they
must not delete it.

### Alternatives considered

- `std::shared_ptr` for users and posts. Rejected: there is only ever one owner, and
  `shared_ptr` hides that and adds an atomic reference count to every copy.
- Value semantics: `std::vector<User>` by value and posts as a `std::variant` with no pointers.
  Rejected: it rewrites every call site and drops the polymorphic `Post` and `IncomingPost`
  design, and the brief asked for smart pointers.

### Interview questions

1. **Why `unique_ptr` and not `shared_ptr`?**
   Each `User` has exactly one owner, the `Network`, and each `Post` has exactly one owner,
   its `User`. `unique_ptr` in `src/graph/network.h` and `src/graph/user.h` documents that
   single owner and has no reference-count cost, while `shared_ptr` would suggest shared
   ownership that does not exist.
2. **`getUser` returns a raw pointer. Isn't that unsafe?**
   A raw pointer is fine when it does not own anything and the caller knows how long it is
   valid. The contract in `src/graph/network.h` says it stays valid while the `Network` lives
   and is not reloaded, and the caller must never delete it.
3. **Why does `Post` need a virtual destructor?**
   `User` stores `std::unique_ptr<Post>`, but some of those objects are `IncomingPost`.
   Without a virtual destructor, deleting through the base pointer is undefined behavior and
   the derived part is not destroyed; `tests/graph/ownership_test.cpp` asserts
   `std::has_virtual_destructor_v<Post>` so this cannot regress.
4. **Why are copies deleted but moves defaulted?**
   Copying a `Network` would have to deep-copy every user and post, and the old shallow copy
   was the cause of the double-free risk. Moving just hands the vector of owners to a new
   object, so `src/graph/network.h` and `src/graph/user.h` default the moves, and
   `tests/graph/ownership_test.cpp` asserts both types are move constructible but not
   copyable.
5. **Why does the test helper return `std::unique_ptr<Network>` and not a `Network`?**
   When the tests were first written, `Network` deleted its users in its destructor and had no
   copy rules, so a returned copy that the compiler did not elide would delete every user
   twice. `loadNetwork` in `tests/support/graph_fixture.h` keeps the `Network` on the heap, so
   it is never copied, and the same signature still works now that `Network` is move-only.

### Exercises

Put new tests in new files under `tests/graph`. `ownership_test.cpp` and several other existing
test files there are locked by SHA-256 (see Part 3), so editing one makes the full `ctest` run fail
even when a filtered `ctest -R` run passes.

1. **Goal:** add a `const` overload of `getUser` that returns `const User*`, and a test named
   `ConstGetUser.ReadsThroughConstNetwork` that calls it on a `const Network&`.
   **Files:** `src/graph/network.h`, `src/graph/network.cpp`, and a test file of your own in the
   `tests/graph` directory.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R ConstGetUser --output-on-failure`
   Done when your test passes and a full `ctest --test-dir build` run still passes.
2. **Goal:** add `static_assert` checks that `User` and `Network` are nothrow move
   constructible, one test named `NothrowMove.UserAndNetwork` that expects the same, and a
   short comment saying why `std::vector` cares when it grows.
   **Files:** a test file of your own in the `tests/graph` directory.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R NothrowMove --output-on-failure`
   Done when the build succeeds and your test passes.
3. **Goal:** temporarily remove `virtual` from the `Post` destructor, see which check catches
   it, then put it back.
   **Files:** `src/graph/post.h`.
   **Check:** `cmake --build build -j2`
   Done when, with `virtual` removed, the build stops at the `std::has_virtual_destructor_v<Post>`
   static_assert in `tests/graph/ownership_test.cpp`, and with it restored the build succeeds.

## Part 3: Testing with GoogleTest and property loops

### How it works here

`tests/CMakeLists.txt` fetches GoogleTest at release tag v1.17.0 with FetchContent.
`tests/CMakeLists.txt` and `tests/storage/CMakeLists.txt` register every test with
`gtest_discover_tests`, so each `TEST` is its own ctest entry and
ctest is the single runner. Tests build networks from real temporary files through `readUsers`
and `readPosts`, with no mocks: `tests/support/graph_fixture.h` provides `TempDir`,
`writeUsersFile` and `loadNetwork`, and fixed inputs live in `tests/data`.
`tests/graph/graph_behavior_test.cpp` pins the current graph behavior, including the
`showOnlyPublic` flag of `displayPosts`, which `src/graph/user.cpp` still accepts and ignores,
and
`tests/graph/defects_test.cpp` holds a test for each defect that was fixed. The property tests
in `tests/graph/graph_property_test.cpp` generate random graphs from a seeded `std::mt19937`,
print the seed with `SCOPED_TRACE`, and compare `shortestPath` with an independent reference
BFS. `tests/graph/roundtrip_property_test.cpp` writes users, reads them back and checks every
field. The canaries `tests/sanitizer/asan_canary.cpp` (a use after free),
`tests/sanitizer/ubsan_canary.cpp` (a signed overflow) and `tests/sanitizer/lsan_canary.cpp` (a
deliberate leak, registered in address builds outside Apple platforms) are registered
`WILL_FAIL` in `tests/sanitizer/CMakeLists.txt`.

Some test files are locked: `graph_behavior_test.cpp`, `graph_property_test.cpp`,
`defects_test.cpp`, `ownership_test.cpp` and `roundtrip_property_test.cpp`. The
`M_002_S6_yrcj_m001m003TestFilesUnchanged` test in `tests/CMakeLists.txt` compares each one's
SHA-256 with a committed value, using `tests/graph/locked_tests_unchanged.cmake`, so their
assertions cannot be edited to get a pass. The glob picks up every test file under
`tests/graph`, so your own tests belong in separate files there.

### Why this way

Building networks through the real file loaders keeps the tests valid when the in-memory API
changes, as it did for `unique_ptr`. Seeded loops give the coverage of a property-testing
library with only GoogleTest, and the printed seed makes any failure reproducible. Comparing
against a separate reference BFS means a bug has to appear in two independent implementations
to slip through. Defects that were undefined behavior, crashes or data loss were fixed with a
test that fails on the old code, because the sanitizer build aborts on undefined behavior and
the brief forbids encoding bugs as expected results. The canaries exist because a sanitizer
that is silently off looks exactly like clean code.

### Alternatives considered

- rapidcheck or another property-testing library. Rejected: the hard rule allows only
  GoogleTest as a test dependency, and seeded `std::mt19937` loops cover the same invariants.
- Pin the current defects, such as the TAB added to names on save, as expected behavior.
  Rejected: the sanitizer CI aborts on undefined behavior, and the brief forbids encoding bugs
  as expected.
- Unit tests with mocks around the file loaders. Rejected in favor of integration-style tests
  over real temporary files, which exercise the code the way callers use it.

### Interview questions

1. **What is a property test, and how do you make a random failure reproducible?**
   A property test checks a rule that must hold for every input, here over many random
   graphs, not only a few hand-written ones. `tests/graph/graph_property_test.cpp` loops over
   the fixed seed list `kSeeds`, derives each graph from a `std::mt19937` seeded with that
   value, and prints the seed with `SCOPED_TRACE`, so a failure names the exact seed that
   rebuilds the same graph.
2. **Why compare `shortestPath` with a separate BFS and not only check it on known graphs?**
   Hand-picked graphs only cover the cases you thought of. `referenceBfsDistance` in
   `tests/support/graph_fixture.h` is written independently of `Network`, so the property test
   compares two implementations on graphs nobody chose.
3. **What is a sanitizer canary, and why is it registered `WILL_FAIL`?**
   A canary is a tiny program with a known defect, like the use after free in
   `tests/sanitizer/asan_canary.cpp`. If the sanitizer is active, the program is halted and
   `WILL_FAIL` turns that into a pass; if the sanitizer was silently turned off, the program
   exits cleanly and the test fails.
4. **Why do the canaries set `abort_on_error=0`?**
   ctest counts a process killed by a signal as failed even when the test is marked
   `WILL_FAIL`. `tests/sanitizer/CMakeLists.txt` sets `abort_on_error=0` for the canaries so
   the sanitizer exits with an error status and does not call abort.
5. **How did you find the save and load bug, and how is it guarded now?**
   `writeUsers` indents every field with a TAB, so a loader that keeps it alters each name on
   every save and load; `readUsers` trims it. `tests/graph/roundtrip_property_test.cpp` writes random users, reads
   them back and compares every field, so the bug fails the test and cannot come back unseen.

### Exercises

The existing test files are locked (see above): a filtered `ctest -R` run would pass after you
edit one, but the full `ctest` run would fail. Write each exercise in its own new file.

1. **Goal:** add a property test that the path length from a to b equals the path length from
   b to a for every pair in seeded random graphs, built with the helpers in
   `tests/support/graph_fixture.h`.
   **Files:** a test file of your own in the `tests/graph` directory, suite `SymmetryProperty`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R SymmetryProperty --output-on-failure`
   Done when every `SymmetryProperty` test passes.
2. **Goal:** add a property test that every id returned by `suggestFriends` is a friend of a
   friend of the user and never the user or a direct friend, measured with
   `referenceBfsDistance`.
   **Files:** a test file of your own in the `tests/graph` directory, suite `SuggestProperty`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R SuggestProperty --output-on-failure`
   Done when every `SuggestProperty` test passes.
3. **Goal:** add a property test that saving, loading and saving again produces a second file
   byte-identical to the first.
   **Files:** a test file of your own in the `tests/graph` directory, suite `ResaveProperty`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R ResaveProperty --output-on-failure`
   Done when every `ResaveProperty` test passes.

## Part 4: Sanitizer CI

### How it works here

`.github/workflows/ci.yml` runs on every push and on pull requests to `main`, on
`ubuntu-latest`. The `asan-ubsan` job builds with clang in Debug with
`GRAPHSTORE_SANITIZE=address;undefined` and `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1`,
runs ctest, then configures an address-only build and checks that `asan_canary` is listed and
`ubsan_canary` is not (on Linux that build also registers `M_002_S9_yrcj_lsan_canary`), and finally runs `tools/ci/check_std_only.sh` over `src`. The `release` job builds
with gcc in Release with `GRAPHSTORE_WERROR=ON` and runs the tests. The `tsan` job builds with
clang, lowers `vm.mmap_rnd_bits` to 28 so ThreadSanitizer binaries can start on the runner
kernel, and runs `tools/ci/tsan_suite.sh build-tsan`. In
`cmake/GraphStoreBuild.cmake` the sanitizer list is joined into one `-fsanitize=` flag with
`-fno-sanitize-recover=all` and `-fno-omit-frame-pointer`, applied as global compile and link
options so GoogleTest is instrumented too. On Linux, an address build also registers the
LeakSanitizer canary `tests/sanitizer/lsan_canary.cpp` as `WILL_FAIL`, so the `asan-ubsan` job
fails if leak detection stops working.

### Why this way

`main` stays green only if CI checks what matters: memory errors, undefined behavior, leaks,
data races, warnings on a second compiler, and the standard-library-only rule. `-fno-sanitize-recover=all`
makes every UBSan report fatal, so a report fails the run and cannot scroll past unnoticed in the log.
Sanitizer flags are global because an uninstrumented `gtest_main` can hide reports that cross
the library boundary, while warnings stay per target. LeakSanitizer runs on Linux but not with
Apple clang on this arm64 Mac, so the Linux job is the leak proof. ThreadSanitizer runs in a
third job, `tsan`, added after milestone 6, once milestone 5 had given the code threads to test.

### Alternatives considered

- A macOS CI runner. Rejected: the Linux sanitizer jobs are the CI source of truth, and a
  local run of the ASan test binary with `detect_leaks=1` on the arm64 Mac (Apple clang) printed
  "AddressSanitizer: detect_leaks is not supported on this platform.", so a macOS job could
  not carry the leak check.
- A ThreadSanitizer job from milestone 1. Rejected: the code had no threads until milestone 5,
  so the job would have tested nothing; the `tsan` job was added after milestone 6, once the
  threads were in place.
- Branch protection with required status checks and reviews. Rejected: it would block the
  direct push used to land changes. Instead, a ruleset that blocks force-push and deletion of
  `main` is added at land, which enforces the history rule without that.

### Interview questions

1. **What do ASan and UBSan catch, and why not run TSan in the same build?**
   ASan finds memory errors such as use after free and buffer overflows, and UBSan finds
   undefined behavior such as signed overflow. ASan and TSan cannot be combined in one binary,
   so TSan needs a build of its own. The `tsan` job in `.github/workflows/ci.yml` runs
   `tools/ci/tsan_suite.sh`, which builds with `GRAPHSTORE_SANITIZE=thread` in a separate build
   directory and fails on any ThreadSanitizer warning outside the TSan canary.
2. **Why `-fno-sanitize-recover=all`?**
   By default many UBSan checks print a report and keep running, so a run can pass with
   errors in its log. `cmake/GraphStoreBuild.cmake` adds the flag so the first report stops
   the program and fails the test, which is also what makes `tests/sanitizer/ubsan_canary.cpp`
   work.
3. **Why are sanitizer flags global while warnings are per target?**
   Instrumentation has to cover every object in the test binary, including GoogleTest,
   otherwise reports that cross into uninstrumented code can be missed. Warnings are about
   code we own, so `cmake/GraphStoreBuild.cmake` applies them only to the project targets.
4. **Why are leaks checked on Linux and not on your Mac?**
   A local run of the ASan test binary with `detect_leaks=1` on the arm64 Mac printed
   "AddressSanitizer: detect_leaks is not supported on this platform." So the
   `asan-ubsan` job in `.github/workflows/ci.yml` sets `detect_leaks=1` on Linux, where LeakSanitizer works, and local commands leave it unset.
5. **Why a separate gcc Release job with `-Werror`?**
   A second compiler and optimization level find warnings and bugs that clang Debug misses.
   `-Werror` is off by default in `CMakeLists.txt` so local Apple clang builds stay usable,
   and the `release` job turns it on where the gcc toolchain is fixed.

### Exercises

1. **Goal:** add a second UBSan canary for another kind of undefined behavior, a shift by at
   least the width of the type with a shift count taken from `argc`, registered `WILL_FAIL` as
   `shift_canary` only when `undefined` is in `GRAPHSTORE_SANITIZE`.
   **Files:** `tests/sanitizer/CMakeLists.txt` and a canary source file of your own in the
   `tests/sanitizer` directory.
   **Check:** `cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug "-DGRAPHSTORE_SANITIZE=address;undefined" && cmake --build build-asan -j2 && ctest --test-dir build-asan -R canary --output-on-failure`
   Done when ctest lists your new canary next to the other canaries and reports it passed.
2. **Goal:** add a CI step to the `asan-ubsan` job that checks the full sanitizer build
   registers both `asan_canary` and `ubsan_canary`, mirroring the address-only step.
   **Files:** `.github/workflows/ci.yml`.
   **Check:** after pushing a branch, `gh run watch --exit-status`
   Done when the command succeeds and the new step shows as passed.
3. **Goal:** make the include check also scan `.hpp` files, and add a rejected case for a
   `.hpp` file with a disallowed include to its test.
   **Files:** `tools/ci/check_std_only.sh`, `tests/tools/check_std_only_test.cmake`.
   **Check:** `cmake --build build -j2 && ctest --test-dir build -R check_std_only --output-on-failure`
   Done when the `check_std_only` test passes.
