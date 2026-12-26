#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <utility>
#include <vector>

using namespace qcborpp;

namespace {

template<class F>
void require_error(errc expected, F&& action) {
    try {
        action();
    } catch (const error& e) {
        REQUIRE(e.code() == expected);
        return;
    }
    FAIL("Expected a qcborpp::error");
}

} // namespace

TEST_CASE("map_scope move assignment closes the old map and adopts a nested map",
          "[decoder_state][map_scope]") {
    const uint8_t old_data[] = {0xA1, 0x61, 'x', 0x01};
    // {"p": {"x": 2, 3: 4, h'78': 5}}
    const uint8_t data[] = {0xA1, 0x61, 'p', 0xA3, 0x61, 'x', 0x02,
                            0x03, 0x04, 0x41, 'x', 0x05};
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder old{const_byte_span{old_data, sizeof(old_data)}};
        decoder dec{const_byte_span{data, sizeof(data)}};
        old.set_force_prefetch(false);
        dec.set_force_prefetch(prefetch);
        {
            auto root = dec.map();
            {
                auto target = old.map();
                auto stale = target["x"];
                target = root["p"].as_map();
                CHECK_FALSE(old.in_map_state());
                require_error(errc::map_not_entered, [&] { stale.as_int64(); });
                CHECK_FALSE(old.finish());

                CHECK(target["x"].is_resolved() == prefetch);
                CHECK(target["x"].as_int64() == 2);
                CHECK(target.size() == 3);
                CHECK(target[3].as_int64() == 4);
            }
            CHECK(root["p"].as_map().size() == 3);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("array_scope move assignment preserves a pending element and traversal state",
          "[decoder_state][array_scope]") {
    const uint8_t old_data[] = {0x81, 0x00};
    const uint8_t data[] = {0x9F, 0x01, 0x81, 0x02, 0x03, 0xFF}; // [_ 1, [2], 3]
    decoder old{const_byte_span{old_data, sizeof(old_data)}};
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto target = old.array();
        auto source = dec.array();
        REQUIRE(source.next().as_int64() == 1);
        auto pending = source.next();
        target = std::move(source);
        CHECK_FALSE(old.in_array_state());
        CHECK_FALSE(old.finish());
        CHECK(&target.dec() == &dec);
        CHECK(target.is_indefinite());
        CHECK(target.consumed() == 2);
        require_error(errc::unexpected_type, [&] { target.next(); });
        {
            auto inner = pending.as_array();
            require_error(errc::map_not_entered, [&] { target.next(); });
            CHECK(inner.next().as_int64() == 2);
        }
        CHECK(target.next().as_int64() == 3);
        CHECK(target.done());
        CHECK(target.size() == 3);
    }
    CHECK_FALSE(dec.in_array_state());
    CHECK_FALSE(dec.finish());
}

TEST_CASE("rewind invalidates a pending container even at the same cursor position",
          "[decoder_state][rewind]") {
    const uint8_t data[] = {0x9F, 0x81, 0x07, 0xFF}; // [_ [7]]
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto outer = dec.array();
        auto stale = outer.next();
        CHECK_FALSE(outer.done());
        dec.rewind();
        CHECK(outer.consumed() == 0);
        auto fresh = outer.next();
        require_error(errc::unexpected_type, [&] { stale.as_array(); });
        CHECK_FALSE(dec.error_state());
        {
            auto inner = fresh.as_array();
            CHECK(inner.next().as_int64() == 7);
        }
        REQUIRE(outer.done());
        REQUIRE(outer.size() == 1);

        dec.rewind();
        CHECK_FALSE(outer.size_known());
        CHECK(outer.size() == 0);
        CHECK_FALSE(outer.done());
        CHECK(outer.next().as_array().next().as_int64() == 7);
        CHECK(outer.done());
        CHECK(outer.size() == 1);
    }
    CHECK_FALSE(dec.finish());
}

