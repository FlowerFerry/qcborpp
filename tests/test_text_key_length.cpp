/*
 * tests/test_text_key_length.cpp
 *
 * R10 regression tests: empty and embedded-NUL text labels must be looked up
 * by length, not by a null-terminated C string.  Scalar getters work in both
 * prefetch modes; entering such labels as containers is rejected explicitly.
 *
 * Tag: [text_key][R10]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <string_view>
#include <vector>

using namespace qcborpp;

namespace {

constexpr std::string_view k_empty("", 0);
constexpr std::string_view kNul("a\0b", 3);
constexpr std::string_view kANul("a\0", 2);
constexpr std::string_view kA("a", 1);
constexpr std::string_view kNormal("normal", 6);

template <class F>
void expect_code(errc code, F&& f) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

std::vector<uint8_t> encode_int_map() {
    uint8_t buf[512] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {
        {kA, 333},
        {k_empty, 111},
        {kNul, 222},
        {kANul, 444},
        {kNormal, 555},
    });
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<uint8_t> encode_string_map() {
    uint8_t buf[512] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {
        {kA, "A"},
        {k_empty, "EMPTY"},
        {kNul, "NULB"},
        {kANul, "NULA"},
        {kNormal, "NORMAL"},
    });
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<uint8_t> encode_nested_special_map() {
    uint8_t buf[512] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {
        {"a", map({{k_empty, 111}, {kNul, 222}, {kA, 9}})}
    });
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

} // namespace

TEST_CASE("R10: scalar lookups preserve empty and NUL text labels",
          "[text_key][R10]") {
    const auto ints = encode_int_map();
    const auto strings = encode_string_map();

    for (bool prefetch : {true, false}) {
        decoder di{const_byte_span{ints.data(), ints.size()}};
        di.set_force_prefetch(prefetch);
        {
            auto m = di.map();
            CHECK(int64_t{m[k_empty]} == 111);
            CHECK(int64_t{m[kNul]} == 222);
            CHECK(int64_t{m[kANul]} == 444);
            CHECK(int64_t{m[kA]} == 333);
            CHECK(int64_t{m[kNormal]} == 555);
            CHECK(m.get_or(k_empty, int64_t(-1)) == 111);
            CHECK(m.get_or(kNul, int64_t(-1)) == 222);
            CHECK(m.try_get<int64_t>(k_empty).value() == 111);
            CHECK(m.try_get<int64_t>(kNul).value() == 222);
        }
        CHECK(!di.finish());

        decoder ds{const_byte_span{strings.data(), strings.size()}};
        ds.set_force_prefetch(prefetch);
        {
            auto m = ds.map();
            CHECK(std::string_view{m[k_empty]} == "EMPTY");
            CHECK(std::string_view{m[kNul]} == "NULB");
            CHECK(std::string_view{m[kANul]} == "NULA");
            CHECK(std::string_view{m[kA]} == "A");
            CHECK(std::string_view{m[kNormal]} == "NORMAL");
        }
        CHECK(!ds.finish());
    }
}

TEST_CASE("R10: missing empty/NUL labels report label_not_found",
          "[text_key][R10]") {
    uint8_t buf[256] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {{"a", 1}});
    auto data = enc.finish();
    for (bool prefetch : {true, false}) {
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_code(errc::label_not_found,
                        [&] { (void)int64_t{m[k_empty]}; });
            expect_code(errc::label_not_found,
                        [&] { (void)int64_t{m[kNul]}; });
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R10: empty and NUL labels cannot be entered as containers",
          "[text_key][R10]") {
    uint8_t buf[512] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {
        {k_empty, map({{"x", 1}})},
        {kNul, arr({1, 2})},
        {"a", map({{"x", 3}})},
        {kNormal, 555},
    });
    auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_code(errc::unexpected_type, [&] { (void)m[k_empty].as_map(); });
            expect_code(errc::unexpected_type, [&] { (void)m[kNul].as_array(); });
            expect_code(errc::unexpected_type, [&] { (void)m[k_empty]["x"]; });
            auto normal = m[kA].as_map();
            CHECK(int64_t{normal["x"]} == 3);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R10: chained special labels resolve scalars, reject containers",
          "[text_key][R10]") {
    const auto data = encode_nested_special_map();
    for (bool prefetch : {true, false}) {
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            auto a = m[kA];
            CHECK(int64_t{a[k_empty]} == 111);
            CHECK(int64_t{a[kNul]} == 222);
            CHECK(int64_t{a[kA]} == 9);
            expect_code(errc::unexpected_type, [&] { (void)a[k_empty].as_map(); });
            expect_code(errc::unexpected_type, [&] { (void)a[kNul]["x"]; });
        }
        CHECK(!dec.finish());
    }
}
