/*
 * tests/test_merge_literal_overload.cpp
 *
 * R03 regression tests: single-pair basic_map_builder::merge() must encode
 * const char* / string literals as CBOR text instead of selecting the bool
 * overload, and must produce the same wire bytes as basic_key_proxy::operator=
 * for every scalar value type.  Shared by both encoders (static and dynamic).
 *
 * Tag: [merge_literal][R03]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace qcborpp;

namespace {

template <class F>
std::vector<uint8_t> with_static(F f) {
    uint8_t buf[512] = {};
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        f(m);
    }
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

template <class F>
std::vector<uint8_t> with_dynamic(F f) {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        f(m);
    }
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

void check_bytes(const std::vector<uint8_t>& expected,
                 const std::vector<uint8_t>& actual) {
    REQUIRE(actual.size() == expected.size());
    CHECK(std::memcmp(actual.data(), expected.data(), actual.size()) == 0);
}

// Single-pair merge(key, value) and key assignment must encode identically in
// both encoders.
template <class T>
void expect_merge_matches_assign(const char* label, T&& v) {
    INFO(label);
    const auto merge_s  = with_static([&](auto& m) { m.merge("k", v); });
    const auto assign_s = with_static([&](auto& m) { m["k"] = v; });
    const auto merge_d  = with_dynamic([&](auto& m) { m.merge("k", v); });
    const auto assign_d = with_dynamic([&](auto& m) { m["k"] = v; });

    check_bytes(assign_s, merge_s);
    check_bytes(merge_s, merge_d);
    check_bytes(assign_d, merge_d);
}

// Detects whether single-pair merge(key, T) is callable without ambiguity.
template <typename M, typename T, typename = void>
struct merge_accepts : std::false_type {};
template <typename M, typename T>
struct merge_accepts<M, T, std::void_t<
    decltype(std::declval<M&>().merge("k", std::declval<T>()))>> : std::true_type {};

// unsigned int must resolve like basic_key_proxy::operator=(unsigned int).
template <typename Enc>
void check_unsigned_merge() {
    if constexpr (merge_accepts<basic_map_builder<Enc>, unsigned int>::value) {
        expect_merge_matches_assign("unsigned int", 5u);
        const std::vector<uint8_t> expected = {0xA1, 0x61, 0x6B, 0x05};
        check_bytes(expected, with_static([](auto& m) { m.merge("k", 5u); }));
        check_bytes(expected, with_dynamic([](auto& m) { m.merge("k", 5u); }));
    }
}

} // namespace

TEST_CASE("R03: merge with a string literal encodes text, not bool",
          "[merge_literal][R03]") {
    // Reported repro: {"a":true,"b":"text","c":"text"} must become
    // {"a":"text","b":"text","c":"text"}.
    const std::vector<uint8_t> expected = {
        0xA3,
        0x61, 0x61, 0x64, 0x74, 0x65, 0x78, 0x74,
        0x61, 0x62, 0x64, 0x74, 0x65, 0x78, 0x74,
        0x61, 0x63, 0x64, 0x74, 0x65, 0x78, 0x74,
    };

    auto repro = [](auto& m) {
        m.merge("a", "text");
        m["b"] = "text";
        m.merge({{"c", "text"}});
    };
    const auto static_bytes  = with_static(repro);
    const auto dynamic_bytes = with_dynamic(repro);
    check_bytes(expected, static_bytes);
    check_bytes(expected, dynamic_bytes);

    for (const auto& bytes : {static_bytes, dynamic_bytes}) {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        {
            auto m = dec.map();
            CHECK(m["a"].type() == cbor_type::text_string);
            CHECK(m["a"].as_string() == "text");
            CHECK(m["b"].type() == cbor_type::text_string);
            CHECK(m["b"].as_string() == "text");
            CHECK(m["c"].type() == cbor_type::text_string);
            CHECK(m["c"].as_string() == "text");
        }
        CHECK(!dec.finish());
    }

    // A const char* variable takes the same path as the literal.
    const char* literal_text = "text";
    expect_merge_matches_assign("const char* variable", literal_text);

    // Empty string literal must encode text(0), not true.
    const std::vector<uint8_t> empty_expected = {0xA1, 0x61, 0x6B, 0x60};
    const auto static_empty  = with_static([](auto& m) { m.merge("k", ""); });
    const auto dynamic_empty = with_dynamic([](auto& m) { m.merge("k", ""); });
    check_bytes(empty_expected, static_empty);
    check_bytes(empty_expected, dynamic_empty);
    {
        decoder dec(const_byte_span{static_empty.data(), static_empty.size()});
        {
            auto m = dec.map();
            CHECK(m["k"].type() == cbor_type::text_string);
            CHECK(m["k"].as_string().empty());
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R03: merge keeps string_view, bool and nullptr encodings",
          "[merge_literal][R03]") {
    const std::vector<uint8_t> text_expected = {
        0xA1, 0x61, 0x6B, 0x64, 0x74, 0x65, 0x78, 0x74
    };
    expect_merge_matches_assign("string_view", std::string_view{"text"});
    check_bytes(text_expected,
                with_static([&](auto& m) { m.merge("k", std::string_view{"text"}); }));
    check_bytes(text_expected,
                with_dynamic([&](auto& m) { m.merge("k", std::string_view{"text"}); }));

    expect_merge_matches_assign("bool true", true);
    expect_merge_matches_assign("bool false", false);
    expect_merge_matches_assign("nullptr", nullptr);

    const std::vector<uint8_t> true_expected  = {0xA1, 0x61, 0x6B, 0xF5};
    const std::vector<uint8_t> false_expected = {0xA1, 0x61, 0x6B, 0xF4};
    const std::vector<uint8_t> null_expected  = {0xA1, 0x61, 0x6B, 0xF6};
    check_bytes(true_expected,
                with_static([](auto& m) { m.merge("k", true); }));
    check_bytes(false_expected,
                with_static([](auto& m) { m.merge("k", false); }));
    check_bytes(null_expected,
                with_static([](auto& m) { m.merge("k", nullptr); }));
    check_bytes(true_expected,
                with_dynamic([](auto& m) { m.merge("k", true); }));
    check_bytes(null_expected,
                with_dynamic([](auto& m) { m.merge("k", nullptr); }));

    {
        decoder dec(const_byte_span{true_expected.data(), true_expected.size()});
        {
            auto m = dec.map();
            CHECK(m["k"].type() == cbor_type::true_v);
        }
        CHECK(!dec.finish());
    }
    {
        decoder dec(const_byte_span{null_expected.data(), null_expected.size()});
        {
            auto m = dec.map();
            CHECK(m["k"].type() == cbor_type::null_v);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R03: single-pair merge matches operator= for every scalar type",
          "[merge_literal][R03]") {
    const uint8_t raw[] = {1, 2, 3};

    expect_merge_matches_assign("int 42", 42);
    expect_merge_matches_assign("int64_t min", std::numeric_limits<int64_t>::min());
    expect_merge_matches_assign("uint64_t max", std::numeric_limits<uint64_t>::max());
    expect_merge_matches_assign("double 1.5", 1.5);
    expect_merge_matches_assign("bool true", true);
    expect_merge_matches_assign("string_view", std::string_view{"text"});
    expect_merge_matches_assign("string literal", "text");
    expect_merge_matches_assign("empty literal", "");
    expect_merge_matches_assign("empty string_view", std::string_view{});
    expect_merge_matches_assign("nullptr", nullptr);
    expect_merge_matches_assign("byte_span", const_byte_span{raw, sizeof(raw)});
    expect_merge_matches_assign(
        "time_point",
        std::chrono::system_clock::time_point{std::chrono::seconds(1700000000)});
    expect_merge_matches_assign(
        "days", std::chrono::duration<int64_t, std::ratio<86400>>(30));
}

TEST_CASE("R03: single-pair merge accepts unsigned int like operator=",
          "[merge_literal][R03]") {
    CHECK(merge_accepts<map_builder, unsigned int>::value);
    CHECK(merge_accepts<dynamic_map_builder, unsigned int>::value);
    check_unsigned_merge<encoder>();
    check_unsigned_merge<dynamic_encoder>();
}
