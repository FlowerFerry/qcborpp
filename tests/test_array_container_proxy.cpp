/*
 * tests/test_array_container_proxy.cpp
 *
 * R07 regression tests: array element proxies must validate their type before
 * entering a container, a container proxy may be consumed only once, and
 * next() must not hand out another item while a container proxy is pending.
 *
 * Covered:
 *   - scalar proxies from array_scope::next() reject as_map()/as_array()
 *     instead of entering the following container
 *   - wrong container kind is rejected without consuming the proxy
 *   - a container proxy cannot be entered a second time and does not eat the
 *     next container in the array
 *   - next() rejects a new item while a container proxy is still pending and
 *     consumed_ does not inflate (indefinite array size stays correct)
 *   - definite and indefinite arrays
 *   - unknown tags on container elements and on a map container value
 *   - prefetched map proxies also validate cached scalar/container type
 *
 * Rejected operations throw errc::unexpected_type (61), the library's
 * existing code for invalid API usage, without poisoning decoder state.
 *
 * Tag: [array_proxy][R07]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>

using namespace qcborpp;

namespace {

template <class F>
void expect_code(errc code, F&& f) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        INFO("got error code " << (int)e.code());
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

// [1, [2], 3]
const uint8_t kDefArrOfArr[]   = {0x83, 0x01, 0x81, 0x02, 0x03};
const uint8_t kIndefArrOfArr[] = {0x9F, 0x01, 0x81, 0x02, 0x03, 0xFF};

// [1, {"x":2}, 3]
const uint8_t kDefArrOfMap[]   = {0x83, 0x01, 0xA1, 0x61, 'x', 0x02, 0x03};
const uint8_t kIndefArrOfMap[] = {0x9F, 0x01, 0xA1, 0x61, 'x', 0x02, 0x03, 0xFF};

// [[2], {"x":3}, 9]
const uint8_t kDefKinds[]   = {0x83, 0x81, 0x02, 0xA1, 0x61, 'x', 0x03, 0x09};
const uint8_t kIndefKinds[] = {0x9F, 0x81, 0x02, 0xA1, 0x61, 'x', 0x03, 0x09, 0xFF};

// [[1], [2], 3]
const uint8_t kDefTwoArr[]   = {0x83, 0x81, 0x01, 0x81, 0x02, 0x03};
const uint8_t kIndefTwoArr[] = {0x9F, 0x81, 0x01, 0x81, 0x02, 0x03, 0xFF};

// [[1], 2] indefinite: two real elements, first is a container.
const uint8_t kIndefOneArrScalar[] = {0x9F, 0x81, 0x01, 0x02, 0xFF};

// [999([1]), 2]
const uint8_t kDefTaggedArr[]   = {0x82, 0xD9, 0x03, 0xE7, 0x81, 0x01, 0x02};
const uint8_t kIndefTaggedArr[] = {0x9F, 0xD9, 0x03, 0xE7, 0x81, 0x01, 0x02, 0xFF};

// [999({"k":1}), 2]
const uint8_t kDefTaggedMap[]   = {0x82, 0xD9, 0x03, 0xE7,
                                   0xA1, 0x61, 'k', 0x01, 0x02};
const uint8_t kIndefTaggedMap[] = {0x9F, 0xD9, 0x03, 0xE7,
                                   0xA1, 0x61, 'k', 0x01, 0x02, 0xFF};

// {"tagged": 999([1])}
const uint8_t kMapTaggedContainer[] = {
    0xA1, 0x66, 't','a','g','g','e','d',
    0xD9, 0x03, 0xE7, 0x81, 0x01
};

} // namespace

TEST_CASE("R07: scalar proxies reject container entry without consuming",
          "[array_proxy][R07]") {
    // [1, [2], 3]
    auto check_arr = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto first = a.next();
            REQUIRE(first.is_resolved());
            CHECK(int64_t{first} == 1);

            expect_code(errc::unexpected_type, [&] { (void)first.as_array(); });
            expect_code(errc::unexpected_type, [&] { (void)first.as_map(); });
            CHECK(!dec.error_state());      // rejected entry must not poison
            CHECK(int64_t{first} == 1);     // cached scalar still readable

            // The following array is still unconsumed.
            auto nested = a.next();
            {
                auto inner = nested.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 2);
            }
            CHECK(int64_t{a.next()} == 3);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check_arr(kDefArrOfArr, sizeof(kDefArrOfArr));
    check_arr(kIndefArrOfArr, sizeof(kIndefArrOfArr));

    // [1, {"x":2}, 3]
    auto check_map = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto first = a.next();
            REQUIRE(first.is_resolved());
            CHECK(int64_t{first} == 1);

            expect_code(errc::unexpected_type, [&] { (void)first.as_map(); });
            expect_code(errc::unexpected_type, [&] { (void)first.as_array(); });
            CHECK(!dec.error_state());

            auto nested = a.next();
            {
                auto inner = nested.as_map();
                CHECK(int64_t{inner["x"]} == 2);
            }
            CHECK(int64_t{a.next()} == 3);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check_map(kDefArrOfMap, sizeof(kDefArrOfMap));
    check_map(kIndefArrOfMap, sizeof(kIndefArrOfMap));
}

TEST_CASE("R07: container proxies reject the wrong container kind",
          "[array_proxy][R07]") {
    // [[2], {"x":3}, 9]
    auto check = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();

            auto arr_proxy = a.next();
            REQUIRE(!arr_proxy.is_resolved());
            expect_code(errc::unexpected_type, [&] { (void)arr_proxy.as_map(); });
            CHECK(!dec.error_state());
            {
                // Rejected as_map() did not consume the array proxy.
                auto inner = arr_proxy.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 2);
            }

            auto map_proxy = a.next();
            expect_code(errc::unexpected_type, [&] { (void)map_proxy.as_array(); });
            CHECK(!dec.error_state());
            {
                auto inner = map_proxy.as_map();
                CHECK(int64_t{inner["x"]} == 3);
            }

            CHECK(int64_t{a.next()} == 9);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check(kDefKinds, sizeof(kDefKinds));
    check(kIndefKinds, sizeof(kIndefKinds));
}

TEST_CASE("R07: a container proxy can be entered only once",
          "[array_proxy][R07]") {
    // [[1], [2], 3]
    auto check = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto p = a.next();
            {
                auto inner = p.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 1);
            }

            expect_code(errc::unexpected_type, [&] { (void)p.as_array(); });
            expect_code(errc::unexpected_type, [&] { (void)p.as_map(); });
            CHECK(!dec.error_state());

            // The next container is still available through a fresh proxy.
            auto q = a.next();
            {
                auto inner = q.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 2);
            }
            CHECK(int64_t{a.next()} == 3);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check(kDefTwoArr, sizeof(kDefTwoArr));
    check(kIndefTwoArr, sizeof(kIndefTwoArr));
}

TEST_CASE("R07: next() rejects another item while a container proxy is pending",
          "[array_proxy][R07]") {
    // [[1], [2], 3]
    auto check = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto p = a.next();               // pending container proxy

            expect_code(errc::unexpected_type, [&] { (void)a.next(); });
            expect_code(errc::unexpected_type, [&] { (void)a.next(); });
            CHECK(a.consumed() == 1);        // rejected calls do not inflate
            CHECK(!dec.error_state());

            {
                auto inner = p.as_array();   // pending proxy still consumable
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 1);
            }
            auto q = a.next();
            {
                auto inner = q.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 2);
            }
            CHECK(int64_t{a.next()} == 3);
            CHECK(a.consumed() == 3);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check(kDefTwoArr, sizeof(kDefTwoArr));
    check(kIndefTwoArr, sizeof(kIndefTwoArr));
}

TEST_CASE("R07: pending containers no longer inflate indefinite array size",
          "[array_proxy][R07]") {
    // [[1], 2] indefinite: next() is rejected while [1] is pending.
    decoder dec(const_byte_span{kIndefOneArrScalar, sizeof(kIndefOneArrScalar)});
    {
        auto a = dec.array();
        auto p = a.next();
        for (int i = 0; i < 5; ++i)
            expect_code(errc::unexpected_type, [&] { (void)a.next(); });
        CHECK(a.consumed() == 1);

        {
            auto inner = p.as_array();
            REQUIRE(inner.size() == 1);
            CHECK(int64_t{inner.next()} == 1);
        }
        CHECK(int64_t{a.next()} == 2);
        CHECK(a.consumed() == 2);
        CHECK(a.done());
        CHECK(a.size_known());
        CHECK(a.size() == 2);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R07: tagged container elements still enter and validate",
          "[array_proxy][R07]") {
    // [999([1]), 2]
    auto check_arr = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto p = a.next();
            CHECK(p.is_tag());
            CHECK(p.tag_number() == 999);
            CHECK_FALSE(p.is_resolved());
            expect_code(errc::unexpected_type, [&] { (void)p.as_map(); });
            CHECK(!dec.error_state());
            {
                auto inner = p.as_array();
                REQUIRE(inner.size() == 1);
                CHECK(int64_t{inner.next()} == 1);
            }
            CHECK(int64_t{a.next()} == 2);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check_arr(kDefTaggedArr, sizeof(kDefTaggedArr));
    check_arr(kIndefTaggedArr, sizeof(kIndefTaggedArr));

    // [999({"k":1}), 2]
    auto check_map = [](const uint8_t* d, size_t n) {
        decoder dec(const_byte_span{d, n});
        {
            auto a = dec.array();
            auto p = a.next();
            CHECK(p.is_tag());
            CHECK(p.tag_number() == 999);
            CHECK_FALSE(p.is_resolved());
            expect_code(errc::unexpected_type, [&] { (void)p.as_array(); });
            CHECK(!dec.error_state());
            {
                auto inner = p.as_map();
                CHECK(int64_t{inner["k"]} == 1);
            }
            CHECK(int64_t{a.next()} == 2);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    };
    check_map(kDefTaggedMap, sizeof(kDefTaggedMap));
    check_map(kIndefTaggedMap, sizeof(kIndefTaggedMap));

    // {"tagged": 999([1])} in both prefetch modes.
    for (bool pf : {true, false}) {
        INFO("force_prefetch=" << pf);
        decoder dec(const_byte_span{kMapTaggedContainer,
                                    sizeof(kMapTaggedContainer)});
        dec.set_force_prefetch(pf);
        {
            auto m = dec.map();
            auto inner = m["tagged"].as_array();
            REQUIRE(inner.size() == 1);
            CHECK(int64_t{inner.next()} == 1);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("chained map lookup consumes exactly one array element",
          "[array_proxy][chained_lookup]") {
    // [1, {"x": 2}, {3: 4}]
    const uint8_t data[] = {0x83, 1, 0xA1, 0x61, 'x', 2, 0xA1, 3, 4};
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto a = dec.array();
        auto scalar = a.next();
        expect_code(errc::unexpected_type, [&] { (void)scalar["x"]; });
        auto first = a.next();
        auto copy = first;
        CHECK(first["x"].as_int64() == 2);
        expect_code(errc::unexpected_type, [&] { (void)copy.type(); });
        expect_code(errc::unexpected_type, [&] { (void)copy.tag_number(); });
        expect_code(errc::unexpected_type, [&] { (void)copy[3]; });
        CHECK(a.next()[3].as_int64() == 4);
        CHECK(a.done());
        CHECK_FALSE(dec.error_state());
    }
    CHECK_FALSE(dec.finish());
}

TEST_CASE("scalar lookups on an array's pending container leave its header intact",
          "[array_proxy][get_or]") {
    decoder dec{const_byte_span{kIndefOneArrScalar, sizeof(kIndefOneArrScalar)}};
    {
        auto a = dec.array();
        auto p = a.next();
        SECTION("numeric fallback") { CHECK(p.get_or(-1) == -1); }
        SECTION("text") { expect_code(errc::unexpected_type, [&] { p.as_string(); }); }
        SECTION("bytes") { expect_code(errc::unexpected_type, [&] { p.as_bytes(); }); }
        SECTION("bool") { expect_code(errc::unexpected_type, [&] { p.as_bool(); }); }
        SECTION("date") { expect_code(errc::unexpected_type, [&] { p.as_date_epoch(); }); }
        SECTION("URI") { expect_code(errc::unexpected_type, [&] { p.as_uri(); }); }
        SECTION("bignum") { expect_code(errc::unexpected_type, [&] { p.as_bignum(); }); }
        SECTION("MIME") { expect_code(errc::unexpected_type, [&] { p.as_mime_data(); }); }
        SECTION("UUID") { expect_code(errc::unexpected_type, [&] { p.as_uuid(); }); }
        REQUIRE_FALSE(dec.error_state());
        CHECK(p.as_array().next().as_int64() == 1);
        CHECK(a.next().as_int64() == 2);
        CHECK(a.done());
    }
    CHECK_FALSE(dec.finish());
}

TEST_CASE("R07: prefetched map proxies validate cached type before entry",
          "[array_proxy][R07]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["x"] = 1;
        {
            auto a = m["arr"].array();
            a << 7;
        }
        {
            auto sub = m["obj"].map();
            sub["k"] = 2;
        }
    }
    auto data = enc.finish();

    decoder dec(data);
    // Default mode prefetches: every m[key] proxy carries a cached item.
    {
        auto m = dec.map();

        auto px = m["x"];
        REQUIRE(px.is_resolved());
        expect_code(errc::unexpected_type, [&] { (void)px.as_array(); });
        expect_code(errc::unexpected_type, [&] { (void)px.as_map(); });
        CHECK(!dec.error_state());
        CHECK(int64_t{px} == 1);

        auto pobj = m["obj"];
        REQUIRE(pobj.is_resolved());
        expect_code(errc::unexpected_type, [&] { (void)pobj.as_array(); });
        CHECK(!dec.error_state());
        {
            auto sub = pobj.as_map();
            CHECK(int64_t{sub["k"]} == 2);
        }

        auto parr = m["arr"];
        REQUIRE(parr.is_resolved());
        expect_code(errc::unexpected_type, [&] { (void)parr.as_map(); });
        CHECK(!dec.error_state());
        {
            auto items = parr.as_array();
            CHECK(int64_t{items.next()} == 7);
        }
    }
    CHECK(!dec.finish());
}
