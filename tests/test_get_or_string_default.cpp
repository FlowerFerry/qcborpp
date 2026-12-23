/*
 * tests/test_get_or_string_default.cpp
 *
 * R04 (string-default scope) regression tests: get_or() with a string literal
 * default must select the text path instead of the bool overload.
 *
 * Covered:
 *   - item_proxy::get_or("literal") returns std::string_view (present key,
 *     missing key, empty literal, const char* variable)
 *   - map_scope::get_or(key, "literal") compiles and returns std::string_view
 *     for text keys and integer keys
 *   - both force_prefetch modes, decoder finish() clean
 *
 * Tag: [get_or_string][R04]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace qcborpp;

namespace {

// Renders both the pre-fix resolution (bool) and the expected string_view so
// the checks compile before the fix and fail at runtime instead of breaking
// the test build.
std::string as_text(bool v) { return v ? "true" : "false"; }
std::string as_text(std::string_view v) { return std::string(v); }

const_byte_span encode_sample(uint8_t* buf, size_t size) {
    encoder enc(byte_span{buf, size});
    {
        auto m = enc.map();
        m["name"] = "Niels";
        m[1] = 7;
    }
    return enc.finish();
}

// map_scope::get_or(text key, "literal"): pre-fix the declaration returns
// T = const char*; post-fix it follows the proxy overload (std::string_view).
template <typename M>
void check_map_get_or_text_key(M& m) {
    using ret_t = decltype(std::declval<M&>().get_or(
        std::declval<std::string_view>(), std::declval<const char*>()));
    CHECK(std::is_same_v<ret_t, std::string_view>);
    if constexpr (std::is_same_v<ret_t, std::string_view>) {
        CHECK(m.get_or("name", "anonymous") == std::string_view{"Niels"});
        CHECK(m.get_or("ghost", "anonymous") == std::string_view{"anonymous"});
        CHECK(m.get_or("ghost", "").empty());
        const char* def = "fallback";
        CHECK(m.get_or("ghost", def) == std::string_view{"fallback"});
    }
}

// map_scope::get_or(integer key, "literal") must follow the same rule.
template <typename M>
void check_map_get_or_int_key(M& m) {
    using ret_t = decltype(std::declval<M&>().get_or(
        std::declval<int64_t>(), std::declval<const char*>()));
    CHECK(std::is_same_v<ret_t, std::string_view>);
    if constexpr (std::is_same_v<ret_t, std::string_view>) {
        CHECK(m.get_or(int64_t{1}, "anonymous") == std::string_view{"anonymous"});
        CHECK(m.get_or(int64_t{99}, "anonymous") == std::string_view{"anonymous"});
    }
}

} // namespace

TEST_CASE("R04: item_proxy::get_or with a string literal default returns text",
          "[get_or_string][R04]") {
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        uint8_t buf[256];
        auto data = encode_sample(buf, sizeof(buf));
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            auto v = m["name"].get_or("anonymous");
            CHECK(std::is_same_v<decltype(v), std::string_view>);
            CHECK(as_text(v) == "Niels");

            auto mv = m["ghost"].get_or("anonymous");
            CHECK(std::is_same_v<decltype(mv), std::string_view>);
            CHECK(as_text(mv) == "anonymous");

            auto ev = m["ghost"].get_or("");
            CHECK(std::is_same_v<decltype(ev), std::string_view>);
            CHECK(as_text(ev).empty());

            const char* def = "fallback";
            auto cv = m["name"].get_or(def);
            CHECK(std::is_same_v<decltype(cv), std::string_view>);
            CHECK(as_text(cv) == "Niels");

            // Explicit string_view default keeps working.
            auto sv = m["name"].get_or(std::string_view{"fallback"});
            CHECK(std::is_same_v<decltype(sv), std::string_view>);
            CHECK(as_text(sv) == "Niels");
        }
        REQUIRE_FALSE(dec.finish());
    }
}

TEST_CASE("R04: map_scope::get_or accepts a string literal default",
          "[get_or_string][R04]") {
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        uint8_t buf[256];
        auto data = encode_sample(buf, sizeof(buf));
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            check_map_get_or_text_key(m);
            check_map_get_or_int_key(m);
        }
        REQUIRE_FALSE(dec.finish());
    }
}
