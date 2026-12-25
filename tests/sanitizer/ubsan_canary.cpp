// M-002-S2-yrcj: signed integer overflow derived from argc so the compiler
// cannot fold it away. Under GRAPHSTORE_SANITIZE=undefined with
// -fno-sanitize-recover=all this process must die with an UndefinedBehavior
// Sanitizer report; ctest counts the non-zero exit as a pass through
// WILL_FAIL. Without the sanitizer it exits 0, so the WILL_FAIL test fails.

#include <cstdio>
#include <limits>

int main(int argc, char** /*argv*/) {
  volatile int base = std::numeric_limits<int>::max() - 1;
  int top = base + argc;   // argc == 1 gives INT_MAX
  int over = top + argc;   // INT_MAX + 1: signed overflow
  std::printf("ubsan_canary computed %d\n", over);
  return 0;
}
