/*
 * tests/test_merge_validation.cpp
 *
 * R08 regression tests: map_builder::merge(initializer_list) must write every
 * cbor_ref key/value kind through the complete writer, validate pair shape, and
 * never silently skip, truncate, or shift a key/value.
 *
 * Tag: [merge][R08]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <chrono>
#include <cstring>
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

template <class F>
void expect_61(F f) {
    bool threw = false;
    try { with_static(f); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::unexpected_type);
    }
    CHECK(threw);

    threw = false;
    try { with_dynamic(f); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::unexpected_type);
    }
    CHECK(threw);
}

} // namespace

TEST_CASE("R08: merge writes unsigned, bytes, time, days, list and imap values",
          "[merge][R08]") {
    const std::vector<uint8_t> u_wire = {0xA1, 0x61, 0x75, 0x05};
    auto u_s = with_static([](auto& m) { m.merge({{"u", uint64_t(5)}}); });
    auto u_d = with_dynamic([](auto& m) { m.merge({{"u", uint64_t(5)}}); });
    check_bytes(u_wire, u_s);
    check_bytes(u_wire, u_d);

    const uint8_t raw[] = {1, 2, 3};
    const std::vector<uint8_t> b_wire = {
        0xA1, 0x61, 0x62, 0x43, 0x01, 0x02, 0x03
    };
    auto b_s = with_static([&](auto& m) {
        m.merge({{"b", const_byte_span{raw, sizeof(raw)}}});
    });
    auto b_d = with_dynamic([&](auto& m) {
        m.merge({{"b", const_byte_span{raw, sizeof(raw)}}});
    });
    check_bytes(b_wire, b_s);
    check_bytes(b_wire, b_d);

    auto tp = std::chrono::system_clock::time_point{
        std::chrono::seconds(1700000000)};
    auto t_s = with_static([&](auto& m) { m.merge({{"t", tp}}); });
    auto t_d = with_dynamic([&](auto& m) { m.merge({{"t", tp}}); });
    check_bytes(t_s, t_d);
    {
        decoder dec(const_byte_span{t_s.data(), t_s.size()});
        auto dm = dec.map();
        CHECK(dm["t"].as_date_epoch() == 1700000000);
        dec.finish();
    }

    std::chrono::duration<int64_t, std::ratio<86400>> days(30);
    auto d_s = with_static([&](auto& m) { m.merge({{"d", days}}); });
    auto d_d = with_dynamic([&](auto& m) { m.merge({{"d", days}}); });
    check_bytes(d_s, d_d);
    {
        decoder dec(const_byte_span{d_s.data(), d_s.size()});
        auto dm = dec.map();
        CHECK(dm["d"].as_days_epoch() == 30);
        dec.finish();
    }

    cbor_ref list_val{1, 2};
    const std::vector<uint8_t> l_wire = {0xA1, 0x61, 0x6C, 0x82, 0x01, 0x02};
    auto l_s = with_static([&](auto& m) { m.merge({{"l", list_val}}); });
    auto l_d = with_dynamic([&](auto& m) { m.merge({{"l", list_val}}); });
    check_bytes(l_wire, l_s);
    check_bytes(l_wire, l_d);

    const std::vector<uint8_t> im_wire = {
        0xA1, 0x62, 0x69, 0x6D, 0xA1, 0x01, 0x61, 0x78
    };
    auto im_s = with_static([](auto& m) {
        m.merge({{"im", imap({{1, "x"}})}});
    });
    auto im_d = with_dynamic([](auto& m) {
        m.merge({{"im", imap({{1, "x"}})}});
    });
    check_bytes(im_wire, im_s);
    check_bytes(im_wire, im_d);
}

TEST_CASE("R08: merge writes nested maps and arrays completely",
          "[merge][R08]") {
    const std::vector<uint8_t> n_wire = {
        0xA1, 0x61, 0x6E, 0xA1, 0x61, 0x78, 0x05
    };
    auto n_s = with_static([](auto& m) {
        m.merge({{"n", map({{"x", uint64_t(5)}})}});
    });
    auto n_d = with_dynamic([](auto& m) {
        m.merge({{"n", map({{"x", uint64_t(5)}})}});
    });
    check_bytes(n_wire, n_s);
    check_bytes(n_wire, n_d);

    const std::vector<uint8_t> a_wire = {
        0xA1, 0x61, 0x61, 0x83, 0x05, 0xA1, 0x61, 0x78, 0x01, 0x02
    };
    auto a_s = with_static([](auto& m) {
        m.merge({{"a", arr({uint64_t(5), map({{"x", 1}}), 2})}});
    });
    auto a_d = with_dynamic([](auto& m) {
        m.merge({{"a", arr({uint64_t(5), map({{"x", 1}}), 2})}});
    });
    check_bytes(a_wire, a_s);
    check_bytes(a_wire, a_d);
}

TEST_CASE("R08: merge supports any key type and keeps key/value aligned",
          "[merge][R08]") {
    const std::vector<uint8_t> int_key = {0xA1, 0x01, 0x61, 0x76};
    auto ik_s = with_static([](auto& m) { m.merge({{1, "v"}}); });
    auto ik_d = with_dynamic([](auto& m) { m.merge({{1, "v"}}); });
    check_bytes(int_key, ik_s);
    check_bytes(int_key, ik_d);

    const std::vector<uint8_t> mixed = {
        0xA2, 0x61, 0x61, 0x01, 0x02, 0x61, 0x62
    };
    auto mix_s = with_static([](auto& m) {
        m.merge({{"a", 1}, {2, "b"}});
    });
    auto mix_d = with_dynamic([](auto& m) {
        m.merge({{"a", 1}, {2, "b"}});
    });
    check_bytes(mixed, mix_s);
    check_bytes(mixed, mix_d);

    // Regression: an unsupported value must not turn the next key into a value.
    const std::vector<uint8_t> aligned = {
        0xA2, 0x61, 0x75, 0x05, 0x61, 0x78, 0x01
    };
    auto al_s = with_static([](auto& m) {
        m.merge({{"u", uint64_t(5)}, {"x", 1}});
    });
    auto al_d = with_dynamic([](auto& m) {
        m.merge({{"u", uint64_t(5)}, {"x", 1}});
    });
    check_bytes(aligned, al_s);
    check_bytes(aligned, al_d);
    {
        const std::vector<uint8_t> big_wire = {
            0xA1, 0x61, 0x75, 0x1B,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
        };
        auto big_s = with_static([](auto& m) {
            m.merge({{"u", uint64_t(18446744073709551615ULL)}});
        });
        auto big_d = with_dynamic([](auto& m) {
            m.merge({{"u", uint64_t(18446744073709551615ULL)}});
        });
        check_bytes(big_wire, big_s);
        check_bytes(big_wire, big_d);
        decoder dec(const_byte_span{big_s.data(), big_s.size()});
        auto dm = dec.map();
        CHECK(dm["u"].as_uint64() == 18446744073709551615ULL);
        dec.finish();
    }

    {
        decoder dec(const_byte_span{al_s.data(), al_s.size()});
        auto dm = dec.map();
        CHECK(dm["u"].as_int64() == 5);
        CHECK(dm["x"].as_int64() == 1);
        dec.finish();
    }
}

TEST_CASE("R08: merge rejects malformed pairs instead of skipping them",
          "[merge][R08]") {
    expect_61([](auto& m) { m.merge({1, 2}); });          // scalar
    expect_61([](auto& m) { m.merge({{"a"}}); });         // one element
    expect_61([](auto& m) { m.merge({{"a", 1, 2}}); });   // three elements
    expect_61([](auto& m) { m.merge({{"ok", 1}, 2}); });  // second scalar

    // Empty merge stays a no-op.
    const std::vector<uint8_t> empty = {0xA0};
    auto e_s = with_static([](auto& m) { m.merge({}); });
    auto e_d = with_dynamic([](auto& m) { m.merge({}); });
    check_bytes(empty, e_s);
    check_bytes(empty, e_d);
}
