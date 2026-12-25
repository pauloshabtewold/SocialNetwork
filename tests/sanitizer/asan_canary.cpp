// M-002-S2-yrcj: heap use after free. Under GRAPHSTORE_SANITIZE=address this
// process must die with an AddressSanitizer report; ctest counts the non-zero
// exit as a pass through WILL_FAIL. Without the sanitizer it exits 0, so the
// WILL_FAIL test fails and exposes missing instrumentation.

#include <cstdio>

int main(int argc, char** /*argv*/) {
  int* cell = new int(argc);
  delete cell;
  volatile int seen = *cell;
  std::printf("asan_canary read %d after delete\n", static_cast<int>(seen));
  return 0;
}
