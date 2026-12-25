/*
 * tests/test_int_key_iteration.cpp
 *
 * R10 regression tests: integer-keyed iteration must represent the full CBOR
 * integer key space (INT64 and UINT64 labels) instead of folding UINT64 keys
 * into int64_t.
 *
 * Covered:
 *   - for_each_int() visits INT64_MIN / -1 / INT64_MAX with exact signed keys
 *   - for_each_int() on a map containing a UINT64 key beyond INT64_MAX throws
 *     errc::int_overflow instead of fabricating a negative signed key
 *   - typed traversal (for_each_integer) hands out
 *     std::variant<int64_t, uint64_t> keys covering INT64_MIN, -1, INT64_MAX,
 *     INT64_MAX + 1 and UINT64_MAX exactly once each
 *   - existing signed lookups (m[-1], m[INT64_MIN], ...) and size() unchanged
 *
 * Tag: [int_iter][R10]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace qcborpp;

namespace {

constexpr int64_t  kI64Min  = std::numeric_limits<int64_t>::min();
constexpr int64_t  kI64Max  = std::numeric_limits<int64_t>::max();
constexpr uint64_t kAboveMax = static_cast<uint64_t>(kI64Max) + 1u;
constexpr uint64_t kU64Max  = std::numeric_limits<uint64_t>::max();

// Map with the five boundary keys:
//   INT64_MIN -> 1, -1 -> 2, INT64_MAX -> 3,
//   INT64_MAX + 1 -> 4, UINT64_MAX -> 5
const_byte_span make_boundary_int_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_int64(kI64Min);    enc.add_int64(1);
    enc.add_int64(-1);         enc.add_int64(2);
    enc.add_int64(kI64Max);    enc.add_int64(3);
    enc.add_uint64(kAboveMax); enc.add_int64(4);
    enc.add_uint64(kU64Max);   enc.add_int64(5);
    enc.close_map();
    return enc.finish();
}

// Detect the typed integer-key traversal without breaking the pre-fix build:
// the method does not exist yet, so call it only through if constexpr.
template <typename M, typename = void>
struct has_for_each_integer : std::false_type {};

template <typename M>
struct has_for_each_integer<M, std::void_t<
    decltype(std::declval<M&>().for_each_integer(
        std::declval<void(*)(std::variant<int64_t, uint64_t>, decoded_item)>()))>>
    : std::true_type {};

// Only instantiated when the typed traversal exists (called from the
// if-constexpr-true branch; the missing-API build never instantiates it).
template <typename M>
void check_typed_integer_iteration(M& m) {
    using key_t = std::variant<int64_t, uint64_t>;
    std::vector<std::pair<key_t, int64_t>> seen;
    auto& ret = m.for_each_integer([&](key_t key, decoded_item val) {
        seen.emplace_back(key, val.value.int64_val);
    });
    CHECK(&ret == &m);

    REQUIRE(seen.size() == 5);
    auto has = [&](key_t k, int64_t v) {
        return std::find(seen.begin(), seen.end(),
                         std::make_pair(k, v)) != seen.end();
    };
    CHECK(has(key_t{std::in_place_index<0>, kI64Min}, 1));
    CHECK(has(key_t{std::in_place_index<0>, -1}, 2));
    CHECK(has(key_t{std::in_place_index<0>, kI64Max}, 3));
    CHECK(has(key_t{std::in_place_index<1>, kAboveMax}, 4));
    CHECK(has(key_t{std::in_place_index<1>, kU64Max}, 5));

    // Every key keeps its CBOR label type: three int64_t keys and two
    // uint64_t keys beyond INT64_MAX.
    int signed_n = 0;
    int unsigned_n = 0;
    for (const auto& kv : seen) {
        if (std::holds_alternative<int64_t>(kv.first)) ++signed_n;
        else ++unsigned_n;
    }
    CHECK(signed_n == 3);
    CHECK(unsigned_n == 2);
}

} // namespace

TEST_CASE("R10: signed integer-key iteration handles representable boundary keys",
          "[int_iter][R10]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_int64(kI64Min); enc.add_int64(1);
    enc.add_int64(-1);      enc.add_int64(2);
    enc.add_int64(kI64Max); enc.add_int64(3);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 3);
            // Existing signed lookup API stays intact.
            CHECK(m[kI64Min].as_int64() == 1);
            CHECK(m[-1].as_int64() == 2);
            CHECK(m[kI64Max].as_int64() == 3);

            std::vector<std::pair<int64_t, int64_t>> seen;
            m.for_each_int([&](int64_t key, decoded_item val) {
                seen.emplace_back(key, val.value.int64_val);
            });
            REQUIRE(seen.size() == 3);
            auto has = [&](int64_t k, int64_t v) {
                return std::find(seen.begin(), seen.end(),
                                 std::make_pair(k, v)) != seen.end();
            };
            CHECK(has(kI64Min, 1));
            CHECK(has(-1, 2));
            CHECK(has(kI64Max, 3));
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R10: for_each_int reports overflow for unsigned keys beyond int64",
          "[int_iter][R10]") {
    dynamic_encoder enc;
    const auto data = make_boundary_int_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 5);
            // Signed lookups keep working even with unsigned keys present.
            CHECK(m[-1].as_int64() == 2);
            CHECK(m[kI64Min].as_int64() == 1);
            CHECK(m[kI64Max].as_int64() == 3);

            bool threw = false;
            std::vector<std::pair<int64_t, int64_t>> seen;
            try {
                m.for_each_int([&](int64_t key, decoded_item val) {
                    seen.emplace_back(key, val.value.int64_val);
                });
            } catch (const error& e) {
                threw = true;
                CHECK(e.code() == errc::int_overflow);
            }
            CHECK(threw);

            // Never fabricate a signed key: every reported pair must be one
            // of the real signed entries; values 4 and 5 (the UINT64 keys)
            // must never show up under a negative signed key.
            for (const auto& kv : seen) {
                INFO("reported key=" << kv.first << " value=" << kv.second);
                const bool real_signed =
                    (kv.first == kI64Min && kv.second == 1) ||
                    (kv.first == -1      && kv.second == 2) ||
                    (kv.first == kI64Max && kv.second == 3);
                CHECK(real_signed);
            }
        }
        CHECK_FALSE(dec.finish());
    }

    // Minimal reproduction: {-1:1, UINT64_MAX:2}.
    {
        dynamic_encoder e2;
        e2.open_map();
        e2.add_int64(-1);       e2.add_int64(1);
        e2.add_uint64(kU64Max); e2.add_int64(2);
        e2.close_map();
        const auto d2 = e2.finish();

        for (bool prefetch : {true, false}) {
            INFO("minimal repro force_prefetch=" << prefetch);
            decoder dec(d2);
            dec.set_force_prefetch(prefetch);
            {
                auto m = dec.map();
                CHECK(m.size() == 2);
                CHECK(m[-1].as_int64() == 1);

                bool threw = false;
                bool saw_negative_alias = false;
                try {
                    m.for_each_int([&](int64_t key, decoded_item val) {
                        if (key == -1 && val.value.int64_val == 2)
                            saw_negative_alias = true;
                    });
                } catch (const error& e) {
                    threw = true;
                    CHECK(e.code() == errc::int_overflow);
                }
                CHECK(threw);
                CHECK_FALSE(saw_negative_alias);
            }
            CHECK_FALSE(dec.finish());
        }
    }
}

TEST_CASE("R10: typed integer-key traversal exposes full int64/uint64 keys",
          "[int_iter][R10]") {
    dynamic_encoder enc;
    const auto data = make_boundary_int_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            if constexpr (has_for_each_integer<map_scope>::value) {
                check_typed_integer_iteration(m);
            } else {
                FAIL("map_scope::for_each_integer() taking "
                     "(std::variant<int64_t, uint64_t>, decoded_item) is missing");
            }
        }
        CHECK_FALSE(dec.finish());
    }
}
