/*
 * tests/test_batch_items_spec.cpp
 *
 * R06 regression tests: batch map lookup specs must reject entries without a
 * valid label, and unmatched items must decode to a clean cbor_type::none item.
 *
 * Covered:
 *   - default-constructed / label-less specs return an explicit error instead
 *     of acting as QCBOR's end-of-list sentinel (never a fabricated value)
 *   - malformed specs before, between and after valid specs -> error
 *   - empty-string text labels and integer label 0 remain valid
 *   - missing keys decode to cbor_type::none with tag_count == 0, while a
 *     later valid spec in the same batch still returns its real value
 *   - both map_scope::get_items() and decoder::get_items_in_map()
 *
 * Tag: [batch_spec][R06]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string_view>
#include <vector>

using namespace qcborpp;

namespace {

using spec_t = decoder::item_spec;

spec_t text_spec(const char* key, cbor_type type = cbor_type::int64) {
    return spec_t{0, key, type, false};
}

spec_t int_spec(int64_t label, cbor_type type = cbor_type::int64) {
    return spec_t{label, nullptr, type, true};
}

// {"x":10}
std::vector<uint8_t> make_x10_map() {
    uint8_t buf[128];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["x"] = int64_t{10};
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

// {"x":10, "y":20}
std::vector<uint8_t> make_xy_map() {
    uint8_t buf[256];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["x"] = int64_t{10};
        m["y"] = int64_t{20};
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

// {"x":10, "":30, 0:40}
std::vector<uint8_t> make_empty_key_map() {
    uint8_t buf[256];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["x"] = int64_t{10};
        m[std::string_view{}] = int64_t{30};
        m[int64_t{0}] = int64_t{40};
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

struct batch_result {
    std::error_code ec;
    std::vector<decoded_item> out;
    std::error_code state;
    std::error_code finish;
};

// map_scope::get_items on an entered map scope.
batch_result run_scope(const std::vector<uint8_t>& data,
                       const std::vector<spec_t>& specs) {
    batch_result r;
    decoder dec(const_byte_span{data.data(), data.size()});
    {
        auto m = dec.map();
        r.ec = m.get_items(specs, r.out);
    }
    r.state  = dec.error_state();
    r.finish = dec.finish();
    return r;
}

// decoder::get_items_in_map (enters/exits the map internally).
batch_result run_decoder(const std::vector<uint8_t>& data,
                         const std::vector<spec_t>& specs) {
    batch_result r;
    decoder dec(const_byte_span{data.data(), data.size()});
    r.ec     = dec.get_items_in_map(specs, r.out);
    r.state  = dec.error_state();
    r.finish = dec.finish();
    return r;
}

} // namespace

TEST_CASE("R06: specs without a valid label are rejected", "[batch_spec][R06]") {
    const auto data = make_x10_map();

    // Default-constructed spec alone: no label at all.
    {
        const std::vector<spec_t> specs{spec_t{}};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::unexpected_type);
            CHECK(r.out.empty());
        }
    }

    // Exact repro: default-constructed spec followed by a valid spec.  Before
    // the fix the missing label acted as QCBOR's end sentinel, so the second
    // spec was never searched and came back as int64 with value 0.
    {
        const std::vector<spec_t> specs{spec_t{}, text_spec("x")};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::unexpected_type);
            CHECK(r.out.empty());
        }
    }

    // Text spec with null label string and is_int_label == false.
    {
        const std::vector<spec_t> specs{
            spec_t{0, nullptr, cbor_type::int64, false}};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::unexpected_type);
            CHECK(r.out.empty());
        }
    }

    // Valid spec followed by a malformed one: error, no partial output.
    {
        const std::vector<spec_t> specs{
            text_spec("x"), spec_t{0, nullptr, cbor_type::int64, false}};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::unexpected_type);
            CHECK(r.out.empty());
        }
    }

    // Malformed spec between two valid specs.
    {
        const std::vector<spec_t> specs{
            text_spec("x"), spec_t{}, text_spec("y")};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::unexpected_type);
            CHECK(r.out.empty());
        }
    }
}

TEST_CASE("R06: missing keys decode to a clean cbor_type::none",
          "[batch_spec][R06]") {
    const auto data = make_xy_map();

    // Single missing text key.
    {
        const std::vector<spec_t> specs{text_spec("missing")};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 1);
            CHECK(r.out[0].type == cbor_type::none);
            CHECK(r.out[0].label_type == cbor_type::none);
            CHECK(r.out[0].tag_count == 0);
            for (int k = 0; k < 4; ++k) CHECK(r.out[0].uTags[k] == 0);
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }

    // Single missing integer key.
    {
        const std::vector<spec_t> specs{int_spec(99)};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 1);
            CHECK(r.out[0].type == cbor_type::none);
            CHECK(r.out[0].label_type == cbor_type::none);
            CHECK(r.out[0].tag_count == 0);
            for (int k = 0; k < 4; ++k) CHECK(r.out[0].uTags[k] == 0);
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }

    // Valid, missing, valid: the spec after the missing one still returns its
    // real value.
    {
        const std::vector<spec_t> specs{
            text_spec("x"), text_spec("missing"), text_spec("y")};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 3);
            CHECK(r.out[0].type == cbor_type::int64);
            CHECK(r.out[0].value.int64_val == 10);
            CHECK(r.out[1].type == cbor_type::none);
            CHECK(r.out[1].tag_count == 0);
            CHECK(r.out[2].type == cbor_type::int64);
            CHECK(r.out[2].value.int64_val == 20);
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }
}

TEST_CASE("R06: empty-string and zero integer labels remain valid",
          "[batch_spec][R06]") {
    const auto data = make_empty_key_map(); // {"x":10, "":30, 0:40}

    // An empty text label has a non-null pointer and must stay a valid spec.
    // Integer label 0 is also valid (is_int_label == true).
    {
        const std::vector<spec_t> specs{
            text_spec(""), int_spec(0), text_spec("x")};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 3);
            CHECK(r.out[0].type == cbor_type::int64);
            CHECK(r.out[0].label_type == cbor_type::text_string);
            CHECK(r.out[0].label.text_label.empty());
            CHECK(r.out[0].value.int64_val == 30);
            CHECK(r.out[1].type == cbor_type::int64);
            CHECK(r.out[1].label_type == cbor_type::int64);
            CHECK(r.out[1].label.int64_label == 0);
            CHECK(r.out[1].value.int64_val == 40);
            CHECK(r.out[2].type == cbor_type::int64);
            CHECK(r.out[2].value.int64_val == 10);
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }
}
