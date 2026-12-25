/*
 * tests/test_byte_string_keys.cpp
 *
 * R11 regression tests: byte-string map keys must not be silently dropped by
 * the prefetch cache. The map size must count them, duplicates must be
 * detected and reported, and text/integer APIs must stay unaffected.
 *
 * Covered:
 *   - single byte-string key (A1 41 01 02) and empty byte-string key
 *   - mixed text / int / byte-string / empty-byte keys
 *   - duplicate byte-string keys (normal and empty key)
 *   - byte-string keys that differ only by length are distinct
 *   - byte-string "a" and text "a" are distinct keys
 *
 * Tag: [byte_keys][R11]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string_view>
#include <variant>
#include <vector>

using namespace qcborpp;

namespace {

template <class F>
void expect_r11_code(errc code, F&& f, const char* what) {
    INFO(what);
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

} // namespace

TEST_CASE("R11: single byte-string key is counted by prefetch",
          "[byte_keys][R11]") {
    uint8_t key[] = {1};
    dynamic_encoder enc({{const_byte_span{key, 1}, 2}});
    const auto data = enc.finish();

    // The encoder allows writing this map: { h'01': 2 }
    REQUIRE(data.size() == 4);
    CHECK(data.data()[0] == 0xA1);
    CHECK(data.data()[1] == 0x41);
    CHECK(data.data()[2] == 0x01);
    CHECK(data.data()[3] == 0x02);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 1);
            CHECK_FALSE(m.empty());
        }
        CHECK_FALSE(dec.finish());
    }

    // Empty byte-string key: A1 40 02.
    const uint8_t empty_key[] = {0xA1, 0x40, 0x02};
    for (bool prefetch : {true, false}) {
        INFO("empty key force_prefetch=" << prefetch);
        decoder dec{const_byte_span{empty_key, sizeof(empty_key)}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 1);
            CHECK_FALSE(m.empty());
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R11: mixed key types are counted and text/int APIs unaffected",
          "[byte_keys][R11]") {
    uint8_t b1[] = {1, 2};
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("t"); enc.add_int64(1);
    enc.add_int64(5);  enc.add_int64(2);
    enc.add_bytes(const_byte_span{b1, 2});      enc.add_int64(3);
    enc.add_bytes(const_byte_span{nullptr, 0}); enc.add_int64(4);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 4);
            CHECK_FALSE(m.empty());
            CHECK(m.contains("t"));
            CHECK(m.contains(int64_t{5}));
            CHECK(m["t"].as_int64() == 1);
            CHECK(m[5].as_int64() == 2);

            int text_n = 0;
            m.for_each([&](std::string_view k, decoded_item v) {
                ++text_n;
                CHECK(k == "t");
                CHECK(v.value.int64_val == 1);
            });
            CHECK(text_n == 1);

            int int_n = 0;
            m.for_each_int([&](int64_t k, decoded_item v) {
                ++int_n;
                CHECK(k == 5);
                CHECK(v.value.int64_val == 2);
            });
            CHECK(int_n == 1);

            int typed_n = 0;
            m.for_each_integer(
                [&](std::variant<int64_t, uint64_t> k, decoded_item v) {
                    ++typed_n;
                    const auto* p = std::get_if<int64_t>(&k);
                    REQUIRE(p != nullptr);
                    CHECK(*p == 5);
                    CHECK(v.value.int64_val == 2);
                });
            CHECK(typed_n == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R11: duplicate byte-string keys are detected", "[byte_keys][R11]") {
    uint8_t k1[] = {1};
    dynamic_encoder enc;
    enc.open_map();
    enc.add_bytes(const_byte_span{k1, 1}); enc.add_int64(1);
    enc.add_bytes(const_byte_span{k1, 1}); enc.add_int64(2);
    enc.add_text("b"); enc.add_int64(3);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_r11_code(errc::duplicate_label,
                            [&] { (void)m.size(); }, "size()");
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));

            // Normal sibling keys keep working.
            CHECK(m["b"].as_int64() == 3);
            CHECK(m.contains("b"));

            // Aggregate traversals report the duplicate too.
            expect_r11_code(errc::duplicate_label,
                            [&] { m.for_each([&](std::string_view, decoded_item) {}); },
                            "for_each()");
            expect_r11_code(errc::duplicate_label,
                            [&] { m.for_each_int([&](int64_t, decoded_item) {}); },
                            "for_each_int()");
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }

    // Duplicate empty byte-string keys: A2 40 01 40 02.
    const uint8_t dup_empty[] = {0xA2, 0x40, 0x01, 0x40, 0x02};
    for (bool prefetch : {true, false}) {
        INFO("dup empty force_prefetch=" << prefetch);
        decoder dec{const_byte_span{dup_empty, sizeof(dup_empty)}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_r11_code(errc::duplicate_label,
                            [&] { (void)m.size(); }, "empty-key size()");
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
}

TEST_CASE("R11: byte-string keys are distinct by length and from text keys",
          "[byte_keys][R11]") {
    uint8_t k1[] = {1};
    uint8_t k2[] = {1, 0};
    uint8_t ka[] = {'a'};
    dynamic_encoder enc;
    enc.open_map();
    enc.add_bytes(const_byte_span{k1, 1}); enc.add_int64(1);
    enc.add_bytes(const_byte_span{k2, 2}); enc.add_int64(2);
    enc.add_text("a"); enc.add_int64(3);
    enc.add_bytes(const_byte_span{ka, 1}); enc.add_int64(4);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 4);           // no false duplicate
            CHECK_FALSE(m.empty());
            CHECK(m.contains("a"));
            CHECK(m["a"].as_int64() == 3);  // text key, not the byte key

            // for_each sees the text key only, not byte keys spelled "a".
            int text_n = 0;
            m.for_each([&](std::string_view k, decoded_item v) {
                ++text_n;
                CHECK(k == "a");
                CHECK(v.value.int64_val == 3);
            });
            CHECK(text_n == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}
