/*
 * tests/test_numeric_contract.cpp
 *
 * R01 regression tests: both decode paths must expose the same numeric
 * conversion semantics.
 *
 * Confirmed design contract:
 *
 *   get_int64() / get_uint64()  -- "very loose", saturating conversion.
 *       Accept any numeric CBOR type. Integer sources use static_cast
 *       (two's-complement wrap). Floating-point sources are rounded half
 *       away from zero; NaN -> 0; +/-Inf and out-of-range values saturate
 *       to the target type's bounds. get_uint64 negative values that fit in
 *       int64_t wrap; values below INT64_MIN become 0.
 *
 *   get_double()  -- also "very loose": accepts double/float/int64/uint64
 *       and applies static_cast<double> (precision loss is allowed).
 *
 *   as_int64() / as_uint64() / as_double()  -- "strict", exact decoded type.
 *       Accept ONLY cbor_type::int64 / cbor_type::uint64 / cbor_type::double_v
 *       respectively and throw errc::unexpected_type (61) for every other
 *       decoded type.
 *
 * Every case runs with force_prefetch=true (cache) and force_prefetch=false
 * (lazy) and asserts the same result. Float-to-integer edge values are
 * deterministic: NaN -> 0, +/-Inf and out-of-range saturate to the target
 * type's bounds; get_uint64 negative values inside the int64 range wrap and
 * values below INT64_MIN become 0.
 *
 * These tests catch the pre-fix behavior where the non-prefetch get_* path
 * used QCBOR's checked Convert calls (throwing 69/70/76) while the cache used
 * saturating conversions, and where the non-prefetch as_* path delegated to
 * QCBOR's converting getters instead of enforcing an exact type check.
 *
 * Tag: [numeric_contract][R01]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <cmath>
#include <limits>
#include <type_traits>
using namespace qcborpp;

namespace {

struct conv_result {
    bool     threw = false;
    int      code = 0;   ///< errc value when threw
    int64_t  i = 0;
    uint64_t u = 0;
    double   d = 0.0;
    bool     is_double = false;
};

template <class EncodeFn, class ExtractFn>
conv_result run_map_case(bool prefetch, EncodeFn encfn, ExtractFn xfn) {
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        encfn(m);
    }
    auto data = enc.finish();

    decoder dec(data);
    dec.set_force_prefetch(prefetch);

    conv_result r;
    try {
        auto m = dec.map();
        auto v = xfn(m);
        using V = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<V, int64_t>)
            r.i = v;
        else if constexpr (std::is_same_v<V, uint64_t>)
            r.u = v;
        else {
            r.d = static_cast<double>(v);
            r.is_double = true;
        }
    } catch (const error& e) {
        r.threw = true;
        r.code = static_cast<int>(e.code());
    } catch (...) {
        r.threw = true;
        r.code = -1;
    }
    return r;
}

template <class AddFn, class ExtractFn>
conv_result run_array_case(bool prefetch, AddFn addfn, ExtractFn xfn) {
    uint8_t buf[256];
    encoder enc(byte_span{buf, sizeof(buf)});
    enc.open_array();
    addfn(enc);
    enc.close_array();
    auto data = enc.finish();

    decoder dec(data);
    dec.set_force_prefetch(prefetch);

    conv_result r;
    try {
        auto arr = dec.array();
        auto p = arr.next();
        auto v = xfn(p);
        using V = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<V, int64_t>)
            r.i = v;
        else if constexpr (std::is_same_v<V, uint64_t>)
            r.u = v;
        else {
            r.d = static_cast<double>(v);
            r.is_double = true;
        }
    } catch (const error& e) {
        r.threw = true;
        r.code = static_cast<int>(e.code());
    } catch (...) {
        r.threw = true;
        r.code = -1;
    }
    return r;
}

// ── encoders / extractors ──

auto set_int64(int64_t v) {
    return [v](auto& m) { m["v"] = v; };
}
auto set_uint64(uint64_t v) {
    return [v](auto& m) { m["v"] = v; };
}
auto set_double(double v) {
    return [v](auto& m) { m["v"] = v; };
}
auto set_string(const char* v) {
    return [v](auto& m) { m["v"] = v; };
}
auto set_bool(bool v) {
    return [v](auto& m) { m["v"] = v; };
}

const auto get_i64 = [](auto& m) { return m["v"].get_int64(); };
const auto get_u64 = [](auto& m) { return m["v"].get_uint64(); };
const auto get_dbl = [](auto& m) { return m["v"].get_double(); };
const auto as_i64  = [](auto& m) { return m["v"].as_int64(); };
const auto as_u64  = [](auto& m) { return m["v"].as_uint64(); };
const auto as_dbl  = [](auto& m) { return m["v"].as_double(); };

// ── assertions ──

template <class EncodeFn, class ExtractFn>
void expect_i64_both(int64_t expected, EncodeFn encfn, ExtractFn xfn) {
    for (bool prefetch : {true, false}) {
        auto r = run_map_case(prefetch, encfn, xfn);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(r.threw);
        CHECK(r.i == expected);
    }
}

template <class EncodeFn, class ExtractFn>
void expect_u64_both(uint64_t expected, EncodeFn encfn, ExtractFn xfn) {
    for (bool prefetch : {true, false}) {
        auto r = run_map_case(prefetch, encfn, xfn);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(r.threw);
        CHECK(r.u == expected);
    }
}

template <class EncodeFn, class ExtractFn>
void expect_double_both(double expected, EncodeFn encfn, ExtractFn xfn) {
    for (bool prefetch : {true, false}) {
        auto r = run_map_case(prefetch, encfn, xfn);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(r.threw);
        CHECK(r.is_double);
        CHECK(r.d == expected);
    }
}

template <class EncodeFn, class ExtractFn>
void expect_threw_both(errc expected, EncodeFn encfn, ExtractFn xfn) {
    for (bool prefetch : {true, false}) {
        auto r = run_map_case(prefetch, encfn, xfn);
        INFO("prefetch=" << prefetch);
        CHECK(r.threw);
        CHECK(r.code == static_cast<int>(expected));
    }
}

constexpr uint64_t U64_MAX = std::numeric_limits<uint64_t>::max();
constexpr uint64_t U64_2_POW_63 = 9223372036854775808ULL;   // 2^63

} // namespace

// ── get_int64: very loose, saturating conversion ──

TEST_CASE("R01: get_int64 converts uint64 in both modes",
          "[numeric_contract][R01]") {
    // static_cast<int64_t>(uint64) is implementation-defined but deterministic;
    // assert the exact value produced by the same cast the cache performs.
    expect_i64_both(static_cast<int64_t>(U64_MAX), set_uint64(U64_MAX), get_i64);
    expect_i64_both(static_cast<int64_t>(U64_2_POW_63),
                    set_uint64(U64_2_POW_63), get_i64);
}

TEST_CASE("R01: get_int64 converts in-range doubles in both modes",
          "[numeric_contract][R01]") {
    expect_i64_both(static_cast<int64_t>(std::llround(3.14)), set_double(3.14), get_i64);
    expect_i64_both(static_cast<int64_t>(std::llround(
                        static_cast<double>(std::numeric_limits<int64_t>::min()))),
                    set_double(static_cast<double>(std::numeric_limits<int64_t>::min())),
                    get_i64);
}

TEST_CASE("R01: get_int64 defines non-finite and out-of-range doubles",
          "[numeric_contract][R01]") {
    expect_i64_both(0, set_double(std::numeric_limits<double>::quiet_NaN()), get_i64);
    expect_i64_both(std::numeric_limits<int64_t>::max(),
                    set_double(std::numeric_limits<double>::infinity()), get_i64);
    expect_i64_both(std::numeric_limits<int64_t>::min(),
                    set_double(-std::numeric_limits<double>::infinity()), get_i64);
    expect_i64_both(std::numeric_limits<int64_t>::max(),
                    set_double(1e19), get_i64);                 // > INT64_MAX
    expect_i64_both(std::numeric_limits<int64_t>::max(),
                    set_double(9223372036854775808.0), get_i64); // 2^63
}

// ── get_uint64: very loose, saturating conversion ──

TEST_CASE("R01: get_uint64 converts int64 in both modes",
          "[numeric_contract][R01]") {
    expect_u64_both(static_cast<uint64_t>(int64_t(-1)), set_int64(-1), get_u64);
    expect_u64_both(static_cast<uint64_t>(std::numeric_limits<int64_t>::min()),
                    set_int64(std::numeric_limits<int64_t>::min()), get_u64);
    expect_u64_both(42, set_int64(42), get_u64);
}

TEST_CASE("R01: get_uint64 converts in-range doubles in both modes",
          "[numeric_contract][R01]") {
    expect_u64_both(3, set_double(3.0), get_u64);
    expect_u64_both(static_cast<uint64_t>(std::llround(-3.14)), set_double(-3.14), get_u64);
    expect_u64_both(1000000000000000000ULL, set_double(1e18), get_u64);
}

TEST_CASE("R01: get_uint64 defines non-finite and out-of-range doubles",
          "[numeric_contract][R01]") {
    expect_u64_both(0, set_double(std::numeric_limits<double>::quiet_NaN()), get_u64);
    expect_u64_both(U64_MAX,
                    set_double(std::numeric_limits<double>::infinity()), get_u64);
    expect_u64_both(0,
                    set_double(-std::numeric_limits<double>::infinity()), get_u64);
    expect_u64_both(10000000000000000000ULL, set_double(1e19), get_u64);
    expect_u64_both(U64_2_POW_63, set_double(9223372036854775808.0), get_u64);
    expect_u64_both(U64_MAX, set_double(2e19), get_u64);        // > 2^64
    expect_u64_both(0, set_double(-1e19), get_u64);             // < INT64_MIN
}

TEST_CASE("R01: get_int64/get_uint64 reject non-numeric types with 61",
          "[numeric_contract][R01]") {
    expect_threw_both(errc::unexpected_type, set_string("x"), get_i64);
    expect_threw_both(errc::unexpected_type, set_string("x"), get_u64);
}

// ── get_double: loose numeric conversion ──

TEST_CASE("R01: get_double converts integer types identically in both modes",
          "[numeric_contract][R01]") {
    expect_double_both(42.0, set_int64(42), get_dbl);
    expect_double_both(-1.0, set_int64(-1), get_dbl);
    expect_double_both(static_cast<double>(std::numeric_limits<int64_t>::min()),
                       set_int64(std::numeric_limits<int64_t>::min()), get_dbl);
    expect_double_both(static_cast<double>(U64_MAX), set_uint64(U64_MAX), get_dbl);
    expect_double_both(static_cast<double>(U64_2_POW_63),
                       set_uint64(U64_2_POW_63), get_dbl);
}

TEST_CASE("R01: get_double preserves double values and NaN/Inf",
          "[numeric_contract][R01]") {
    expect_double_both(3.14, set_double(3.14), get_dbl);

    for (bool prefetch : {true, false}) {
        auto nan = run_map_case(prefetch,
            set_double(std::numeric_limits<double>::quiet_NaN()), get_dbl);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(nan.threw);
        CHECK(nan.is_double);
        CHECK(std::isnan(nan.d));

        auto pinf = run_map_case(prefetch,
            set_double(std::numeric_limits<double>::infinity()), get_dbl);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(pinf.threw);
        CHECK(pinf.is_double);
        CHECK(std::isinf(pinf.d));
        CHECK(pinf.d > 0.0);

        auto ninf = run_map_case(prefetch,
            set_double(-std::numeric_limits<double>::infinity()), get_dbl);
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(ninf.threw);
        CHECK(ninf.is_double);
        CHECK(std::isinf(ninf.d));
        CHECK(ninf.d < 0.0);
    }
}

TEST_CASE("R01: get_double rejects non-numeric types with 61",
          "[numeric_contract][R01]") {
    expect_threw_both(errc::unexpected_type, set_string("x"), get_dbl);
    expect_threw_both(errc::unexpected_type, set_bool(true), get_dbl);
}

// ── as_*: strict, exact decoded type ──

TEST_CASE("R01: as_int64 is strict in both modes",
          "[numeric_contract][R01]") {
    // uint64 is a different decoded type. A uint64 value can never be a
    // successful int64 cast under the exact-type rule.
    expect_threw_both(errc::unexpected_type, set_uint64(U64_MAX), as_i64);
    expect_i64_both(42, set_int64(42), as_i64);
}

TEST_CASE("R01: as_uint64 is strict in both modes",
          "[numeric_contract][R01]") {
    // CBOR major type 0 values <= INT64_MAX are decoded as INT64 by QCBOR,
    // so they must be rejected by the exact-type getter and read via get_uint64.
    expect_threw_both(errc::unexpected_type, set_int64(42), as_u64);
    expect_threw_both(errc::unexpected_type, set_int64(-5), as_u64);
    expect_u64_both(U64_MAX, set_uint64(U64_MAX), as_u64);
}

TEST_CASE("R01: as_double is strict in both modes",
          "[numeric_contract][R01]") {
    expect_threw_both(errc::unexpected_type, set_int64(42), as_dbl);
    expect_threw_both(errc::unexpected_type, set_uint64(U64_MAX), as_dbl);
    expect_threw_both(errc::unexpected_type, set_string("x"), as_dbl);
    expect_double_both(3.14, set_double(3.14), as_dbl);
}

// ── guards: ordinary conversions stay unchanged ──

TEST_CASE("R01: in-range conversions are unchanged in both modes",
          "[numeric_contract][R01]") {
    expect_i64_both(-1, set_int64(-1), get_i64);
    expect_u64_both(42, set_int64(42), get_u64);
    expect_u64_both(U64_MAX, set_uint64(U64_MAX), as_u64);
    expect_i64_both(42, set_int64(42), as_i64);
}

// ── array path: scalars are always cached; it is the conversion reference ──

TEST_CASE("R01: array scalar get_* uses the same conversions",
          "[numeric_contract][R01]") {
    for (bool prefetch : {true, false}) {
        auto i = run_array_case(prefetch,
            [](encoder& e) { e.add_uint64(U64_MAX); },
            [](const item_proxy& p) { return p.get_int64(); });
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(i.threw);
        CHECK(i.i == static_cast<int64_t>(U64_MAX));

        auto u = run_array_case(prefetch,
            [](encoder& e) { e.add_double(-3.14); },
            [](const item_proxy& p) { return p.get_uint64(); });
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(u.threw);
        CHECK(u.u == static_cast<uint64_t>(std::llround(-3.14)));

        auto ok = run_array_case(prefetch,
            [](encoder& e) { e.add_double(3.0); },
            [](const item_proxy& p) { return p.get_uint64(); });
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(ok.threw);
        CHECK(ok.u == 3);

        auto d = run_array_case(prefetch,
            [](encoder& e) { e.add_uint64(U64_MAX); },
            [](const item_proxy& p) { return p.get_double(); });
        INFO("prefetch=" << prefetch);
        CHECK_FALSE(d.threw);
        CHECK(d.is_double);
        CHECK(d.d == static_cast<double>(U64_MAX));
    }
}

TEST_CASE("R01: array scalar as_* stays strict",
          "[numeric_contract][R01]") {
    for (bool prefetch : {true, false}) {
        auto r = run_array_case(prefetch,
            [](encoder& e) { e.add_int64(42); },
            [](const item_proxy& p) { return p.as_uint64(); });
        INFO("prefetch=" << prefetch);
        CHECK(r.threw);
        CHECK(r.code == static_cast<int>(errc::unexpected_type));
    }
}
