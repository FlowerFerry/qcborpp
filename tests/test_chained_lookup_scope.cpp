/*
 * tests/test_chained_lookup_scope.cpp
 *
 * R09 regression tests: chained item_proxy lookups must enter the parent map,
 * unify text/integer subkeys, and restore the decoder cursor when the proxy
 * chain is destroyed.  finish() must be clean after every scope ends.
 *
 * Tag: [chained_lookup][R09]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstring>
#include <vector>

using namespace qcborpp;

namespace {

std::vector<uint8_t> make_data() {
    uint8_t buf[1024] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, {
        {"a", map({
            {"b", 42},
            {"sibling", "inner"},
            {"sub", map({
                {"c", 7},
                {0, 8},
                {"items", arr({1, 2, 3})}
            })},
            {0, map({{"c", 7}})}
        })},
        {"sibling", "outer"},
        {0, map({{"c", 99}})}
    });
    auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

} // namespace

TEST_CASE("R09: text chain restores map scope and finish is clean",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    for (bool prefetch : {true, false}) {
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(int64_t{m["a"]["b"]} == 42);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R09: sibling lookup after a text chain uses the parent map",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    for (bool prefetch : {true, false}) {
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(int64_t{m["a"]["b"]} == 42);
            CHECK(std::string_view{m["sibling"]} == "outer");
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R09: integer and mixed chains enter the correct parent map",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    decoder dec{const_byte_span{data.data(), data.size()}};
    {
        auto m = dec.map();
        // Root int key 0 holds 99; the nested one inside "a" holds 7.
        CHECK(int64_t{m["a"][0]["c"]} == 7);
        CHECK(int64_t{m["a"]["sub"]["c"]} == 7);
        CHECK(int64_t{m["a"]["sub"][0]} == 8);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R09: stored and copied chain proxies unwind exactly once",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    decoder dec{const_byte_span{data.data(), data.size()}};
    {
        auto m  = dec.map();
        auto p  = m["a"]["sub"]["c"];
        auto q  = p;
        CHECK(int64_t{p} == 7);
        CHECK(int64_t{q} == 7);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R09: chained as_map/as_array release parent levels",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    decoder dec{const_byte_span{data.data(), data.size()}};
    {
        auto m = dec.map();
        {
            auto sub = m["a"]["sub"];
            {
                auto sm = sub.as_map();
                CHECK(int64_t{sm["c"]} == 7);
            }
            {
                auto items = sub["items"].as_array();
                CHECK(int64_t{items.next()} == 1);
                CHECK(int64_t{items.next()} == 2);
                CHECK(int64_t{items.next()} == 3);
            }
        }
        CHECK(std::string_view{m["sibling"]} == "outer");
    }
    CHECK(!dec.finish());
}

TEST_CASE("R09: a failed chained lookup still restores the scope",
          "[chained_lookup][R09]") {
    const auto data = make_data();
    decoder dec{const_byte_span{data.data(), data.size()}};
    {
        auto m = dec.map();
        bool threw = false;
        try {
            (void)int64_t{m["a"]["missing"]};
        } catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::label_not_found);
        }
        CHECK(threw);
        CHECK(std::string_view{m["sibling"]} == "outer");
    }
    CHECK(!dec.finish());
}
