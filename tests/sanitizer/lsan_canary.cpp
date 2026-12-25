// Leaks one heap block on purpose: under AddressSanitizer with
// detect_leaks=1 LeakSanitizer reports it at exit and the process exits
// non-zero. The volatile pointer keeps the allocation from being optimised out.
#include <cstdlib>

void* volatile leaked_block = nullptr;

int main() {
  leaked_block = std::malloc(64);
  leaked_block = nullptr;
  return 0;
}
