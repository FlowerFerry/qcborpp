/*
 * tests/test_wrapped_cbor.cpp
 *
 * R12 regression tests: wrapped CBOR items (tag 24 / tag 63) must keep their
 * content bytes and tag information, and undef must decode like null with a
 * clean empty value.
 *
 * Covered:
 *   - low-level get_next(): type + raw content bytes + tag_count
 *   - array path: type, is_tag(), tag_number() for both wrapped kinds
 *   - map prefetch and lazy access: type, is_tag(), tag_number()
 *   - batch lookup: type + raw content bytes
 *   - undef value stays empty (no payload)
 *
 * Tag: [wrapped_cbor][R12]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <vector>

using namespace qcborpp;

namespace {

const uint8_t kOneByte[] = {0x01};

// {"a": 24(h'01'), "b": 63(h'01')}
const_byte_span make_wrapped_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text("a"); enc.add_tag(24);
    enc.add_bytes(const_byte_span{kOneByte, 1});
    enc.add_text("b"); enc.add_tag(63);
    enc.add_bytes(const_byte_span{kOneByte, 1});
    enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R12: low-level get_next keeps wrapped CBOR content and type",
          "[wrapped_cbor][R12]") {
    static const uint8_t tag24[] = {0xD8, 0x18, 0x41, 0x01};
    static const uint8_t tag63[] = {0xD8, 0x3F, 0x41, 0x01};
    static const uint8_t tag24_multi[] = {0xD8, 0x18, 0x43, 0x01, 0x02, 0x03};

    {
        decoder dec{const_byte_span{tag24, sizeof(tag24)}};
        const auto di = dec.get_next();
        CHECK(di.type == cbor_type::wrapped_cbor);
        CHECK(di.value.bytes.size() == 1);
        if (di.value.bytes.size() == 1)
            CHECK(di.value.bytes[0] == 0x01);
        CHECK(di.tag_count == 0);   // known tag folded into the type
        CHECK(!dec.error_state());
        CHECK(!dec.finish());
    }
    {
        decoder dec{const_byte_span{tag63, sizeof(tag63)}};
        const auto di = dec.get_next();
        CHECK(di.type == cbor_type::wrapped_cbor_sequence);
        CHECK(di.value.bytes.size() == 1);
        if (di.value.bytes.size() == 1)
            CHECK(di.value.bytes[0] == 0x01);
        CHECK(di.tag_count == 0);
        CHECK(!dec.error_state());
        CHECK(!dec.finish());
    }
    {
        // Content longer than one byte: length and all bytes must be kept.
        decoder dec{const_byte_span{tag24_multi, sizeof(tag24_multi)}};
        const auto di = dec.get_next();
        CHECK(di.type == cbor_type::wrapped_cbor);
        CHECK(di.value.bytes.size() == 3);
        if (di.value.bytes.size() == 3) {
            CHECK(di.value.bytes[0] == 0x01);
            CHECK(di.value.bytes[1] == 0x02);
            CHECK(di.value.bytes[2] == 0x03);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R12: wrapped CBOR tag numbers are reported in array and map paths",
          "[wrapped_cbor][R12]") {
    // Array: [24(h'01'), 63(h'01')]
    const uint8_t arr[] = {0x82, 0xD8, 0x18, 0x41, 0x01,
                                 0xD8, 0x3F, 0x41, 0x01};
    {
        decoder dec{const_byte_span{arr, sizeof(arr)}};
        {
            auto a = dec.array();

            auto p24 = a.next();
            CHECK(p24.type() == cbor_type::wrapped_cbor);
            CHECK(p24.is_tag());
            const auto n24 = p24.tag_number();
            CHECK(n24.has_value());
            if (n24) CHECK(*n24 == 24);

            auto p63 = a.next();
            CHECK(p63.type() == cbor_type::wrapped_cbor_sequence);
            CHECK(p63.is_tag());
            const auto n63 = p63.tag_number();
            CHECK(n63.has_value());
            if (n63) CHECK(*n63 == 63);

            CHECK(a.done());
        }
        CHECK(!dec.error_state());
        CHECK(!dec.finish());
    }

    // Map: prefetch and lazy access must agree.
    dynamic_encoder enc;
    const auto data = make_wrapped_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            auto p24 = m["a"];
            CHECK(p24.type() == cbor_type::wrapped_cbor);
            CHECK(p24.is_tag());
            const auto n24 = p24.tag_number();
            CHECK(n24.has_value());
            if (n24) CHECK(*n24 == 24);

            auto p63 = m["b"];
            CHECK(p63.type() == cbor_type::wrapped_cbor_sequence);
            CHECK(p63.is_tag());
            const auto n63 = p63.tag_number();
            CHECK(n63.has_value());
            if (n63) CHECK(*n63 == 63);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R12: batch lookup keeps wrapped CBOR content bytes",
          "[wrapped_cbor][R12]") {
    dynamic_encoder enc;
    const auto data = make_wrapped_map(enc);

    decoder dec(data);
    std::vector<decoder::item_spec> specs{
        decoder::item_spec{0, "a", cbor_type::any, false},
        decoder::item_spec{0, "b", cbor_type::any, false}};
    std::vector<decoded_item> out;
    const auto ec = dec.get_items_in_map(specs, out);
    CHECK_FALSE(ec);
    REQUIRE(out.size() == 2);

    CHECK(out[0].type == cbor_type::wrapped_cbor);
    CHECK(out[0].tag_count == 0);
    CHECK(out[0].value.bytes.size() == 1);
    if (out[0].value.bytes.size() == 1)
        CHECK(out[0].value.bytes[0] == 0x01);

    CHECK(out[1].type == cbor_type::wrapped_cbor_sequence);
    CHECK(out[1].tag_count == 0);
    CHECK(out[1].value.bytes.size() == 1);
    if (out[1].value.bytes.size() == 1)
        CHECK(out[1].value.bytes[0] == 0x01);

    CHECK(!dec.error_state());
    CHECK(!dec.finish());
}

TEST_CASE("R12: undef decodes with a clean empty value", "[wrapped_cbor][R12]") {
    const uint8_t undef[] = {0xF7};
    {
        decoder dec{const_byte_span{undef, sizeof(undef)}};
        const auto di = dec.get_next();
        CHECK(di.type == cbor_type::undef_v);
        CHECK(di.tag_count == 0);
        // undef carries no payload; value must stay zeroed like null.
        CHECK(di.value.bytes.data() == nullptr);
        CHECK(di.value.bytes.size() == 0);
        CHECK(!dec.error_state());
        CHECK(!dec.finish());
    }

    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("u"); enc.add_undef();
    enc.add_text("z"); enc.add_null();
    enc.close_map();
    const auto data = enc.finish();

    decoder dec(data);
    std::vector<decoder::item_spec> specs{
        decoder::item_spec{0, "u", cbor_type::any, false},
        decoder::item_spec{0, "z", cbor_type::any, false}};
    std::vector<decoded_item> out;
    const auto ec = dec.get_items_in_map(specs, out);
    CHECK_FALSE(ec);
    REQUIRE(out.size() == 2);
    CHECK(out[0].type == cbor_type::undef_v);
    CHECK(out[0].value.bytes.data() == nullptr);
    CHECK(out[0].value.bytes.size() == 0);
    CHECK(out[1].type == cbor_type::null_v);
    CHECK(!dec.finish());
}
