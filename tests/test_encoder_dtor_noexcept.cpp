/*
 * tests/test_encoder_dtor_noexcept.cpp
 *
 * R06 regression tests: encoder scope destructors must not throw (which
 * would call std::terminate).  Buffer-too-small errors must survive the
 * cleanup and be reported by finish().
 *
 * Tag: [encoder_dtor][R06]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <string>

using namespace qcborpp;

namespace {

template <class F>
void expect_code(F&& f, errc code) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

const std::string kBig(100, 'x');

} // namespace

TEST_CASE("R06: map builder destructor does not throw on buffer error",
          "[encoder_dtor][R06]") {
    uint8_t buf[4] = {};
    encoder enc(byte_span{buf, sizeof(buf)});

    expect_code([&] {
        auto m = enc.map();
        m["a"] = kBig;
    }, errc::buffer_too_small);

    expect_code([&] { enc.finish(); }, errc::buffer_too_small);
}

TEST_CASE("R06: array builder destructor does not throw on buffer error",
          "[encoder_dtor][R06]") {
    uint8_t buf[4] = {};
    encoder enc(byte_span{buf, sizeof(buf)});

    expect_code([&] {
        auto a = enc.array();
        a.add(kBig);
    }, errc::buffer_too_small);

    expect_code([&] { enc.finish(); }, errc::buffer_too_small);
}

TEST_CASE("R06: nested key proxy destructor does not throw on buffer error",
          "[encoder_dtor][R06]") {
    uint8_t buf[8] = {};
    encoder enc(byte_span{buf, sizeof(buf)});

    expect_code([&] {
        auto m = enc.map();
        auto p = m["a"];
        p["b"] = kBig;
    }, errc::buffer_too_small);

    expect_code([&] { enc.finish(); }, errc::buffer_too_small);
}

TEST_CASE("R06: move assignment from a moved-from builder is safe",
          "[encoder_dtor][R06]") {
    uint8_t buf[64] = {};
    encoder enc(byte_span{buf, sizeof(buf)});

    {
        auto a1 = enc.array();
        auto a2 = std::move(a1);   // a1.enc_ is now null
        a1 = std::move(a2);        // target must not dereference null
        a1.add(1);
    }

    auto out = enc.finish();
    CHECK(out.size() == 2);    // 81 01
}

TEST_CASE("R06: normal RAII close still works",
          "[encoder_dtor][R06]") {
    uint8_t buf[64] = {};
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["a"] = 1;
    }
    auto out = enc.finish();
    CHECK(out.size() == 4);  // A1 61 61 01

    uint8_t abuf[64] = {};
    encoder aenc(byte_span{abuf, sizeof(abuf)});
    {
        auto a = aenc.array();
        a.add(1);
    }
    auto aout = aenc.finish();
    CHECK(aout.size() == 2); // 81 01
}

