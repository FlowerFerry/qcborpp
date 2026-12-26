#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace qcborpp;

TEST_CASE("cbor_ref copies own nested lists but borrow text and bytes",
          "[types][cbor_ref]") {
    char text[] = {'a', '\0', 'b'};
    uint8_t bytes[] = {0x00, 0x01};
    cbor_ref copy;
    {
        const auto original = arr({imap({{-1, std::string_view{text, sizeof(text)}}}),
                                   const_byte_span{bytes, sizeof(bytes)}});
        copy = original;
    }
    const cbor_ref moved(std::move(copy));
    text[2] = 'z';
    bytes[1] = 0xff;

    dynamic_encoder enc({{"v", moved}});
    const auto data = enc.finish();
    // {"v": [{-1: "a\0z"}, h'00ff']}
    const std::vector<uint8_t> expected = {
        0xa1, 0x61, 'v', 0x82, 0xa1, 0x20, 0x63, 'a', 0x00, 'z', 0x42, 0x00, 0xff
    };
    CHECK(std::vector<uint8_t>(data.begin(), data.end()) == expected);
}

TEST_CASE("parse_uuid_text accepts a compact mixed-case URN in a bounded view",
          "[types][uuid]") {
    constexpr std::string_view framed = "[urn:uuid:0123456789aBCdeFfeDcBa9876543210]";
    const auto uuid = framed.substr(1, framed.size() - 2);
    std::array<uint8_t, 16> bytes{};
    REQUIRE(parse_uuid_text(uuid, bytes.data()));
    const std::array<uint8_t, 16> expected = {
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
        0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10
    };
    CHECK(bytes == expected);
}

TEST_CASE("parse_uuid_text requires two complete hex halves and exact separators",
          "[types][uuid]") {
    uint8_t bytes[16]{};
    const std::string compact = "0123456789abcdeffedcba9876543210";
    for (size_t i = 0; i < compact.size(); ++i) {
        CAPTURE(i);
        auto invalid = compact;
        invalid[i] = 'g';
        CHECK_FALSE(parse_uuid_text(invalid, bytes));
    }
    CHECK_FALSE(parse_uuid_text(compact.substr(1), bytes));
    CHECK_FALSE(parse_uuid_text(compact + "0", bytes));
    CHECK_FALSE(parse_uuid_text("0123456-789ab-cdef-fedc-ba9876543210", bytes));
}

TEST_CASE("encoded_item explicitly wraps mutable or immutable spans", "[types][encoded_item]") {
    static_assert(!std::is_convertible_v<byte_span, encoded_item>);
    static_assert(!std::is_convertible_v<const_byte_span, encoded_item>);
    uint8_t data[] = {0x18, 0x2a};
    const encoded_item item{byte_span{data, sizeof(data)}};
    CHECK(item.bytes.data() == data);
    CHECK(item.bytes.size() == sizeof(data));
}

TEST_CASE("missing and null map values have distinct types and empty payloads",
          "[types][decoded_item]") {
    const uint8_t data[] = {0xa1, 0x61, 'n', 0xf6}; // {"n": null}
    decoder dec{const_byte_span{data, sizeof(data)}};
    const std::vector<decoder::item_spec> specs{
        {0, "missing", cbor_type::any, false},
        {0, "n", cbor_type::any, false}
    };
    std::vector<decoded_item> out;
    REQUIRE_FALSE(dec.get_items_in_map(specs, out));
    REQUIRE(out.size() == 2);
    REQUIRE(out[0].type == cbor_type::none);
    REQUIRE(out[1].type == cbor_type::null_v);
    for (const auto& item : out) {
        CHECK(item.value.bytes.data() == nullptr);
        CHECK(item.value.bytes.empty());
    }
    CHECK_FALSE(dec.finish());
}
