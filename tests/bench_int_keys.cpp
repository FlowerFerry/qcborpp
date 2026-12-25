/*
 * tests/bench_int_keys.cpp
 *
 * R16 benchmarks: integer-key prefetch cache scaling.
 *
 * For N = 10, 100, 1,000 and 10,000 distinct integer keys these benchmarks
 * measure
 *   - prefetch build time (dec.map() with force_prefetch = true)
 *   - cached lookup time (m[key] for every key, and one key repeated)
 *   - for_each_integer traversal time
 *   - peak heap usage and leaks of the decode + cache path (counting
 *     operator new / delete)
 * and check
 *   - every key/value pair is present and reachable through the public API
 *   - for_each_int / for_each_integer visit every key exactly once with its
 *     int64/uint64 label type and value
 *   - duplicate integer keys are still detected and reported per key
 *   - INT64 and UINT64 labels that share the same bit pattern stay distinct
 *   - prefetch build and lookup scale linearly when the key count grows 10x
 *     (vectors with linear search are O(n^2) build / O(n) lookup; the bound
 *     leaves room for the pre-fix timings to fail clearly)
 *
 * Tag: [bench][int_keys][R16]
 */
#include <qcborpp/qcborpp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <utility>
#include <variant>
#include <vector>

using namespace qcborpp;

// ══════════════════════════════════════════════════════════════════════════
// Heap accounting: global operator new/delete track live bytes while
// g_track_heap is true.  Used to report and bound the cache footprint.
// ══════════════════════════════════════════════════════════════════════════

namespace {

struct heap_header {
    std::size_t size;
    void*       raw;
};
constexpr std::size_t kHeapHeader = sizeof(heap_header) < 16 ? 16
                                                             : sizeof(heap_header);

std::size_t g_live_bytes = 0;
std::size_t g_peak_bytes = 0;
bool        g_track_heap = false;

void* tracked_alloc(std::size_t n, std::size_t align) noexcept {
    if (align < kHeapHeader)
        align = kHeapHeader;
    void* raw = std::malloc(n + align + kHeapHeader);
    if (raw == nullptr)
        return nullptr;
    const auto start = reinterpret_cast<std::uintptr_t>(raw) + kHeapHeader;
    const auto aligned = (start + align - 1) & ~(align - 1);
    auto* p = reinterpret_cast<void*>(aligned);
    auto* h = reinterpret_cast<heap_header*>(
        static_cast<unsigned char*>(p) - kHeapHeader);
    h->size = n;
    h->raw = raw;
    if (g_track_heap) {
        g_live_bytes += n;
        if (g_live_bytes > g_peak_bytes)
            g_peak_bytes = g_live_bytes;
    }
    return p;
}

void tracked_free(void* p) noexcept {
    if (p == nullptr)
        return;
    auto* h = reinterpret_cast<heap_header*>(
        static_cast<unsigned char*>(p) - kHeapHeader);
    if (g_track_heap)
        g_live_bytes -= h->size;
    std::free(h->raw);
}

} // namespace

