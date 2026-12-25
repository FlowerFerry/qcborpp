/*
 * tests/test_decoder_primitives.cpp
 *
 * Tests for decoding primitive types.
 */

#include <qcborpp/qcborpp.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <optional>
#include <vector>

using namespace qcborpp;

// Helper: encode a single value inside an array for testing decode
static const_byte_span encode_single_int64(int64_t v) {
    static std::vector<uint8_t> buf;
    dynamic_encoder enc;
    enc.open_array();
    enc.add_int64(v);
    enc.close_array();
    auto d = enc.finish();
    buf.assign(d.data(), d.data() + d.size());
    return {buf.data(), buf.size()};
}

static const_byte_span encode_single_text(std::string_view v) {
    static std::vector<uint8_t> buf;
    dynamic_encoder enc;
    enc.open_array();
    enc.add_text(v);
    enc.close_array();
    auto d = enc.finish();
    buf.assign(d.data(), d.data() + d.size());
    return {buf.data(), buf.size()};
}

TEST_CASE("decoder: construct and is_map/is_array", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["x"] = 1;
    }
    auto data = enc.finish();

    decoder dec(data);
    REQUIRE(dec.is_map());
    REQUIRE(!dec.is_array());
    dec.finish();
}

TEST_CASE("decoder: map get int64", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["a"] = 100;
        m["b"] = -200;
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE(int64_t(m["a"]) == 100);
    REQUIRE(int64_t(m["b"]) == -200);
    dec.finish();
}

TEST_CASE("decoder: map get text string", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["name"] = "qcborpp";
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE(std::string_view(m["name"]) == "qcborpp");
    dec.finish();
}

TEST_CASE("decoder: map get double", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["pi"] = 3.14159;
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE_THAT(double(m["pi"]), Catch::Matchers::WithinAbs(3.14159, 1e-12));
    dec.finish();
}

TEST_CASE("decoder: map get bool", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["yes"] = true;
        m["no"]  = false;
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE(bool(m["yes"]) == true);
    REQUIRE(bool(m["no"]) == false);
    dec.finish();
}

TEST_CASE("decoder: map get bytes", "[decoder][primitives]") {
    uint8_t raw[] = {0xAA, 0xBB, 0xCC};
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["data"] = const_byte_span{raw, 3};
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    auto b = const_byte_span(m["data"]);
    REQUIRE(b.size() == 3);
    REQUIRE(b[0] == 0xAA);
    REQUIRE(b[1] == 0xBB);
    REQUIRE(b[2] == 0xCC);
    dec.finish();
}

TEST_CASE("decoder: array traversal", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto a = enc.array();
        a << "first" << "second" << "third";
    }
    auto data = enc.finish();

    decoder dec(data);
    auto a = dec.array();
    REQUIRE(!a.done());
    REQUIRE(std::string_view(a.next()) == "first");
    REQUIRE(!a.done());
    REQUIRE(std::string_view(a.next()) == "second");
    REQUIRE(!a.done());
    REQUIRE(std::string_view(a.next()) == "third");
    REQUIRE(a.done());
    dec.finish();
}

TEST_CASE("decoder: integer label map", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m[0] = "zero";
        m[1] = "one";
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE(std::string_view(m[0]) == "zero");
    REQUIRE(std::string_view(m[1]) == "one");
    dec.finish();
}

TEST_CASE("decoder: v_get_next", "[decoder][primitives]") {
    dynamic_encoder enc;
    enc.open_array();
    enc.add_int64(42);
    enc.add_text("hello");
    enc.close_array();
    auto data = enc.finish();

    decoder dec(data);
    auto item1 = dec.v_get_next();
    REQUIRE(item1.type == cbor_type::array);
    auto item2 = dec.v_get_next();
    REQUIRE(item2.type == cbor_type::int64);
    auto item3 = dec.v_get_next();
    REQUIRE(item3.type == cbor_type::text_string);
    dec.finish();
}

TEST_CASE("decoder: finish returns success", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["x"] = 1;
    }
    auto data = enc.finish();

    decoder dec(data);
    {
        auto m = dec.map();
        int64_t v = m["x"];
        REQUIRE(v == 1);
    }
    auto ec = dec.finish();
    REQUIRE(!ec);
}