TEST_CASE("an indefinite array ending in a map stops before its next sibling",
          "[decoder_state][array_scope]") {
    // [[_ {"x": 1}], 2]
    const uint8_t data[] = {0x82, 0x9F, 0xA1, 0x61, 'x', 0x01, 0xFF, 0x02};
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(prefetch);
        {
            auto root = dec.array();
            {
                auto a = root.next().as_array();
                CHECK(a.next().as_map()["x"].as_int64() == 1);
                REQUIRE(a.done());
                CHECK(a.size_known());
                CHECK(a.size() == 1);
                require_error(errc::no_more_items, [&] { (void)a.next(); });
            }
            CHECK(root.next().as_int64() == 2);
            CHECK(root.done());
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("a child ending in 0xff cannot supply a missing parent break",
          "[decoder_state][array_scope]") {
    const uint8_t inner_break[] = {0x9F, 0x9F, 0x07, 0xFF};
    const uint8_t payload[] = {0x9F, 0x81, 0x41, 0xFF};
    for (const auto data : {const_byte_span{inner_break, sizeof(inner_break)},
                            const_byte_span{payload, sizeof(payload)}}) {
        CAPTURE(data[1]);
        decoder dec{data};
        {
            auto outer = dec.array();
            {
                auto child = outer.next().as_array();
                (void)child.next();
                REQUIRE(child.done());
            }
            require_error(errc::hit_end, [&] { outer.done(); });
            CHECK_FALSE(outer.size_known());
        }
        CHECK(dec.finish() == errc::no_more_items);
    }
}

TEST_CASE("batch lookup cannot read a child map through its parent scope",
          "[decoder_state][batch]") {
    // {"x": 1, "c": {"x": 2}}
    const uint8_t data[] = {0xA2, 0x61, 'x', 0x01, 0x61, 'c', 0xA1, 0x61, 'x', 0x02};
    const std::vector<decoder::item_spec> specs{{0, "x", cbor_type::int64, false}};
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(prefetch);
        {
            auto parent = dec.map();
            std::vector<decoded_item> out;
            {
                auto child = parent["c"].as_map();
                require_error(errc::map_not_entered, [&] { parent.get_items(specs, out); });
                CHECK_FALSE(dec.error_state());
                CHECK(child["x"].as_int64() == 2);
            }
            REQUIRE_FALSE(parent.get_items(specs, out));
            REQUIRE(out.size() == 1);
            REQUIRE(out[0].type == cbor_type::int64);
            CHECK(out[0].value.int64_val == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("only error-tracked reads retain end-of-input until rewind",
          "[decoder_state][rewind]") {
    const uint8_t data[] = {0x07};
    decoder dec{const_byte_span{data, sizeof(data)}};
    REQUIRE(dec.get_next().type == cbor_type::int64);
    require_error(errc::no_more_items, [&] { dec.get_next(); });
    CHECK_FALSE(dec.error_state());
    SECTION("peek") {
        require_error(errc::no_more_items, [&] { dec.v_peek_next(); });
    }
    SECTION("read") {
        require_error(errc::no_more_items, [&] { dec.v_get_next(); });
    }
    CHECK(dec.error_state() == errc::no_more_items);
    dec.rewind();
    CHECK_FALSE(dec.error_state());
    REQUIRE(dec.v_peek_next().type == cbor_type::int64);
    const auto item = dec.v_get_next();
    REQUIRE(item.type == cbor_type::int64);
    CHECK(item.value.int64_val == 7);
    CHECK_FALSE(dec.finish());
}

TEST_CASE("an empty batch leaves input untouched and a failed map entry can be rewound",
          "[decoder_state][batch]") {
    const uint8_t data[] = {0x07};
    decoder dec{const_byte_span{data, sizeof(data)}};
    std::vector<decoded_item> out(1);
    CHECK_FALSE(dec.get_items_in_map({}, out));
    CHECK(out.empty());
    CHECK_FALSE(dec.in_map_state());
    CHECK(dec.v_peek_next().type == cbor_type::int64);

    out.resize(1);
    const std::vector<decoder::item_spec> specs{{0, "x", cbor_type::any, false}};
    CHECK(dec.get_items_in_map(specs, out) == errc::unexpected_type);
    CHECK(out.empty());
    CHECK_FALSE(dec.in_map_state());
    CHECK(dec.error_state() == errc::unexpected_type);
    dec.rewind();
    const auto item = dec.get_next();
    REQUIRE(item.type == cbor_type::int64);
    CHECK(item.value.int64_val == 7);
    CHECK_FALSE(dec.finish());
}

TEST_CASE("failed manual prefetch never exposes a partially populated map",
          "[decoder_state][prefetch]") {
    // {"x": 1, "y": <truncated text>}
    const uint8_t data[] = {0xA2, 0x61, 'x', 0x01, 0x61, 'y', 0x62, 'a'};
    decoder dec{const_byte_span{data, sizeof(data)}};
    dec.set_force_prefetch(false);
    {
        auto m = dec.map();
        require_error(errc::hit_end, [&] { m.prefetch(); });
        require_error(errc::hit_end, [&] { (void)m["x"]; });
        require_error(errc::hit_end, [&] { (void)m.find("absent"); });
        require_error(errc::hit_end, [&] { (void)m.size(); });
        CHECK(dec.error_state() == errc::hit_end);
    }
    CHECK(dec.finish() == errc::hit_end);
}

TEST_CASE("a pending proxy cannot enter a different container after a low-level read",
          "[decoder_state][array_scope]") {
    const uint8_t data[] = {0x82, 0x80, 0x81, 0x07}; // [[], [7]]
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto outer = dec.array();
        auto first = outer.next();
        REQUIRE(dec.get_next().type == cbor_type::array);
        require_error(errc::unexpected_type, [&] { first.as_array(); });
        CHECK_FALSE(dec.error_state());
        dec.rewind();
        CHECK(outer.next().as_array().done());
        CHECK(outer.next().as_array().next().as_int64() == 7);
        CHECK(outer.done());
    }
    CHECK_FALSE(dec.finish());
}
