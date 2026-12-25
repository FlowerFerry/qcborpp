/*
 * tests/test_recoverable_errors.cpp
 *
 * R03 regression tests: get_or()/try_get() recover only missing-key and
 * type-mismatch errors; hard decode errors propagate and stay visible to
 * finish()/error_state().
 *
 * Tag: [recoverable_errors][R03]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string_view>
#include <vector>

using namespace qcborpp;

namespace {

const_byte_span make_valid_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text("name");  enc.add_text("Niels");
    enc.add_text("count"); enc.add_int64(42);
    enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R03: missing key and type mismatch are recoverable in both modes",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    const auto data = make_valid_map(enc);

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            // Missing key: default/nullopt, no error.
            CHECK(m["missing"].get_or(-1) == -1);
            CHECK_FALSE(m["missing"].try_get<int64_t>().has_value());

            // Type mismatch: default/nullopt, error cleared.
            CHECK(m["name"].get_or(-1) == -1);
            CHECK_FALSE(m["name"].try_get<int64_t>().has_value());

            // A later valid lookup must still work.
            CHECK(m["count"].get_or(-1) == 42);
            auto count = m["count"].try_get<int64_t>();
            REQUIRE(count.has_value());
            CHECK(*count == 42);
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: type mismatch with map_auto_rewind=false is recoverable",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    const auto data = make_valid_map(enc);

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        dec.set_map_auto_rewind(false);
        {
            auto m = dec.map();
            CHECK(m["name"].get_or(-1) == -1);
            CHECK(m["count"].get_or(-1) == 42);
            CHECK_FALSE(m["name"].try_get<int64_t>().has_value());
            auto count = m["count"].try_get<int64_t>();
            REQUIRE(count.has_value());
            CHECK(*count == 42);
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: truncated CBOR propagates through get_or in lazy mode",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("a"); enc.add_int64(1);
    enc.add_text("b"); enc.add_int64(2);
    enc.close_map();
    const_byte_span full = enc.finish();

    uint8_t buf[64];
    const size_t n = full.size() - 1;
    for (size_t i = 0; i < n; ++i) buf[i] = full.data()[i];
    const_byte_span data{buf, n};

    decoder dec(data);
    dec.set_force_prefetch(false);
    {
        auto m = dec.map();
        bool threw = false;
        try {
            (void)m["a"].get_or(-1);
        } catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::hit_end);
        }
        CHECK(threw);
    }
    CHECK(dec.error_state().value() == static_cast<int>(errc::hit_end));
    CHECK(dec.finish().value() == static_cast<int>(errc::hit_end));
}

TEST_CASE("R03: truncated CBOR propagates through try_get in lazy mode",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("a"); enc.add_int64(1);
    enc.close_map();
    const_byte_span full = enc.finish();

    uint8_t buf[64];
    const size_t n = full.size() - 1;
    for (size_t i = 0; i < n; ++i) buf[i] = full.data()[i];
    const_byte_span data{buf, n};

    decoder dec(data);
    dec.set_force_prefetch(false);
    {
        auto m = dec.map();
        bool threw = false;
        try {
            (void)m["a"].try_get<int64_t>();
        } catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::hit_end);
        }
        CHECK(threw);
    }
    CHECK(dec.finish().value() == static_cast<int>(errc::hit_end));
}

TEST_CASE("R03: truncated CBOR fails at map construction in prefetch mode",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("a"); enc.add_int64(1);
    enc.add_text("b"); enc.add_int64(2);
    enc.close_map();
    const_byte_span full = enc.finish();

    uint8_t buf[64];
    const size_t n = full.size() - 1;
    for (size_t i = 0; i < n; ++i) buf[i] = full.data()[i];
    const_byte_span data{buf, n};

    decoder dec(data);
    dec.set_force_prefetch(true);
    bool threw = false;
    try {
        auto m = dec.map();
        (void)m;
    } catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::hit_end);
    }
    CHECK(threw);
    CHECK(dec.finish().value() == static_cast<int>(errc::hit_end));
}

TEST_CASE("R03: direct as_* type mismatch cleans every getter family",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("text"); enc.add_text("Niels");
    enc.add_text("i");    enc.add_int64(42);
    enc.add_text("d");    enc.add_double(1.5);
    enc.add_text("b");    enc.add_bool(true);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            auto expect_61 = [&](auto&& fn) {
                bool threw = false;
                try { fn(); }
                catch (const error& e) {
                    threw = true;
                    CHECK(e.code() == errc::unexpected_type);
                }
                CHECK(threw);
                CHECK_FALSE(dec.error_state());
            };

            expect_61([&] { (void)m["text"].as_int64(); });
            expect_61([&] { (void)m["text"].as_uint64(); });
            expect_61([&] { (void)m["i"].as_string(); });
            expect_61([&] { (void)m["i"].as_bool(); });
            expect_61([&] { (void)m["text"].as_bytes(); });
            expect_61([&] { (void)m["text"].as_double(); });
            expect_61([&] { (void)m["i"].as_uri(); });
            expect_61([&] { (void)m["i"].as_date_string(); });
            expect_61([&] { (void)m["text"].as_date_epoch(); });
            expect_61([&] { (void)m["i"].as_mime_data(nullptr); });
            expect_61([&] { (void)m["text"].as_uuid(); });
            expect_61([&] { (void)m["i"].as_bignum(); });
            expect_61([&] { (void)m["i"].as_decimal_fraction(); });
            expect_61([&] { (void)m["i"].as_bigfloat(); });

            // All of the above must leave the decoder usable.
            CHECK(m["i"].as_int64() == 42);
            CHECK(m["text"].as_string() == "Niels");
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: missing key on tagged getters is label_not_found",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("count"); enc.add_int64(42);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            auto expect_68 = [&](auto&& fn) {
                bool threw = false;
                try { fn(); }
                catch (const error& e) {
                    threw = true;
                    CHECK(e.code() == errc::label_not_found);
                }
                CHECK(threw);
                CHECK_FALSE(dec.error_state());
            };

            expect_68([&] { (void)m["missing"].as_int64(); });
            expect_68([&] { (void)m["missing"].as_string(); });
            expect_68([&] { (void)m["missing"].as_uri(); });
            expect_68([&] { (void)m["missing"].as_date_epoch(); });
            expect_68([&] { (void)m["missing"].as_mime_data(nullptr); });
            expect_68([&] { (void)m["missing"].as_uuid(); });
            expect_68([&] { (void)m["missing"].as_bignum(); });
            expect_68([&] { (void)m["missing"].as_decimal_fraction(); });
            expect_68([&] { (void)m["missing"].as_bigfloat(); });

            CHECK(m["count"].as_int64() == 42);
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: get_or/try_get other overloads recover the same way",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("text"); enc.add_text("Niels");
    enc.add_text("i");    enc.add_int64(42);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            CHECK(m["text"].get_or(uint64_t(7)) == 7);
            CHECK(m["i"].get_or(std::string_view{"fallback"}) == "fallback");
            CHECK(m["text"].get_or(0.5) == 0.5);
            CHECK(m["i"].get_or(false) == false);

            CHECK_FALSE(m["text"].try_get<uint64_t>().has_value());
            CHECK_FALSE(m["i"].try_get<std::string_view>().has_value());
            CHECK_FALSE(m["text"].try_get<double>().has_value());
            CHECK_FALSE(m["i"].try_get<bool>().has_value());

            CHECK(m["i"].get_or(0) == 42);
            CHECK(m["text"].get_or(std::string_view{""}) == "Niels");
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: direct as_* type mismatch leaves the decoder clean",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    const auto data = make_valid_map(enc);

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            bool threw = false;
            try {
                (void)m["name"].as_int64();  // string, not int64
            } catch (const error& e) {
                threw = true;
                CHECK(e.code() == errc::unexpected_type);
            }
            CHECK(threw);
            CHECK_FALSE(dec.error_state());

            // A later valid read still works.
            CHECK(m["count"].as_int64() == 42);

            // Missing key: same recoverable behaviour.
            threw = false;
            try {
                (void)m["missing"].as_int64();
            } catch (const error& e) {
                threw = true;
                CHECK(e.code() == errc::label_not_found);
            }
            CHECK(threw);
            CHECK_FALSE(dec.error_state());
        }
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R03: hard error stays visible after a handled get_or throw",
          "[recoverable_errors][R03]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("a"); enc.add_int64(1);
    enc.close_map();
    const_byte_span full = enc.finish();

    uint8_t buf[64];
    const size_t n = full.size() - 1;
    for (size_t i = 0; i < n; ++i) buf[i] = full.data()[i];
    const_byte_span data{buf, n};

    decoder dec(data);
    dec.set_force_prefetch(false);
    dec.set_map_auto_rewind(false);
    {
        auto m = dec.map();
        try {
            (void)m["a"].get_or(-1);
        } catch (const error& e) {
            CHECK(e.code() == errc::hit_end);
        }
    }
    CHECK(dec.error_state().value() == static_cast<int>(errc::hit_end));
    CHECK(dec.finish().value() == static_cast<int>(errc::hit_end));
}

// ============================================================================
// R09: container entry, chained lookup, special text keys and batch access
// must classify recoverable errors like scalar lookups: missing key and type
// mismatch are rewound/cleared when auto-rewind is enabled, hard errors stay
// sticky, and an explicit map_auto_rewind(false) is respected.
// Tag: [recoverable_errors][R09]
// ============================================================================

namespace {

const_byte_span make_r09_xy_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text("x"); enc.add_int64(1);
    enc.add_text("y"); enc.add_int64(2);
    enc.close_map();
    return enc.finish();
}

template <class F>
void expect_r09_code(errc code, F&& f, const char* what) {
    INFO(what);
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

bool try_read_y(item_proxy p, int64_t expected) {
    try {
        return p.as_int64() == expected;
    } catch (const error&) {
        return false;
    }
}

} // namespace

TEST_CASE("R09: recoverable failures in entry and chaining leave decoder clean",
          "[recoverable_errors][R09]") {
    dynamic_encoder enc;
    const auto data = make_r09_xy_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);

        auto run = [&](errc expected, const char* what, auto&& op) {
            decoder dec(data);
            dec.set_force_prefetch(prefetch);
            {
                auto m = dec.map();
                expect_r09_code(expected, [&] { op(m); }, what);
                CHECK_FALSE(dec.error_state());
                // A normal sibling key must stay readable in the same scope.
                CHECK(try_read_y(m["y"], 2));
                CHECK_FALSE(dec.error_state());
            }
            CHECK_FALSE(dec.finish());
        };

        run(errc::unexpected_type, "x as_map",
            [](auto& m) { (void)m["x"].as_map(); });
        run(errc::unexpected_type, "x as_array",
            [](auto& m) { (void)m["x"].as_array(); });
        run(errc::unexpected_type, "x chain",
            [](auto& m) { (void)m["x"]["z"]; });
        run(errc::label_not_found, "absent as_map",
            [](auto& m) { (void)m["absent"].as_map(); });
        run(errc::label_not_found, "absent as_array",
            [](auto& m) { (void)m["absent"].as_array(); });
        run(errc::label_not_found, "absent chain",
            [](auto& m) { (void)m["absent"]["z"]; });
        run(errc::label_not_found, "empty text key",
            [](auto& m) { (void)m[""].as_int64(); });
        run(errc::label_not_found, "NUL text key",
            [](auto& m) {
                (void)m[std::string_view{"a\0b", 3}].as_int64();
            });
    }
}

TEST_CASE("R09: batch lookups classify recoverable errors like scalar lookups",
          "[recoverable_errors][R09]") {
    dynamic_encoder enc;
    const auto data = make_r09_xy_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);

        // map_scope::get_items with a wrong expected type: recoverable 61.
        {
            decoder dec(data);
            dec.set_force_prefetch(prefetch);
            {
                auto m = dec.map();
                std::vector<decoder::item_spec> specs{
                    decoder::item_spec{0, "x", cbor_type::text_string, false}};
                std::vector<decoded_item> out;
                const auto ec = m.get_items(specs, out);
                CHECK(ec == errc::unexpected_type);
                CHECK(out.empty());
                CHECK_FALSE(dec.error_state());
                CHECK(try_read_y(m["y"], 2));
                CHECK_FALSE(dec.error_state());
            }
            CHECK_FALSE(dec.finish());
        }

        // A missing key is not an error: type none, rest of the batch fine.
        {
            decoder dec(data);
            dec.set_force_prefetch(prefetch);
            {
                auto m = dec.map();
                std::vector<decoder::item_spec> specs{
                    decoder::item_spec{0, "absent", cbor_type::any, false},
                    decoder::item_spec{0, "y", cbor_type::any, false}};
                std::vector<decoded_item> out;
                const auto ec = m.get_items(specs, out);
                CHECK_FALSE(ec);
                REQUIRE(out.size() == 2);
                CHECK(out[0].type == cbor_type::none);
                CHECK(out[1].type == cbor_type::int64);
                CHECK(out[1].value.int64_val == 2);
                CHECK_FALSE(dec.error_state());
                CHECK(try_read_y(m["y"], 2));
            }
            CHECK_FALSE(dec.finish());
        }
    }

    // decoder::get_items_in_map: the returned error_code is recoverable and
    // the decoder is left usable (map fully exited, no sticky state).
    {
        decoder dec(data);
        std::vector<decoder::item_spec> specs{
            decoder::item_spec{0, "x", cbor_type::text_string, false}};
        std::vector<decoded_item> out;
        const auto ec = dec.get_items_in_map(specs, out);
        CHECK(ec == errc::unexpected_type);
        CHECK(out.empty());
        CHECK_FALSE(dec.error_state());
        bool y_ok = false;
        try {
            auto m = dec.map();
            y_ok = (m["y"].as_int64() == 2);
        } catch (const error&) {
            y_ok = false;
        }
        CHECK(y_ok);
        CHECK_FALSE(dec.error_state());
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R09: hard errors stay sticky and auto_rewind=false is respected",
          "[recoverable_errors][R09]") {
    // Hard error through the chained-lookup path: truncated input.
    {
        const uint8_t data[] = {0xA1, 0x61, 'x', 0xA1, 0x61, 'k'};
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(false);
        {
            auto m = dec.map();
            expect_r09_code(errc::hit_end,
                            [&] { (void)m["x"]["z"]; },
                            "truncated chain");
            CHECK(dec.error_state().value() == static_cast<int>(errc::hit_end));
        }
        CHECK(dec.finish().value() == static_cast<int>(errc::hit_end));
    }

    // map_auto_rewind(false): a recoverable chain failure is left in the
    // decoder state instead of being rewound and cleared.
    {
        dynamic_encoder enc;
        const auto data = make_r09_xy_map(enc);
        decoder dec(data);
        dec.set_force_prefetch(false);
        dec.set_map_auto_rewind(false);
        {
            auto m = dec.map();
            expect_r09_code(errc::unexpected_type,
                            [&] { (void)m["x"]["z"]; },
                            "chain with auto_rewind off");
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::unexpected_type));
            CHECK_FALSE(try_read_y(m["y"], 2)); // not auto-cleared
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::unexpected_type));
    }
}
