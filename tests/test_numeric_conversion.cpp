/*
 * tests/test_numeric_conversion.cpp
 *
 * Boundary / edge-case tests for item_proxy numeric conversions.
 * get_int64 / get_uint64 are loose saturating getters: integer conversions
 * use static_cast and wrap; float conversions use llround, NaN -> 0, and
 * out-of-range values saturate (get_uint64 negatives in int64 range wrap).
 * as_int64 / as_uint64 / as_double are strict exact-type getters (61 on a
 * decoded-type mismatch). Values below exercise overflow, wrap-around,
 * NaN/Inf and precision loss. Cross-mode (prefetch vs lazy) parity lives in
 * test_numeric_contract.cpp.
 *
 * Tag: [numeric_convert]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <cmath>
#include <limits>
using namespace qcborpp;

// ── helpers ──

static const_byte_span encode_one(uint8_t* buf, size_t sz, const char* key, int64_t v) {
    encoder enc(byte_span{buf, sz});
    { auto m = enc.map();  m[key] = v; }
    return enc.finish();
}
static const_byte_span encode_one(uint8_t* buf, size_t sz, const char* key, uint64_t v) {
    encoder enc(byte_span{buf, sz});
    { auto m = enc.map();  m[key] = v; }
    return enc.finish();
}
static const_byte_span encode_one(uint8_t* buf, size_t sz, const char* key, double v) {
    encoder enc(byte_span{buf, sz});
    { auto m = enc.map();  m[key] = v; }
    return enc.finish();
}
static const_byte_span encode_one(uint8_t* buf, size_t sz, const char* key, float v) {
    encoder enc(byte_span{buf, sz});
    { auto m = enc.map();  m[key] = v; }   // float → encoder trips to float wire when small
    return enc.finish();
}

// Encode a float without preferred encoding to force float32 wire
static const_byte_span encode_float_no_preferred(uint8_t* buf, size_t sz, float v) {
    encoder enc(byte_span{buf, sz});
    enc.open_map();
    enc.add_text("val");
    enc.add_float_no_preferred(v);
    enc.close_map();
    return enc.finish();
}

// ===== get_int64 — boundary =====

TEST_CASE("get_int64: from UINT64_MAX wraps", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", UINT64_MAX);
    decoder dec(data);
    {
        auto m = dec.map();
        int64_t v = m["v"].get_int64();
        // Loose contract: static_cast<int64_t>(uint64_t). The result is
        // implementation-defined but must follow the cast, not QCBOR's
        // range check.
        CHECK(v == static_cast<int64_t>(UINT64_MAX));
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_uint64: from negative int64 wraps", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", int64_t(-1));
    decoder dec(data);
    {
        auto m = dec.map();
        uint64_t v = m["v"].get_uint64();
        // Loose contract: static_cast<uint64_t>(int64_t) wraps.
        CHECK(v == static_cast<uint64_t>(int64_t(-1)));
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_int64: from NaN maps to 0", "[numeric_convert]") {
    uint8_t buf[128];
    double nan = std::numeric_limits<double>::quiet_NaN();
    auto data = encode_one(buf, sizeof(buf), "v", nan);
    decoder dec(data);
    {
        auto m = dec.map();
        // Defined edge rule: NaN -> 0.
        CHECK(m["v"].get_int64() == 0);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_int64: from +Inf saturates to INT64_MAX", "[numeric_convert]") {
    uint8_t buf[128];
    double inf = std::numeric_limits<double>::infinity();
    auto data = encode_one(buf, sizeof(buf), "v", inf);
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["v"].get_int64() == std::numeric_limits<int64_t>::max());
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_int64: from -Inf saturates to INT64_MIN", "[numeric_convert]") {
    uint8_t buf[128];
    double ninf = -std::numeric_limits<double>::infinity();
    auto data = encode_one(buf, sizeof(buf), "v", ninf);
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["v"].get_int64() == std::numeric_limits<int64_t>::min());
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_uint64: from negative double wraps", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", -3.14);
    decoder dec(data);
    {
        auto m = dec.map();
        uint64_t v = m["v"].get_uint64();
        // Loose contract: static_cast<uint64_t>(std::llround(-3.14)).
        CHECK(v == static_cast<uint64_t>(std::llround(-3.14)));
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_int64: from float converts", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_float_no_preferred(buf, sizeof(buf), 42.0f);
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["val"].get_int64() == 42);
    }
    REQUIRE_FALSE(dec.finish());
}

// ===== get_double — boundary =====

TEST_CASE("get_double: from UINT64_MAX loses precision", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", UINT64_MAX);
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["v"].get_double();
        // UINT64_MAX = 2^64 - 1, not exactly representable in double (> 2^53).
        // Nearest IEEE 754 double is exactly 2^64 (exponent=64, mantissa=0).
        // static_cast<uint64_t>(2^64) is UB — behaviour differs across
        // architectures (x86 wraps, ARM saturates). Compare the double value
        // directly: it must equal the IEEE 754 rounding of UINT64_MAX (i.e.
        // 2^64), which proves the original integer value was not preserved.
        CHECK(d > 0.0);
        CHECK(d == static_cast<double>(UINT64_MAX)); // rounds to 2^64
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_double: from INT64_MIN preserves sign", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", std::numeric_limits<int64_t>::min());
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["v"].get_double();
        CHECK(d < 0.0);
        CHECK(std::abs(d - static_cast<double>(std::numeric_limits<int64_t>::min())) < 1e10);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_double: from float converts", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_float_no_preferred(buf, sizeof(buf), 3.14f);
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["val"].get_double();
        CHECK(std::abs(d - 3.14) < 1e-4);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_double: NaN round-trips", "[numeric_convert]") {
    uint8_t buf[128];
    double nan = std::numeric_limits<double>::quiet_NaN();
    auto data = encode_one(buf, sizeof(buf), "v", nan);
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["v"].get_double();
        CHECK(std::isnan(d));
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_double: +Inf round-trips", "[numeric_convert]") {
    uint8_t buf[128];
    double inf = std::numeric_limits<double>::infinity();
    auto data = encode_one(buf, sizeof(buf), "v", inf);
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["v"].get_double();
        CHECK(std::isinf(d));
        CHECK(d > 0.0);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_double: -Inf round-trips", "[numeric_convert]") {
    uint8_t buf[128];
    double ninf = -std::numeric_limits<double>::infinity();
    auto data = encode_one(buf, sizeof(buf), "v", ninf);
    decoder dec(data);
    {
        auto m = dec.map();
        double d = m["v"].get_double();
        CHECK(std::isinf(d));
        CHECK(d < 0.0);
    }
    REQUIRE_FALSE(dec.finish());
}

// ===== as_* — strict exact-type rejection =====

TEST_CASE("as_int64: rejects uint64 (strict exact type, 61)", "[numeric_convert]") {
    uint8_t buf[128];
    // Must be > INT64_MAX so QCBOR encodes as uint64, not normalized to int64
    auto data = encode_one(buf, sizeof(buf), "v", UINT64_MAX);
    decoder dec(data);
    auto m = dec.map();
    try {
        (void)m["v"].as_int64();
        FAIL("as_int64 must reject a uint64-typed item");
    } catch (const error& e) {
        CHECK(e.code() == errc::unexpected_type);
    }
}

TEST_CASE("as_double: accepts double value", "[numeric_convert]") {
    // QCBOR transparently promotes float to double — we cannot test float rejection.
    // Verify as_double() succeeds with actual double input instead.
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", 3.14);
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["v"].as_double() == 3.14);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("as_uint64: rejects int64 (strict exact type, 61)", "[numeric_convert]") {
    // Exact-type getter: an int64-typed item is not uint64, even when the
    // value is non-negative. Negative values are used here to keep the case
    // in the int64 domain.
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", int64_t(-5));
    decoder dec(data);
    auto m = dec.map();
    try {
        (void)m["v"].as_uint64();
        FAIL("as_uint64 must reject an int64-typed item");
    } catch (const error& e) {
        CHECK(e.code() == errc::unexpected_type);
    }
}

// ===== get_or / try_get — boundary silent fallback =====

TEST_CASE("get_or: type mismatch returns default not via conversion", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", int64_t(100));
    decoder dec(data);
    {
        auto m = dec.map();
        // get_or<double> with int64 item → cross-numeric convert, not default
        CHECK(m["v"].get_or(0.0) == 100.0);
        // get_or<int64_t> with string → type mismatch → returns default
        uint8_t b2[128];
        encoder enc(byte_span{b2, sizeof(b2)});
        {
            auto mx = enc.map();
            mx["name"] = "Niels";
        }
        decoder dec2(enc.finish());
        auto m2 = dec2.map();
        CHECK(m2["name"].get_or(int64_t(-1)) == -1);
    }
    REQUIRE_FALSE(dec.finish());
}

// ===== get_uint64 — 0 and max =====

TEST_CASE("get_uint64: from unsigned zero (decoded as INT64)", "[numeric_convert]") {
    uint8_t buf[128];
    // QCBOR normalizes CBOR major type 0 zero to INT64, so this exercises the
    // int64 branch of the loose getter.
    auto data = encode_one(buf, sizeof(buf), "v", uint64_t(0));
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["v"].get_uint64() == 0);
    }
    REQUIRE_FALSE(dec.finish());
}

TEST_CASE("get_uint64: from int64 0", "[numeric_convert]") {
    uint8_t buf[128];
    auto data = encode_one(buf, sizeof(buf), "v", int64_t(0));
    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(m["v"].get_uint64() == 0);
    }
    REQUIRE_FALSE(dec.finish());
}
