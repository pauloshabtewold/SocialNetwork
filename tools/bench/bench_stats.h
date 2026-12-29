#ifndef GRAPHSTORE_TOOLS_BENCH_BENCH_STATS_H
#define GRAPHSTORE_TOOLS_BENCH_BENCH_STATS_H

// The statistics and line format shared by graphstore_warm_lookup,
// graphstore_open_time and graphstore_baseline, so every program reports a
// timed set of calls the same way as graphstore_lookup: the median is the
// lower middle value and p99 the nearest-rank percentile, both in integer
// arithmetic.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string_view>
#include <vector>

#include "storage/page.h"

namespace graphstore::benchstats {

struct Summary {
    std::size_t n = 0;
    std::uint64_t min = 0;
    std::uint64_t median = 0;
    std::uint64_t p99 = 0;
    std::uint64_t max = 0;
    std::uint64_t total = 0;
};

// pre: !values.empty()
// post: the summary of values, computed on a sorted copy
inline Summary summarize(std::vector<std::uint64_t> values) {
    Summary summary;
    summary.n = values.size();
    for (std::uint64_t value : values) {
        summary.total += value;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    // p99 is the value at index ceil(0.99 * n) - 1, in integer arithmetic.
    summary.min = values.front();
    summary.median = values[(n - 1) / 2];
    summary.p99 = values[(99 * n + 99) / 100 - 1];
    summary.max = values.back();
    return summary;
}

// pre: !values.empty()
// post: the lower middle value of values
inline std::uint64_t lowerMedian(std::vector<std::uint64_t> values) {
    std::sort(values.begin(), values.end());
    return values[(values.size() - 1) / 2];
}

// post: the whole pages of a file of bytes
inline std::uint64_t pagesOf(std::uintmax_t bytes) {
    return static_cast<std::uint64_t>(bytes / storage::kPageSize);
}

// post: the whole nanoseconds from started to stopped
inline std::uint64_t nanosBetween(std::chrono::steady_clock::time_point started,
                                  std::chrono::steady_clock::time_point stopped) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(stopped - started).count());
}

// post: prefix then ' n= min_ns= median_ns= p99_ns= max_ns= total_ns=' in that
//       order, with no line end, so a caller can append its own fields
inline void printSummary(std::ostream& out, std::string_view prefix, const Summary& summary) {
    out << prefix << " n=" << summary.n << " min_ns=" << summary.min
        << " median_ns=" << summary.median << " p99_ns=" << summary.p99
        << " max_ns=" << summary.max << " total_ns=" << summary.total;
}

}  // namespace graphstore::benchstats

#endif