void* operator new(std::size_t n) {
    void* p = tracked_alloc(n, kHeapHeader);
    if (p == nullptr)
        throw std::bad_alloc();
    return p;
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    return tracked_alloc(n, kHeapHeader);
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    return ::operator new(n, std::nothrow);
}
void* operator new(std::size_t n, std::align_val_t al) {
    void* p = tracked_alloc(n, static_cast<std::size_t>(al));
    if (p == nullptr)
        throw std::bad_alloc();
    return p;
}
void* operator new(std::size_t n, std::align_val_t al,
                   const std::nothrow_t&) noexcept {
    return tracked_alloc(n, static_cast<std::size_t>(al));
}
void* operator new[](std::size_t n, std::align_val_t al) {
    return ::operator new(n, al);
}
void* operator new[](std::size_t n, std::align_val_t al,
                     const std::nothrow_t&) noexcept {
    return tracked_alloc(n, static_cast<std::size_t>(al));
}
void operator delete(void* p) noexcept { tracked_free(p); }
void operator delete(void* p, std::size_t) noexcept { tracked_free(p); }
void operator delete[](void* p) noexcept { tracked_free(p); }
void operator delete[](void* p, std::size_t) noexcept { tracked_free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { tracked_free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { tracked_free(p); }
void operator delete(void* p, std::align_val_t) noexcept { tracked_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { tracked_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { tracked_free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { tracked_free(p); }

namespace {

volatile std::int64_t g_sink = 0;

template <typename F>
double best_ms(int repeats, F&& fn) {
    double best = std::numeric_limits<double>::infinity();
    for (int i = 0; i < repeats; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        if (ms < best)
            best = ms;
    }
    return best;
}

// {0: 0, 1: 3, ..., n-1: (n-1)*3}
std::vector<std::uint8_t> encode_distinct_int_map(std::size_t n) {
    dynamic_encoder enc;
    enc.open_map();
    for (std::size_t i = 0; i < n; ++i) {
        enc.add_int64(static_cast<std::int64_t>(i));
        enc.add_int64(static_cast<std::int64_t>(i) * 3);
    }
    enc.close_map();
    const auto d = enc.finish();
    return std::vector<std::uint8_t>(d.data(), d.data() + d.size());
}

// Same as above plus a trailing duplicate key: dup_key -> 777.
std::vector<std::uint8_t> encode_dup_int_map(std::size_t n, std::size_t dup_key) {
    dynamic_encoder enc;
    enc.open_map();
    for (std::size_t i = 0; i < n; ++i) {
        enc.add_int64(static_cast<std::int64_t>(i));
        enc.add_int64(static_cast<std::int64_t>(i) * 3);
    }
    enc.add_int64(static_cast<std::int64_t>(dup_key));
    enc.add_int64(777);
    enc.close_map();
    const auto d = enc.finish();
    return std::vector<std::uint8_t>(d.data(), d.data() + d.size());
}

struct size_metrics {
    double      build_ms = 0.0;     // prefetch build (min of repeats)
    double      sweep_ms = 0.0;     // lookup every key once (min of repeats)
    double      single_ns = 0.0;    // average ns for one lookup of the last key
    double      traverse_ms = 0.0;  // for_each_integer pass (min of repeats)
    std::size_t peak_bytes = 0;     // peak heap above baseline during build+sweep
    std::size_t leaked_bytes = 0;   // live heap above baseline after scope exit
};

// Enables heap tracking for the current scope and restores it on exit.
struct heap_track_guard {
    std::size_t live_before;
    heap_track_guard()
        : live_before(g_live_bytes) {
        g_peak_bytes = g_live_bytes;
        g_track_heap = true;
    }
    ~heap_track_guard() { g_track_heap = false; }
};

size_metrics measure_size(std::size_t n, int build_repeats, int lookup_repeats) {
    const auto bytes = encode_distinct_int_map(n);
    const const_byte_span span{bytes.data(), bytes.size()};

    size_metrics m;

    // 1) Prefetch build: fresh decoder + dec.map() (force_prefetch defaults true).
    m.build_ms = best_ms(build_repeats, [&] {
        decoder dec(span);
        auto mp = dec.map();
        g_sink += static_cast<std::int64_t>(mp.size());
        dec.finish();
    });

    // 2) One prefetched map: lookup sweep, single-key lookups, traversal.
    {
        decoder dec(span);
        auto mp = dec.map();

        m.sweep_ms = best_ms(lookup_repeats, [&] {
            std::int64_t sum = 0;
            for (std::size_t i = 0; i < n; ++i)
                sum += mp[static_cast<std::int64_t>(i)].as_int64();
            g_sink += sum;
        });

        const std::int64_t last = static_cast<std::int64_t>(n - 1);
        constexpr int kSingleLookups = 2000;
        const double single_total_ms = best_ms(lookup_repeats, [&] {
            std::int64_t sum = 0;
            for (int i = 0; i < kSingleLookups; ++i)
                sum += mp[last].as_int64();
            g_sink += sum;
        });
        m.single_ns = single_total_ms * 1.0e6 / kSingleLookups;

        m.traverse_ms = best_ms(lookup_repeats, [&] {
            std::int64_t sum = 0;
            mp.for_each_integer(
                [&](std::variant<std::int64_t, std::uint64_t> key, decoded_item v) {
                    sum += v.value.int64_val;
                    if (std::holds_alternative<std::uint64_t>(key))
                        sum += static_cast<std::int64_t>(
                            std::get<std::uint64_t>(key) & 1u);
                });
            g_sink += sum;
        });

        dec.finish();
    }

    // 3) Heap footprint of one full decode + prefetch + lookup sweep.
    {
        heap_track_guard guard;
        std::int64_t sum = 0;
        {
            decoder dec(span);
            auto mp = dec.map();
            for (std::size_t i = 0; i < n; ++i)
                sum += mp[static_cast<std::int64_t>(i)].as_int64();
        }
        g_sink += sum;
        m.peak_bytes = g_peak_bytes - guard.live_before;
        m.leaked_bytes = g_live_bytes - guard.live_before;
    }

    return m;
}

// Every key and value is reachable through lookups and both traversals.
void verify_lookup_and_traversal(std::size_t n) {
    const auto bytes = encode_distinct_int_map(n);
    decoder dec(const_byte_span{bytes.data(), bytes.size()});
    {
        auto mp = dec.map();

        CHECK(mp.size() == n);

        const std::int64_t mid = static_cast<std::int64_t>(n / 2);
        const std::int64_t last = static_cast<std::int64_t>(n - 1);
        CHECK(mp[std::int64_t{0}].as_int64() == 0);
        CHECK(mp[mid].as_int64() == mid * 3);
        CHECK(mp[last].as_int64() == last * 3);

        std::vector<std::uint8_t> seen(n, 0);
        std::size_t count = 0;
        bool bad = false;
        mp.for_each_integer(
            [&](std::variant<std::int64_t, std::uint64_t> key, decoded_item v) {
                ++count;
                if (!std::holds_alternative<std::int64_t>(key)) {
                    bad = true;
                    return;
                }
                const std::int64_t k = std::get<std::int64_t>(key);
                if (k < 0 || static_cast<std::size_t>(k) >= n) {
                    bad = true;
                    return;
                }
                if (v.value.int64_val != k * 3) {
                    bad = true;
                    return;
                }
                ++seen[static_cast<std::size_t>(k)];
            });
        CHECK(count == n);
        CHECK_FALSE(bad);
        CHECK(std::all_of(seen.begin(), seen.end(),
                          [](std::uint8_t c) { return c == 1; }));

        std::size_t int_count = 0;
        mp.for_each_int([&](std::int64_t k, decoded_item v) {
            (void)k;
            (void)v;
            ++int_count;
        });
        CHECK(int_count == n);
    }

    CHECK_FALSE(dec.finish());
}

// A duplicate integer key at this size is flagged and only blocks that key.
void verify_duplicate_detection(std::size_t n) {
    const std::size_t dup_key = n / 2;
    const auto bytes = encode_dup_int_map(n, dup_key);
    decoder dec(const_byte_span{bytes.data(), bytes.size()});
    {
        auto mp = dec.map();   // prefetch must continue after the duplicate

        CHECK(mp[std::int64_t{0}].as_int64() == 0);
        CHECK(mp[static_cast<std::int64_t>(n - 1)].as_int64() ==
              static_cast<std::int64_t>(n - 1) * 3);

        bool threw = false;
        try {
            (void)mp[static_cast<std::int64_t>(dup_key)].as_int64();
        } catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::duplicate_label);
        }
        CHECK(threw);

        bool size_threw = false;
        try {
            (void)mp.size();
        } catch (const error& e) {
            size_threw = true;
            CHECK(e.code() == errc::duplicate_label);
        }
        CHECK(size_threw);
    }
    // The map scope is destroyed; finish() still reports the duplicate.
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

void run_size_benchmark(std::size_t n, int build_repeats, int lookup_repeats) {
    const auto m = measure_size(n, build_repeats, lookup_repeats);
    WARN("integer keys N=" << n
         << " | prefetch build=" << m.build_ms << " ms"
         << " | lookup sweep=" << m.sweep_ms << " ms"
         << " | single lookup=" << m.single_ns << " ns"
         << " | traversal=" << m.traverse_ms << " ms"
         << " | peak heap=" << (m.peak_bytes / 1024.0) << " KiB ("
         << (m.peak_bytes / n) << " B/key)"
         << " | leaked=" << m.leaked_bytes << " B");

    CHECK(m.leaked_bytes == 0);
    // Cache footprint stays within a sane per-key budget at every size.
    CHECK(m.peak_bytes <= 1024 * n + 4096);

    verify_lookup_and_traversal(n);
    verify_duplicate_detection(n);
}

} // namespace

TEST_CASE("R16: integer-key prefetch benchmark, 10 keys",
          "[bench][int_keys][R16]") {
    run_size_benchmark(10, 50, 20);
}

TEST_CASE("R16: integer-key prefetch benchmark, 100 keys",
          "[bench][int_keys][R16]") {
    run_size_benchmark(100, 20, 10);
}

TEST_CASE("R16: integer-key prefetch benchmark, 1000 keys",
          "[bench][int_keys][R16]") {
    run_size_benchmark(1000, 5, 3);
}

TEST_CASE("R16: integer-key prefetch benchmark, 10000 keys",
          "[bench][int_keys][R16]") {
    run_size_benchmark(10000, 3, 3);
}

TEST_CASE("R16: integer-key prefetch and lookup scale linearly 1k -> 10k",
          "[bench][int_keys][R16]") {
    // Use more lookup repeats so the short 1k sweep is not dominated by
    // scheduler jitter; the ratio thresholds still reject quadratic growth.
    const auto m1k = measure_size(1000, 5, 10);
    const auto m10k = measure_size(10000, 3, 10);

    const double build_ratio =
        m10k.build_ms / std::max(m1k.build_ms, 1e-9);
    const double sweep_ratio =
        m10k.sweep_ms / std::max(m1k.sweep_ms, 1e-9);
    const double single_ratio =
        m10k.single_ns / std::max(m1k.single_ns, 1e-9);

    WARN("scaling 1k -> 10k | prefetch build: " << m1k.build_ms << " -> "
         << m10k.build_ms << " ms (x" << build_ratio << ")"
         << " | lookup sweep: " << m1k.sweep_ms << " -> " << m10k.sweep_ms
         << " ms (x" << sweep_ratio << ")"
         << " | single lookup: " << m1k.single_ns << " -> " << m10k.single_ns
         << " ns (x" << single_ratio << ")");

    // 10x the keys: a linear cache costs ~10x, quadratic vectors cost ~100x.
    CHECK(build_ratio <= 25.0);
    CHECK(sweep_ratio <= 25.0);
    // One lookup must stay O(1); a linear scan grows ~10x with the key count.
    CHECK(single_ratio <= 4.0);

    // Memory grows linearly with the key count as well.
    CHECK(m10k.peak_bytes <= 24 * m1k.peak_bytes);
}

TEST_CASE("R16: INT64 and UINT64 labels with the same bits stay distinct at scale",
          "[bench][int_keys][R16]") {
    constexpr std::int64_t kI64Min = std::numeric_limits<std::int64_t>::min();
    constexpr std::uint64_t kSameBits =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1u;
    constexpr std::size_t kFill = 1000;

    dynamic_encoder enc;
    enc.open_map();
    for (std::size_t i = 0; i < kFill; ++i) {
        enc.add_int64(static_cast<std::int64_t>(i));
        enc.add_int64(static_cast<std::int64_t>(i) * 3);
    }
    enc.add_int64(kI64Min);   enc.add_int64(111);   // bits 0x8000000000000000
    enc.add_uint64(kSameBits); enc.add_int64(222);  // same bits, UINT64 label
    enc.add_uint64(std::numeric_limits<std::uint64_t>::max());
    enc.add_int64(333);
    enc.close_map();
    const auto bytes = enc.finish();

    decoder dec(bytes);
    {
        auto mp = dec.map();

        // No duplicate: 1000 filled keys + 3 distinct boundary labels.
        CHECK(mp.size() == kFill + 3);
        CHECK(mp[kI64Min].as_int64() == 111);
        CHECK(mp[std::int64_t{0}].as_int64() == 0);
        CHECK(mp[static_cast<std::int64_t>(kFill - 1)].as_int64() ==
              static_cast<std::int64_t>(kFill - 1) * 3);

        std::size_t signed_n = 0;
        std::size_t unsigned_n = 0;
        int64_t signed_min_val = 0;
        int64_t same_bits_val = 0;
        mp.for_each_integer(
            [&](std::variant<std::int64_t, std::uint64_t> key, decoded_item v) {
                if (std::holds_alternative<std::int64_t>(key)) {
                    ++signed_n;
                    if (std::get<std::int64_t>(key) == kI64Min)
                        signed_min_val = v.value.int64_val;
                } else {
                    ++unsigned_n;
                    if (std::get<std::uint64_t>(key) == kSameBits)
                        same_bits_val = v.value.int64_val;
                }
            });
        CHECK(signed_n == kFill + 1);
        CHECK(unsigned_n == 2);
        CHECK(signed_min_val == 111);
        CHECK(same_bits_val == 222);

        // Not a duplicate: the normal single-key lookup path is clean.
        CHECK_FALSE(dec.error_state());
    }
    CHECK_FALSE(dec.finish());
}