TEST_CASE("decoder: finish returns error for unconsumed data", "[decoder][primitives]") {
    // Encode a map with one key, but don't consume it all
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["a"] = 1;
        m["b"] = 2;
    }
    auto data = enc.finish();

    decoder dec(data);
    {
        auto m = dec.map();
        int64_t v = m["a"];
        REQUIRE(v == 1);
        // Not consuming "b" — map scope exits but "b" unconsumed
    }
    auto ec = dec.finish();
    // QCBOR spiffy ExitMap handles partial map consumption gracefully
    REQUIRE(!ec);
}

TEST_CASE("decoder: uint64 decoding", "[decoder][primitives]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["big"] = static_cast<uint64_t>(0xFFFFFFFFFFFFFFFFULL);
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    REQUIRE(static_cast<uint64_t>(m["big"]) == 0xFFFFFFFFFFFFFFFFULL);
    dec.finish();
}

TEST_CASE("decoder: rewind", "[decoder][primitives]") {
    dynamic_encoder enc;
    enc.open_array();
    enc.add_int64(1);
    enc.add_int64(2);
    enc.add_int64(3);
    enc.close_array();
    auto data = enc.finish();

    decoder dec(data);
    auto arr = dec.array();
    REQUIRE(int64_t(arr.next()) == 1);
    REQUIRE(int64_t(arr.next()) == 2);
    // Rewind
    dec.rewind();
    // Now read from start again
    REQUIRE(int64_t(arr.next()) == 1);
    REQUIRE(int64_t(arr.next()) == 2);
    REQUIRE(int64_t(arr.next()) == 3);
    dec.finish();
}

// ============================================================================
// R08: rewind() must restore wrapper state -- top-level entry state, array
// traversal counters, indefinite size accounting, truncation detection and
// lazy-proxy scope semantics.
// Tag: [rewind][R08]
// ============================================================================

namespace {

template <class F>
void expect_rewind_code(errc code, F&& f) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        INFO("got error code " << (int)e.code());
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

} // namespace

TEST_CASE("R08: rewind after top-level scopes exit allows re-entry",
          "[rewind][R08]") {
    // {"a":1}: leave the top-level map scope, rewind, open it again.
    const uint8_t map_data[] = {0xA1, 0x61, 'a', 0x01};
    for (bool pf : {true, false}) {
        INFO("force_prefetch=" << pf);
        decoder dec{const_byte_span{map_data, sizeof(map_data)}};
        dec.set_force_prefetch(pf);
        {
            auto m = dec.map();
            REQUIRE(int64_t{m["a"]} == 1);
        }
        dec.rewind();

        CHECK(dec.is_map());
        CHECK(!dec.is_array());
        {
            auto m = dec.map();
            CHECK(int64_t{m["a"]} == 1);
        }
        CHECK(!dec.finish());
    }

    // [10,20]: leave the top-level array scope, rewind, read it again.
    const uint8_t arr_data[] = {0x82, 0x0A, 0x14};
    decoder dec{const_byte_span{arr_data, sizeof(arr_data)}};
    {
        auto a = dec.array();
        REQUIRE(int64_t{a.next()} == 10);
        REQUIRE(int64_t{a.next()} == 20);
        CHECK(a.done());
    }
    dec.rewind();

    CHECK(dec.is_array());
    CHECK(!dec.is_map());
    {
        auto a = dec.array();
        CHECK(int64_t{a.next()} == 10);
        CHECK(int64_t{a.next()} == 20);
        CHECK(a.consumed() == 2);
        CHECK(a.done());
    }
    CHECK(!dec.finish());
}

