// M-002-S3-dsru: two threads increment one plain int with no
// synchronization. Under GRAPHSTORE_SANITIZE=thread this process must print a
// ThreadSanitizer data race report; ctest passes it on that output through
// PASS_REGULAR_EXPRESSION. Without TSan the canary is not registered.

#include <cstdio>
#include <thread>

namespace {

int shared = 0;

void bump() {
    for (int i = 0; i < 100000; ++i) {
        ++shared;
    }
}

}  // namespace

int main() {
    std::thread first(bump);
    std::thread second(bump);
    first.join();
    second.join();
    std::printf("tsan_canary counted %d\n", shared);
    return 0;
}
