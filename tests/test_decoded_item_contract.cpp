/*
 * tests/test_decoded_item_contract.cpp
 *
 * R12 regression tests: decoded_item must copy the QCBOR label union, unknown
 * simple values, and both the integer and fractional parts of an epoch date.
 *
 * Tag: [decoded_item][R12]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cmath>
#include <string_view>
#include <vector>

using namespace qcborpp;

namespace {

// {"text":1, 42:2, "simple":simple(99), "date":1(1700000000.5)}
const uint8_t kData[] = {
    0xA4,
    0x64, 't','e','x','t', 0x01,
    0x18, 0x2A, 0x02,
    0x66, 's','i','m','p','l','e', 0xF8, 0x63,
    0x64, 'd','a','t','e', 0xC1, 0xFB, 0x41,0xD9,0x54,0xFC,0x40,0x20,0x00,0x00
};

} // namespace

TEST_CASE("R12: batch decoded_item copies labels, simple and epoch date",
          "[decoded_item][R12]") {
    decoder dec{const_byte_span{kData, sizeof(kData)}};

    std::vector<decoder::item_spec> specs{
        decoder::item_spec{0, "text",   cbor_type::any, false},
        decoder::item_spec{42, nullptr, cbor_type::any, true},
        decoder::item_spec{0, "simple", cbor_type::any, false},
        decoder::item_spec{0, "date",   cbor_type::any, false},
    };
    std::vector<decoded_item> out;
    const auto ec = dec.get_items_in_map(specs, out);
    REQUIRE(!ec);
    REQUIRE(out.size() == 4);

    CHECK(out[0].label_type == cbor_type::text_string);
    CHECK(out[0].label.text_label == "text");
    CHECK(out[0].type == cbor_type::int64);
    CHECK(out[0].value.int64_val == 1);

    CHECK(out[1].label_type == cbor_type::int64);
    CHECK(out[1].label.int64_label == 42);
    CHECK(out[1].type == cbor_type::int64);
    CHECK(out[1].value.int64_val == 2);

    CHECK(out[2].label_type == cbor_type::text_string);
    CHECK(out[2].label.text_label == "simple");
    CHECK(out[2].type == cbor_type::unknown_simple);
    CHECK(out[2].value.simple_val == 99);

    CHECK(out[3].label_type == cbor_type::text_string);
    CHECK(out[3].label.text_label == "date");
    CHECK(out[3].type == cbor_type::date_epoch);
    CHECK(out[3].value.epoch_date_val.seconds == 1700000000);
    CHECK(std::abs(out[3].value.epoch_date_val.fraction - 0.5) < 1e-9);
}

TEST_CASE("R12: cached epoch date still returns whole seconds",
          "[decoded_item][R12]") {
    decoder dec{const_byte_span{kData, sizeof(kData)}};
    {
        auto m = dec.map();
        CHECK(m["date"].as_date_epoch() == 1700000000);
        CHECK(m["text"].as_int64() == 1);
    }
    CHECK(!dec.finish());
}