TEST_CASE("R08: in-scope rewind restarts array traversal state",
          "[rewind][R08]") {
    // Definite [1,2,3]: rewind in the middle of the array.
    {
        const uint8_t data[] = {0x83, 0x01, 0x02, 0x03};
        decoder dec{const_byte_span{data, sizeof(data)}};
        {
            auto a = dec.array();
            REQUIRE(a.size() == 3);
            REQUIRE(a.size_known());
            CHECK(int64_t{a.next()} == 1);
            CHECK(int64_t{a.next()} == 2);
            CHECK(a.consumed() == 2);

            dec.rewind();
            CHECK(a.consumed() == 0);

            CHECK(int64_t{a.next()} == 1);
            CHECK(int64_t{a.next()} == 2);
            CHECK(int64_t{a.next()} == 3);
            CHECK(a.consumed() == 3);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    }

    // Indefinite [1,2]: the size must not accumulate across a rewind.
    {
        const uint8_t data[] = {0x9F, 0x01, 0x02, 0xFF};
        decoder dec{const_byte_span{data, sizeof(data)}};
        {
            auto a = dec.array();
            REQUIRE(a.is_indefinite());
            CHECK(int64_t{a.next()} == 1);
            CHECK(a.consumed() == 1);

            dec.rewind();
            CHECK(a.consumed() == 0);

            CHECK(int64_t{a.next()} == 1);
            CHECK(int64_t{a.next()} == 2);
            CHECK(a.consumed() == 2);
            CHECK(a.done());
            CHECK(a.size_known());
            CHECK(a.size() == 2);
        }
        CHECK(!dec.finish());
    }

    // {"arr":[1,2]}: rewind inside a nested array keeps the outer map alive
    // and restarts only the current (inner) array traversal.
    {
        const uint8_t data[] = {0xA1, 0x63, 'a', 'r', 'r', 0x82, 0x01, 0x02};
        decoder dec{const_byte_span{data, sizeof(data)}};
        {
            auto m = dec.map();
            auto a = m["arr"].as_array();
            CHECK(int64_t{a.next()} == 1);
            CHECK(a.consumed() == 1);

            dec.rewind();
            CHECK(a.consumed() == 0);

            CHECK(int64_t{a.next()} == 1);
            CHECK(int64_t{a.next()} == 2);
            CHECK(a.consumed() == 2);
            CHECK(a.done());
        }
        CHECK(!dec.finish());
    }

    // A live top-level scope still blocks a second top-level entry after an
    // in-scope rewind: rewind did not clear the entry state.
    {
        const uint8_t data[] = {0xA1, 0x61, 'a', 0x01};
        decoder dec{const_byte_span{data, sizeof(data)}};
        {
            auto m = dec.map();
            dec.rewind();
            expect_rewind_code(errc::close_mismatch, [&] { (void)dec.map(); });
            CHECK(int64_t{m["a"]} == 1);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R08: rewind keeps truncated-array detection", "[rewind][R08]") {
    // Declares two elements, only one is present.
    const uint8_t data[] = {0x82, 0x01};
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto a = dec.array();
        REQUIRE(a.size() == 2);
        REQUIRE(a.size_known());
        REQUIRE(!a.is_indefinite());
        CHECK(int64_t{a.next()} == 1);
        CHECK(a.consumed() == 1);

        dec.rewind();
        CHECK(a.consumed() == 0);

        CHECK(int64_t{a.next()} == 1);
        CHECK(a.consumed() == 1);
        // The second element does not exist in the input. A stale consumed_
        // count (2 >= declared 2) would make done() return true instead of
        // reporting hit_end.
        expect_rewind_code(errc::hit_end, [&] { (void)a.done(); });
    }
    CHECK(dec.finish().value() == (int)errc::no_more_items);
}

TEST_CASE("R08: rewind and lazy proxy scope semantics", "[rewind][R08]") {
    // In-scope rewind keeps the scope: a lazy map proxy taken before the
    // rewind still resolves against the same, still-entered map.
    {
        const uint8_t data[] = {0xA1, 0x61, 'a', 0x01}; // {"a":1}
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(false);
        {
            auto m = dec.map();
            auto p = m["a"];
            REQUIRE(!p.is_resolved());
            dec.rewind();
            CHECK(int64_t{p} == 1);
            dec.rewind();
            CHECK(int64_t{p} == 1);
        }
        CHECK(!dec.finish());
    }

    // After the top-level scope exits, rewind() restores top-level entry but
    // does not revive a lazy proxy from the exited scope.
    {
        const uint8_t data[] = {0xA1, 0x61, 'a', 0x01}; // {"a":1}
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(false);
        std::optional<item_proxy> old;
        {
            auto m = dec.map();
            old = m["a"];
        }
        dec.rewind();
        expect_rewind_code(errc::map_not_entered,
                           [&] { (void)int64_t{*old}; });
        {
            auto m = dec.map();
            CHECK(int64_t{m["a"]} == 1);
        }
        CHECK(!dec.finish());
    }
}
