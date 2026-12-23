/*
 * tests/test_proxy_scope_identity.cpp
 *
 * R01 regression tests: an item_proxy must know which map/array scope it came
 * from.  A lazy proxy whose owning scope was destroyed must not resolve its
 * label against whatever map the decoder happens to be in (outer map, sibling
 * scope, or another live chain).  Cached scalars keep working after their
 * scope is destroyed.
 *
 * Tag: [proxy_scope][R01]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <vector>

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

template <class F>
void expect_value(long long expected, F&& f) {
    bool threw = false;
    long long value = 0;
    errc code = errc::success;
    try { value = f(); }
    catch (const error& e) {
        threw = true;
        code = e.code();
    }
    if (threw) {
        CHECK(code == errc::success);
        CHECK_FALSE(threw);
    } else {
        CHECK(value == expected);
    }
}

// A lookup against a wrong scope is acceptable only if it is rejected with an
// explicit scope error; reading the right value is also acceptable.
template <class F>
void expect_value_or_reject(long long expected, F&& f) {
    bool threw = false;
    long long value = 0;
    errc code = errc::success;
    try { value = f(); }
    catch (const error& e) {
        threw = true;
        code = e.code();
    }
    if (threw) {
        CHECK(code == errc::map_not_entered);
    } else {
        CHECK(value == expected);
    }
}

std::vector<uint8_t> encode_value(std::initializer_list<cbor_ref> init) {
    uint8_t buf[1024] = {};
    encoder enc(byte_span{buf, sizeof(buf)}, init);
    auto d = enc.finish();
    return std::vector<uint8_t>(d.data(), d.data() + d.size());
}

} // namespace

TEST_CASE("R01: destroyed inner map scope must not read outer same-name field",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"x", 42},
        {"obj", map({{"x", 1}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p = [&] {
                auto child = m["obj"].as_map();
                return child["x"];
            }();
            if (prefetch) {
                // Cached scalars remain readable after their scope is gone.
                CHECK(p.is_resolved());
                CHECK(p.as_int64() == 1);
            } else {
                expect_code(errc::map_not_entered, [&] {
                    (void)p.as_int64();
                });
            }
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: destroyed child scope container proxy must not enter outer same-name container",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"cfg", map({
            {"cfg", map({{"v", 1}})},
            {"v", 42}
        })}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            // Baseline: while the child scope is alive the chain is correct.
            {
                auto child = m["cfg"].as_map();
                auto p = child["cfg"];
                auto inner = p.as_map();
                CHECK(inner["v"].as_int64() == 1);
            }
            // The same proxy after its owner scope has been destroyed.
            item_proxy p = [&] {
                auto child = m["cfg"].as_map();
                return child["cfg"];
            }();
            expect_code(errc::map_not_entered, [&] {
                auto wrong = p.as_map();
                (void)wrong;
            });
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: same-name sibling scopes must not leak scalar values",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"v", 99},
        {"left",  map({{"v", 1}})},
        {"right", map({{"v", 2}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p_left = [&] {
                auto l = m["left"].as_map();
                return l["v"];
            }();
            item_proxy p_right = [&] {
                auto r = m["right"].as_map();
                return r["v"];
            }();
            if (prefetch) {
                CHECK(p_left.as_int64() == 1);
                CHECK(p_right.as_int64() == 2);
            } else {
                expect_code(errc::map_not_entered, [&] {
                    (void)p_left.as_int64();
                });
                expect_code(errc::map_not_entered, [&] {
                    (void)p_right.as_int64();
                });
            }
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: same-name sibling container proxies must not enter outer container",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"inner", map({{"v", 99}})},
        {"left",  map({{"inner", map({{"v", 1}})}})},
        {"right", map({{"inner", map({{"v", 2}})}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p_left = [&] {
                auto l = m["left"].as_map();
                return l["inner"];
            }();
            item_proxy p_right = [&] {
                auto r = m["right"].as_map();
                return r["inner"];
            }();
            expect_code(errc::map_not_entered, [&] {
                auto wrong = p_left.as_map();
                (void)wrong;
            });
            expect_code(errc::map_not_entered, [&] {
                auto wrong = p_right.as_map();
                (void)wrong;
            });
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: moved map scope keeps identity and invalidates its proxies on destruction",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"x", 42},
        {"obj", map({{"x", 1}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p = [&] {
                auto child = m["obj"].as_map();
                map_scope moved = std::move(child);
                auto q = moved["x"];
                // While the moved scope is alive the value is correct.
                CHECK(q.as_int64() == 1);
                return q;
            }();   // moved scope destroyed here
            if (prefetch) {
                // Cached scalar stays readable.
                CHECK(p.as_int64() == 1);
            } else {
                expect_code(errc::map_not_entered, [&] {
                    (void)p.as_int64();
                });
            }
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: resolve() caches a scalar before its scope is destroyed",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"x", 42},
        {"obj", map({{"x", 1}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p = [&] {
                auto child = m["obj"].as_map();
                auto q = child["x"];
                q.resolve();
                return q;
            }();
            CHECK(p.is_resolved());
            CHECK(p.as_int64() == 1);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: saved chain must not resolve a sibling same-name path inside itself",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"a", map({{"b", map({{"x", 1}})}})},
        {"b", map({{"x", 2}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            auto p1 = m["a"]["b"];   // owns the entered level "a"
            expect_value_or_reject(2, [&] {
                auto p2 = m["b"]["x"];
                return (long long)p2.as_int64();
            });
            // The still-live chain must keep working.
            auto ab = p1.as_map();
            CHECK(ab["x"].as_int64() == 1);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: saved chain must not hide a valid root sibling lookup",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"a", map({{"x", 1}})},
        {"b", map({{"x", 2}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            auto p1 = m["a"]["x"];   // decoder is now inside "a"
            expect_value_or_reject(2, [&] {
                auto p2 = m["b"]["x"];   // valid root path
                return (long long)p2.as_int64();
            });
            // A rejected sibling must not poison the live chain.
            expect_value(1, [&] {
                return (long long)p1.as_int64();
            });
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: two stored chains from the same map must not nest into each other",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"a", map({{"x", 1}, {"y", 2}})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            auto p1 = m["a"]["x"];
            expect_value_or_reject(2, [&] {
                auto p2 = m["a"]["y"];
                return (long long)p2.as_int64();
            });
            expect_value(1, [&] {
                return (long long)p1.as_int64();
            });
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R01: destroyed array scope container proxy must not be entered later",
          "[proxy_scope][R01]") {
    const auto data = encode_value({
        {"x", 42},
        {"arr", arr({map({{"x", 1}})})}
    });
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec{const_byte_span{data.data(), data.size()}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            item_proxy p = [&] {
                auto a = m["arr"].as_array();
                array_scope moved = std::move(a);
                auto q = moved.next();          // bare container proxy
                auto inner = q.as_map();        // alive: {"x":1}
                CHECK(inner["x"].as_int64() == 1);
                return q;
            }();   // moved array scope destroyed
            expect_code(errc::map_not_entered, [&] {
                auto inner = p.as_map();
                (void)inner;
            });
        }
        CHECK(!dec.finish());
    }
}
