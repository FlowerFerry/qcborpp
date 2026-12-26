#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

using namespace qcborpp;

namespace {

using bytes = std::vector<uint8_t>;

bytes encoded(const_byte_span span) {
    return {span.begin(), span.end()};
}

template <class F>
void check_error(errc expected, F action) {
    try {
        action();
        FAIL("Expected a qcborpp::error");
    } catch (const error& e) {
        CHECK(e.code() == expected);
    }
}

template <class F>
void with_encoder_pair(F test) {
    SECTION("fixed buffers") {
        uint8_t a[32], b[32];
        encoder first(byte_span{a, sizeof(a)}), second(byte_span{b, sizeof(b)});
        test(first, second);
    }
    SECTION("dynamic buffers") {
        dynamic_encoder first, second;
        test(first, second);
    }
}

} // namespace

#if SIZE_MAX > UINT32_MAX
TEST_CASE("dynamic_encoder rejects byte lengths beyond its 32-bit record limit",
          "[encoder_state][dynamic_encoder]") {
    // Only the length is examined. Never replay this synthetic span.
    const qcborpp::const_byte_span oversized{nullptr, size_t{UINT32_MAX} + 1};
    dynamic_encoder enc;
    SECTION("copied bytes") {
        check_error(errc::input_too_large, [&] { enc.add_bytes(oversized); });
    }
    SECTION("referenced bytes") {
        check_error(errc::input_too_large, [&] { enc.add_bytes_ref(oversized); });
    }
    SECTION("encoded item") {
        check_error(errc::input_too_large, [&] { enc.add_encoded(oversized); });
    }
}
#endif

TEST_CASE("dynamic_encoder detects an open outer map on both replay paths",
          "[encoder_state][dynamic_encoder]") {
    for (bool preferred_float : {false, true}) {
        CAPTURE(preferred_float);
        dynamic_encoder enc;
        enc.open_map().add_text("values").open_array();
        if (preferred_float) enc.add_float(1.0f);
        else enc.add_float_no_preferred(1.0f);
        enc.close_array();
        check_error(errc::array_or_map_still_open, [&] { enc.finish(); });
    }
}

TEST_CASE("dynamic_encoder copies values but reads references at finish",
          "[encoder_state][dynamic_encoder]") {
    for (bool preferred_float : {false, true}) {
        CAPTURE(preferred_float);
        dynamic_encoder enc(1);
        char text[] = {'a', '\0', 'b'};
        uint8_t binary[] = {0x00, 0xAA};
        uint8_t item[] = {0x07};
        const std::string_view str{text, sizeof(text)};
        const const_byte_span blob{binary, sizeof(binary)};

        enc.open_array().add_text(str).add_text_ref(str)
           .add_bytes(blob).add_bytes_ref(blob).add_encoded({item, sizeof(item)});
        if (preferred_float) enc.add_float(1.0f); // Exercises the sizing pass.
        enc.close_array();
        CHECK(enc.data().empty());

        // Mutate in place so all recorded pointers remain valid.
        text[2] = 'c';
        binary[1] = 0xBB;
        item[0] = 0x08;
        bytes expected{0x85, 0x63, 'a', 0, 'b', 0x63, 'a', 0, 'c',
                       0x42, 0, 0xAA, 0x42, 0, 0xBB, 0x07};
        if (preferred_float) {
            expected[0] = 0x86;
            expected.insert(expected.end(), {0xF9, 0x3C, 0x00});
        }
        CHECK(encoded(enc.finish()) == expected);
        text[2] = 'd';
        binary[1] = 0xCC;
        CHECK(encoded(enc.data()) == expected);
    }
}

TEST_CASE("map builder move assignment closes the old chain and adopts the new depth",
          "[encoder_state][chained_builder]") {
    with_encoder_pair([](auto& first, auto& second) {
        {
            auto left = first.map();
            auto right = second.map();
            {
                auto child = left[1][2].map();
                child[3] = 4;
                auto next = right[5][6][7].map();
                child = std::move(next);
                left[8] = 9;
                check_error(errc::close_mismatch, [&] { (void)right[8]; });
                child[10] = 11;
            }
            right[12] = 13;
        }
        CHECK(encoded(first.finish()) == bytes{0xA2, 1, 0xA1, 2, 0xA1, 3, 4, 8, 9});
        CHECK(encoded(second.finish()) == bytes{0xA2, 5, 0xA1, 6, 0xA1, 7, 0xA1, 10, 11, 12, 13});
    });
}

TEST_CASE("array builder move assignment transfers a tagged child and its parent map",
          "[encoder_state][chained_builder]") {
    with_encoder_pair([](auto& first, auto& second) {
        {
            auto left = first.map();
            auto right = second.map();
            {
                auto child = left[1][2].array();
                child.add(3);
                child = right[4][5].tag(99).array();
                left[6] = 7;
                check_error(errc::close_mismatch, [&] { (void)right[8]; });
                child << 8 << 9;
            }
            right[10] = 11;
        }
        CHECK(encoded(first.finish()) == bytes{0xA2, 1, 0xA1, 2, 0x81, 3, 6, 7});
        CHECK(encoded(second.finish()) == bytes{0xA2, 4, 0xA1, 5, 0xD8, 99, 0x82, 8, 9, 10, 11});
    });
}

TEST_CASE("key proxy move assignment releases the old chain and keeps the pending key",
          "[encoder_state][chained_builder]") {
    with_encoder_pair([](auto& first, auto& second) {
        {
            auto left = first.map();
            auto right = second.map();
            auto key = left[1];
            key[2] = 3;
            key = right[4][5];
            left[6] = 7;
            check_error(errc::close_mismatch, [&] { (void)right[8]; });
            key = 9;
            right[10] = 11;
        }
        CHECK(encoded(first.finish()) == bytes{0xA2, 1, 0xA1, 2, 3, 6, 7});
        CHECK(encoded(second.finish()) == bytes{0xA2, 4, 0xA1, 5, 9, 10, 11});
    });
}
