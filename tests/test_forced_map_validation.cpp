/*
 * tests/test_forced_map_validation.cpp
 *
 * R07 regression tests: forced map()/imap() elements must be 2-element
 * {key, value} pairs.  map() accepts any key type; imap() requires integer
 * keys.  Invalid input throws instead of crashing or silently truncating.
 *
 * Tag: [forced_map][R07]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstring>
#include <vector>

using namespace qcborpp;

namespace {

template <class F>
void expect_61(F&& f) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::unexpected_type);
    }
    CHECK(threw);
}

std::vector<uint8_t> enc_static(const cbor_ref& value) {
    uint8_t buf[256] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {{"m", value}});
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<uint8_t> enc_dynamic(const cbor_ref& value) {
    dynamic_encoder enc({{"m", value}});
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

void check_bytes(const std::vector<uint8_t>& expected,
                 const std::vector<uint8_t>& actual) {
    REQUIRE(actual.size() == expected.size());
    CHECK(std::memcmp(actual.data(), expected.data(), actual.size()) == 0);
}

} // namespace

TEST_CASE("R07: forced map rejects malformed pairs",
          "[forced_map][R07]") {
    expect_61([] { (void)map({1, 2}); });          // scalar element
    expect_61([] { (void)map({{"a"}}); });         // one element
    expect_61([] { (void)map({{"a", 1, 2}}); });   // three elements
    expect_61([] { (void)map({{"a", 1}, 2}); });   // second element scalar
    expect_61([] { (void)imap({{"a", 1}}); });     // imap wants int keys
    expect_61([] { (void)imap({{true, 1}}); });    // bool is not int
    expect_61([] { (void)map({{"a", map({1, 2})}}); }); // nested invalid
}

TEST_CASE("R07: map() accepts any key type, including mixed keys",
          "[forced_map][R07]") {
    const std::vector<uint8_t> expected = {
        0xA1, 0x61, 0x6D,                   // {"m":
        0xA2, 0x61, 0x61, 0x01, 0x02, 0x61, 0x62 //   {"a":1, 2:"b"}}
    };
    const auto v = map({{"a", 1}, {2, "b"}});
    check_bytes(expected, enc_static(v));
    check_bytes(expected, enc_dynamic(v));

    // map() with an integer key is legal (general map, unlike imap()).
    const std::vector<uint8_t> int_key = {
        0xA1, 0x61, 0x6D, 0xA1, 0x01, 0x61, 0x76
    };
    const auto ik = map({{1, "v"}});
    check_bytes(int_key, enc_static(ik));
    check_bytes(int_key, enc_dynamic(ik));
}

TEST_CASE("R07: imap() accepts int64 and uint64 keys",
          "[forced_map][R07]") {
    const std::vector<uint8_t> expected = {
        0xA1, 0x61, 0x6D, 0xA1, 0x01, 0x61, 0x76
    };
    const auto i1 = imap({{int64_t(1), "v"}});
    check_bytes(expected, enc_static(i1));
    check_bytes(expected, enc_dynamic(i1));

    const auto i2 = imap({{uint64_t(1), "v"}});
    check_bytes(expected, enc_static(i2));
    check_bytes(expected, enc_dynamic(i2));
}

TEST_CASE("R07: empty and valid nested forced maps still encode",
          "[forced_map][R07]") {
    const std::vector<uint8_t> empty = {
        0xA1, 0x61, 0x6D, 0xA0
    };
    const auto e = map({});
    check_bytes(empty, enc_static(e));
    check_bytes(empty, enc_dynamic(e));

    const std::vector<uint8_t> nested = {
        0xA1, 0x61, 0x6D, 0xA1, 0x61, 0x61, 0xA1, 0x61, 0x62, 0x01
    };
    const auto n = map({{"a", map({{"b", 1}})}});
    check_bytes(nested, enc_static(n));
    check_bytes(nested, enc_dynamic(n));
}
