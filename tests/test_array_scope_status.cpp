/*
 * tests/test_array_scope_status.cpp
 *
 * R11 regression tests: array_scope must distinguish a normal container end
 * from truncated input, report definite-length sizes immediately, count
 * indefinite-length arrays as they are traversed, and expose whether size()
 * is known yet.
 *
 * Tag: [array_scope][R11]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>

using namespace qcborpp;

namespace {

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

} // namespace

TEST_CASE("R11: definite top-level array has a known size",
          "[array_scope][R11]") {
    const uint8_t data[] = {0x82, 0x01, 0x02};
    decoder dec{const_byte_span{data, sizeof(data)}};
    {
        auto a = dec.array();
        CHECK(a.size() == 2);
        CHECK(a.size_known());
        CHECK(!a.is_indefinite());
        CHECK(int64_t{a.next()} == 1);
        CHECK(int64_t{a.next()} == 2);
        CHECK(a.done());
        CHECK(a.consumed() == 2);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R11: map field and nested arrays get their own sizes",
          "[array_scope][R11]") {
    const uint8_t map_def[] = {
        0xA1, 0x63, 'a','r','r', 0x83, 0x01,0x02,0x03
    };
    decoder dec_map{const_byte_span{map_def, sizeof(map_def)}};
    {
        auto m = dec_map.map();
        auto a = m["arr"].as_array();
        CHECK(a.size() == 3);
        CHECK(a.size_known());
        CHECK(int64_t{a.next()} == 1);
        CHECK(int64_t{a.next()} == 2);
        CHECK(int64_t{a.next()} == 3);
        CHECK(a.done());
    }
    CHECK(!dec_map.finish());

    const uint8_t nested[] = {0x81, 0x83, 0x01,0x02,0x03};
    decoder dec{const_byte_span{nested, sizeof(nested)}};
    {
        auto outer = dec.array();
        CHECK(outer.size() == 1);
        auto inner = outer.next().as_array();
        CHECK(inner.size() == 3);
        CHECK(int64_t{inner.next()} == 1);
        CHECK(int64_t{inner.next()} == 2);
        CHECK(int64_t{inner.next()} == 3);
        CHECK(inner.done());
        CHECK(outer.done());
    }
    CHECK(!dec.finish());
}

TEST_CASE("R11: indefinite arrays become sized after full traversal",
          "[array_scope][R11]") {
    const uint8_t indef[] = {0x9F, 0x01,0x02,0x03, 0xFF};
    decoder dec_indef{const_byte_span{indef, sizeof(indef)}};
    {
        auto a = dec_indef.array();
        CHECK(a.is_indefinite());
        CHECK(!a.size_known());
        CHECK(a.size() == 0);
        while (!a.done()) (void)int64_t{a.next()};
        CHECK(a.size_known());
        CHECK(a.size() == 3);
        CHECK(a.consumed() == 3);
    }
    CHECK(!dec_indef.finish());

    const uint8_t empty_indef[] = {0x9F, 0xFF};
    decoder dec_empty{const_byte_span{empty_indef, sizeof(empty_indef)}};
    {
        auto a = dec_empty.array();
        CHECK(!a.size_known());
        CHECK(a.size() == 0);
        CHECK(a.done());
        CHECK(a.size_known());
        CHECK(a.size() == 0);
    }
    CHECK(!dec_empty.finish());

    const uint8_t map_indef[] = {
        0xA1, 0x63, 'a','r','r', 0x9F, 0x01,0x02,0x03, 0xFF
    };
    decoder dec_map_indef{const_byte_span{map_indef, sizeof(map_indef)}};
    {
        auto m = dec_map_indef.map();
        auto a = m["arr"].as_array();
        CHECK(a.is_indefinite());
        CHECK(!a.size_known());
        CHECK(a.size() == 0);
        while (!a.done()) (void)int64_t{a.next()};
        CHECK(a.size_known());
        CHECK(a.size() == 3);
    }
    CHECK(!dec_map_indef.finish());
}

TEST_CASE("R11: truncated arrays are reported as HIT_END, not done",
          "[array_scope][R11]") {
    const uint8_t trunc[] = {0x83, 0x01};
    decoder dec_trunc{const_byte_span{trunc, sizeof(trunc)}};
    {
        auto a = dec_trunc.array();
        CHECK(a.size() == 3);
        CHECK(a.size_known());
        expect_code(errc::hit_end, [&] {
            while (!a.done()) (void)int64_t{a.next()};
        });
        CHECK(a.consumed() == 1);
    }
    CHECK(dec_trunc.finish().value() == (int)errc::no_more_items);

    const uint8_t empty_trunc[] = {0x83};
    decoder dec_empty_trunc{const_byte_span{empty_trunc, sizeof(empty_trunc)}};
    {
        auto a = dec_empty_trunc.array();
        CHECK(a.size() == 3);
        expect_code(errc::hit_end, [&] { (void)a.done(); });
        CHECK(a.consumed() == 0);
    }
    CHECK(dec_empty_trunc.finish().value() == (int)errc::no_more_items);

    const uint8_t indef_trunc[] = {0x9F, 0x01, 0x02};
    decoder dec_indef_trunc{const_byte_span{indef_trunc, sizeof(indef_trunc)}};
    {
        auto a = dec_indef_trunc.array();
        CHECK(a.is_indefinite());
        CHECK(!a.size_known());
        expect_code(errc::hit_end, [&] {
            while (!a.done()) (void)int64_t{a.next()};
        });
        CHECK(!a.size_known());
        CHECK(a.size() == 0);
        CHECK(a.consumed() == 2);
    }
    CHECK(dec_indef_trunc.finish().value() == (int)errc::no_more_items);

    const uint8_t map_trunc[] = {
        0xA1, 0x63, 'a','r','r', 0x83, 0x01
    };
    decoder dec_map_trunc{const_byte_span{map_trunc, sizeof(map_trunc)}};
    dec_map_trunc.set_force_prefetch(false);
    {
        auto m = dec_map_trunc.map();
        expect_code(errc::no_more_items, [&] {
            auto a = m["arr"].as_array();
            (void)a;
        });
    }
    CHECK(dec_map_trunc.finish().value() == (int)errc::no_more_items);
}

TEST_CASE("R11: a partially read indefinite array stays unknown",
          "[array_scope][R11]") {
    const uint8_t indef[] = {0x9F, 0x01,0x02,0x03, 0xFF};
    decoder dec{const_byte_span{indef, sizeof(indef)}};
    {
        auto a = dec.array();
        CHECK(int64_t{a.next()} == 1);
        CHECK(!a.size_known());
        CHECK(a.size() == 0);
        CHECK(a.consumed() == 1);
    }
    CHECK(!dec.finish());
}
