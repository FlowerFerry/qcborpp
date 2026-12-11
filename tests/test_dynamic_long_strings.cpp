/*
 * tests/test_dynamic_long_strings.cpp
 *
 * R05 regression tests: dynamic_encoder must not truncate string lengths
 * to 16 bits.  Compares copied text/bytes, zero-copy references, and
 * add_encoded against the static encoder / QCBOR output.
 *
 * Tag: [dynamic_long_strings][R05]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstring>
#include <string>
#include <vector>

using namespace qcborpp;

namespace {

std::vector<uint8_t> static_text(size_t n) {
    std::string s(n, 'a');
    std::vector<uint8_t> buf(n + 64);
    encoder enc(byte_span{buf.data(), buf.size()});
    enc.add_text(s);
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<uint8_t> static_bytes(const std::vector<uint8_t>& bytes) {
    std::vector<uint8_t> buf(bytes.size() + 64);
    encoder enc(byte_span{buf.data(), buf.size()});
    enc.add_bytes(const_byte_span{bytes.data(), bytes.size()});
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

void check_equal(const std::vector<uint8_t>& expected, const_byte_span actual) {
    REQUIRE(actual.size() == expected.size());
    CHECK(std::memcmp(actual.data(), expected.data(), actual.size()) == 0);
}

// A valid definite-length array of `total` bytes: 0x9A + 4-byte count
// followed by count zero integers.
std::vector<uint8_t> encoded_array(size_t total) {
    REQUIRE(total >= 5);
    const uint32_t count = static_cast<uint32_t>(total - 5);
    std::vector<uint8_t> v;
    v.reserve(total);
    v.push_back(0x9A);
    v.push_back(static_cast<uint8_t>(count >> 24));
    v.push_back(static_cast<uint8_t>(count >> 16));
    v.push_back(static_cast<uint8_t>(count >> 8));
    v.push_back(static_cast<uint8_t>(count));
    v.insert(v.end(), count, 0x00);
    REQUIRE(v.size() == total);
    return v;
}

constexpr size_t kSizes[] = {65535, 65536, 70000, 131072};

} // namespace

TEST_CASE("R05: add_text handles 16-bit boundary and beyond",
          "[dynamic_long_strings][R05]") {
    for (size_t n : kSizes) {
        std::string s(n, 'a');
        dynamic_encoder enc;
        enc.add_text(s);
        check_equal(static_text(n), enc.finish());
    }
}

TEST_CASE("R05: add_bytes handles 16-bit boundary and opcode-like data",
          "[dynamic_long_strings][R05]") {
    for (size_t n : kSizes) {
        std::vector<uint8_t> bytes(n, 0x00);
        dynamic_encoder enc;
        enc.add_bytes(const_byte_span{bytes.data(), bytes.size()});
        check_equal(static_bytes(bytes), enc.finish());
    }
    for (size_t n : kSizes) {
        std::vector<uint8_t> bytes(n, 0x01);
        dynamic_encoder enc;
        enc.add_bytes(const_byte_span{bytes.data(), bytes.size()});
        check_equal(static_bytes(bytes), enc.finish());
    }
}

TEST_CASE("R05: add_text_ref handles 16-bit boundary and beyond",
          "[dynamic_long_strings][R05]") {
    for (size_t n : kSizes) {
        std::string s(n, 'a');
        dynamic_encoder enc;
        enc.add_text_ref(std::string_view{s});
        check_equal(static_text(n), enc.finish());
    }
}

TEST_CASE("R05: add_bytes_ref handles 16-bit boundary and beyond",
          "[dynamic_long_strings][R05]") {
    for (size_t n : kSizes) {
        std::vector<uint8_t> bytes(n, 0x01);
        dynamic_encoder enc;
        enc.add_bytes_ref(const_byte_span{bytes.data(), bytes.size()});
        check_equal(static_bytes(bytes), enc.finish());
    }
}

TEST_CASE("R05: add_encoded handles 16-bit encoded length",
          "[dynamic_long_strings][R05]") {
    for (size_t n : kSizes) {
        const auto blob = encoded_array(n);
        dynamic_encoder enc;
        enc.add_encoded(encoded_item{
            const_byte_span{blob.data(), blob.size()}});
        check_equal(blob, enc.finish());
    }
}
