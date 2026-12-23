/*
 * tests/test_chained_builder_scope.cpp
 *
 * R02 regression tests: chained key proxies that lead to a stored builder,
 * a saved proxy, or a tag must hand ownership of the already-open parent map
 * levels to the final object.  Parent levels must close after the child level,
 * and merge() entries must share the key_proxy depth guard and validate the
 * whole initializer list before writing anything.
 *
 * Tag: [chained_builder][R02]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstring>
#include <vector>

using namespace qcborpp;

namespace {

struct run_result {
    std::vector<uint8_t> bytes;
    bool threw = false;
    errc code = errc::success;
    bool finish_threw = false;
    errc finish_code = errc::success;
};

template <class F>
run_result run_static(F&& f) {
    uint8_t buf[4096] = {};
    encoder enc(byte_span{buf, sizeof(buf)});
    run_result r;
    try { f(enc); }
    catch (const error& e) { r.threw = true; r.code = e.code(); }
    try {
        auto out = enc.finish();
        r.bytes.assign(out.data(), out.data() + out.size());
    } catch (const error& e) {
        r.finish_threw = true;
        r.finish_code = e.code();
    }
    return r;
}

template <class F>
run_result run_dynamic(F&& f) {
    dynamic_encoder enc;
    run_result r;
    try { f(enc); }
    catch (const error& e) { r.threw = true; r.code = e.code(); }
    try {
        auto out = enc.finish();
        r.bytes.assign(out.data(), out.data() + out.size());
    } catch (const error& e) {
        r.finish_threw = true;
        r.finish_code = e.code();
    }
    return r;
}

template <class F>
run_result run_both(int enc_kind, F&& body) {
    if (enc_kind == 0) return run_static(body);
    return run_dynamic(body);
}

void check_ok(const run_result& r) {
    CHECK_FALSE(r.threw);
    CHECK(r.code == errc::success);
    CHECK_FALSE(r.finish_threw);
    CHECK(r.finish_code == errc::success);
}

void check_bytes(const std::vector<uint8_t>& expected,
                 const std::vector<uint8_t>& actual) {
    REQUIRE(actual.size() == expected.size());
    CHECK(std::memcmp(actual.data(), expected.data(), actual.size()) == 0);
}

bool bytes_ready(const run_result& r, const std::vector<uint8_t>& expected) {
    return !r.threw && !r.finish_threw && r.bytes == expected;
}

} // namespace

TEST_CASE("R02: chained map builder keeps parent maps open until the builder closes",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0xA1, 0x61, 'v', 0x01,
        0x61, 'k', 0x01
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto sub = m["a"]["b"].map();
                sub["v"] = 1;
            }
            m["k"] = 1;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                {
                    auto b = a["b"].as_map();
                    CHECK(b["v"].as_int64() == 1);
                }
            }
            CHECK(m["k"].as_int64() == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: chained map builder works with merge(initializer_list)",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0xA1, 0x61, 'v', 0x01,
        0x61, 'k', 0x01
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto sub = m["a"]["b"].map();
                sub.merge({{"v", 1}});
            }
            m["k"] = 1;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
    }
}

TEST_CASE("R02: chained array builder keeps parent maps open until the array closes",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0x81, 0x01, 0x61, 'k', 0x01
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto sub = m["a"]["b"].array();
                sub << 1;
            }
            m["k"] = 1;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                {
                    auto arr = a["b"].as_array();
                    CHECK(arr.next().as_int64() == 1);
                }
            }
            CHECK(m["k"].as_int64() == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: saved chained tag proxy keeps parent maps open",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0xC1, 0x05, 0x61, 'k', 0x01
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto t = m["a"]["b"].tag(1);
                t = 5;
            }
            m["k"] = 1;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                auto b = a["b"];
                CHECK(b.is_tag());
                CHECK(b.tag_number().value_or(0) == 1);
                CHECK(b.as_date_epoch() == 5);
            }
            CHECK(m["k"].as_int64() == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: chained tag plus map builder keeps tag content and parent order",
          "[chained_builder][R02]") {
    // Use an unmapped tag (99) so QCBOR accepts arbitrary map content.
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0xD8, 0x63,
        0xA1, 0x61, 'v', 0x01, 0x61, 'k', 0x01
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto sub = m["a"]["b"].tag(99).map();
                sub["v"] = 1;
            }
            m["k"] = 1;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                auto b = a["b"];
                CHECK(b.is_tag());
                CHECK(b.tag_number().value_or(0) == 99);
                {
                    auto inner = b.as_map();
                    CHECK(inner["v"].as_int64() == 1);
                }
            }
            CHECK(m["k"].as_int64() == 1);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: saved chained key proxy keeps parent maps open until assigned",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA2, 0x61, 'a', 0xA1, 0x61, 'b', 0x01, 0x61, 'k', 0x02
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            {
                auto kp = m["a"]["b"];
                kp = 1;
            }
            m["k"] = 2;
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                CHECK(a["b"].as_int64() == 1);
            }
            CHECK(m["k"].as_int64() == 2);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: operator[] and all merge entries share the key_proxy depth guard",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA1, 0x65, 'o','u','t','e','r', 0xA1,
        0x65, 'i','n','n','e','r', 0x18, 0x64
    };
    for (int mode = 0; mode < 3; ++mode) {
        for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
            INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic")
                            << " mode=" << mode);
            bool threw = false;
            errc code = errc::success;
            auto body = [&](auto& enc) {
                auto m = enc.map();
                auto kp = m["outer"];
                kp["inner"] = 100;
                try {
                    if (mode == 0)      m["other"] = 42;
                    else if (mode == 1) m.merge("other", 42);
                    else                m.merge({{"other", 42}});
                } catch (const error& e) {
                    threw = true;
                    code = e.code();
                }
            };
            auto r = run_both(enc_kind, body);
            check_ok(r);
            CHECK(threw);
            CHECK(code == errc::close_mismatch);
            if (r.threw || r.finish_threw) continue;
            check_bytes(expected, r.bytes);
            if (!bytes_ready(r, expected)) continue;

            decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
            {
                auto m = dec.map();
                {
                    auto o = m["outer"].as_map();
                    CHECK(o["inner"].as_int64() == 100);
                }
                CHECK_FALSE(m.contains("other"));
            }
            CHECK_FALSE(dec.finish());
        }
    }
}

TEST_CASE("R02: merge validates the whole batch before writing any entry",
          "[chained_builder][R02]") {
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        bool threw = false;
        errc code = errc::success;
        auto body = [&](auto& enc) {
            auto m = enc.map();
            try {
                m.merge({{"ok", 1}, 2});
            } catch (const error& e) {
                threw = true;
                code = e.code();
            }
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        CHECK(threw);
        CHECK(code == errc::unexpected_type);
        if (r.threw || r.finish_threw) continue;
        const std::vector<uint8_t> empty_map = {0xA0};
        check_bytes(empty_map, r.bytes);
        if (!bytes_ready(r, empty_map)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            CHECK(m.size() == 0);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R02: chained scalar assignment stays byte-identical",
          "[chained_builder][R02]") {
    const std::vector<uint8_t> expected = {
        0xA1, 0x61, 'a', 0xA1, 0x61, 'b', 0xA1, 0x61, 'c',
        0x64, 'd','e','e','p'
    };
    for (int enc_kind = 0; enc_kind < 2; ++enc_kind) {
        INFO("encoder=" << (enc_kind == 0 ? "static" : "dynamic"));
        auto body = [](auto& enc) {
            auto m = enc.map();
            m["a"]["b"]["c"] = "deep";
        };
        auto r = run_both(enc_kind, body);
        check_ok(r);
        if (r.threw || r.finish_threw) continue;
        check_bytes(expected, r.bytes);
        if (!bytes_ready(r, expected)) continue;

        decoder dec{const_byte_span{r.bytes.data(), r.bytes.size()}};
        {
            auto m = dec.map();
            {
                auto a = m["a"].as_map();
                {
                    auto b = a["b"].as_map();
                    CHECK(std::string_view{b["c"]} == "deep");
                }
            }
        }
        CHECK_FALSE(dec.finish());
    }
}
