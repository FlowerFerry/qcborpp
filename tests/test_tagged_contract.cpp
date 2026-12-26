/*
 * tests/test_tagged_contract.cpp
 *
 * R02 regression tests: cached tagged getters must enforce the same
 * type / tag / UUID rules as the non-cached QCBOR Spiffy path.
 *
 * Tag: [tagged_contract][R02]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <limits>

using namespace qcborpp;

namespace {

template <class F>
void expect_error(F&& f, errc code) {
    bool threw = false;
    try {
        f();
    } catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    } catch (...) {
        FAIL("expected qcborpp::error, got another exception");
    }
    CHECK(threw);
}

// Runs the same assertion against the prefetch cache and the lazy path.
template <class F>
void for_both_modes(const_byte_span data, F&& f) {
    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        auto m = dec.map();
        auto p = m["v"];
        f(p);
    }
}

const_byte_span map_text(dynamic_encoder& enc, std::string_view s) {
    enc.open_map(); enc.add_text("v"); enc.add_text(s); enc.close_map();
    return enc.finish();
}

const_byte_span map_uri(dynamic_encoder& enc, std::string_view s) {
    enc.open_map(); enc.add_text("v"); enc.add_tag(32); enc.add_text(s); enc.close_map();
    return enc.finish();
}

const_byte_span map_date_string(dynamic_encoder& enc) {
    enc.open_map(); enc.add_text("v"); enc.add_tag(0);
    enc.add_text("2020-01-01T00:00:00Z"); enc.close_map();
    return enc.finish();
}

const_byte_span map_int(dynamic_encoder& enc, int64_t v) {
    enc.open_map(); enc.add_text("v"); enc.add_int64(v); enc.close_map();
    return enc.finish();
}

const_byte_span map_epoch(dynamic_encoder& enc) {
    enc.open_map(); enc.add_text("v"); enc.add_tag(1); enc.add_int64(1700000000);
    enc.close_map();
    return enc.finish();
}

const_byte_span map_double(dynamic_encoder& enc, double v) {
    enc.open_map(); enc.add_text("v"); enc.add_double(v); enc.close_map();
    return enc.finish();
}

const_byte_span map_uint64(dynamic_encoder& enc, uint64_t v) {
    enc.open_map(); enc.add_text("v"); enc.add_uint64(v); enc.close_map();
    return enc.finish();
}

const_byte_span map_nested_uri(dynamic_encoder& enc, std::string_view s) {
    enc.open_map(); enc.add_text("v"); enc.add_tag(999); enc.add_tag(32);
    enc.add_text(s); enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R02: cached as_uri enforces tag 32", "[tagged_contract][R02]") {
    dynamic_encoder text_enc;
    const auto text = map_text(text_enc, "hello");
    for_both_modes(text, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uri(); }, errc::unexpected_type);
        CHECK(p.as_uri(tag_requirement::optional_tag) == "hello");
        CHECK(p.as_uri(tag_requirement::must_not_be_tag) == "hello");
    });

    dynamic_encoder uri_enc;
    const auto uri = map_uri(uri_enc, "https://example.com");
    for_both_modes(uri, [](item_proxy& p) {
        CHECK(p.as_uri() == "https://example.com");
        CHECK(p.as_uri(tag_requirement::optional_tag) == "https://example.com");
        expect_error([&] { (void)p.as_uri(tag_requirement::must_not_be_tag); },
                     errc::unexpected_type);
    });
}

TEST_CASE("R02: cached as_uri rejects a different tag", "[tagged_contract][R02]") {
    dynamic_encoder enc;
    const auto data = map_date_string(enc);
    for_both_modes(data, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uri(); }, errc::unexpected_type);
    });
}

TEST_CASE("R02: cached as_uri handles extra outer tags", "[tagged_contract][R02]") {
    dynamic_encoder enc;
    const auto data = map_nested_uri(enc, "https://nested.example");
    for_both_modes(data, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uri(); }, errc::unexpected_type);
        CHECK(p.as_uri(static_cast<tag_requirement>(0x80)) ==
              "https://nested.example");
        CHECK(p.as_uri(static_cast<tag_requirement>(0x82)) ==
              "https://nested.example");
    });
}

TEST_CASE("R02: cached as_date_epoch matches QCBOR content rules",
          "[tagged_contract][R02]") {
    dynamic_encoder epoch_enc;
    const auto epoch = map_epoch(epoch_enc);
    for_both_modes(epoch, [](item_proxy& p) {
        CHECK(p.as_date_epoch() == 1700000000);
    });

    dynamic_encoder int_enc;
    const auto plain_int = map_int(int_enc, 42);
    for_both_modes(plain_int, [](item_proxy& p) {
        expect_error([&] { (void)p.as_date_epoch(); }, errc::unexpected_type);
        CHECK(p.as_date_epoch(tag_requirement::optional_tag) == 42);
        CHECK(p.as_date_epoch(tag_requirement::must_not_be_tag) == 42);
    });

    dynamic_encoder dbl_enc;
    const auto plain_double = map_double(dbl_enc, 1.9);
    for_both_modes(plain_double, [](item_proxy& p) {
        // QCBOR truncates the fractional part.
        CHECK(p.as_date_epoch(tag_requirement::optional_tag) == 1);
        CHECK(p.as_date_epoch(tag_requirement::must_not_be_tag) == 1);
    });

    dynamic_encoder u64_enc;
    const auto plain_u64 = map_uint64(u64_enc, UINT64_MAX);
    for_both_modes(plain_u64, [](item_proxy& p) {
        expect_error([&] { (void)p.as_date_epoch(tag_requirement::optional_tag); },
                     errc::date_overflow);
    });
}

TEST_CASE("R02: cached as_days_epoch matches QCBOR content rules",
          "[tagged_contract][R02]") {
    dynamic_encoder int_enc;
    const auto plain_int = map_int(int_enc, 19000);
    for_both_modes(plain_int, [](item_proxy& p) {
        expect_error([&] { (void)p.as_days_epoch(); }, errc::unexpected_type);
        CHECK(p.as_days_epoch(tag_requirement::optional_tag) == 19000);
    });

    dynamic_encoder dbl_enc;
    const auto plain_double = map_double(dbl_enc, 1.9);
    for_both_modes(plain_double, [](item_proxy& p) {
        expect_error([&] { (void)p.as_days_epoch(tag_requirement::optional_tag); },
                     errc::unexpected_type);
    });

    dynamic_encoder u64_enc;
    const auto plain_u64 = map_uint64(u64_enc, UINT64_MAX);
    for_both_modes(plain_u64, [](item_proxy& p) {
        expect_error([&] { (void)p.as_days_epoch(tag_requirement::optional_tag); },
                     errc::date_overflow);
    });
}

TEST_CASE("cached epoch overflow takes precedence over later lookup errors",
          "[tagged_contract][error]") {
    for (double value : {std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN(),
                         0x1p63, -0x1p63}) {
        CAPTURE(value);
        dynamic_encoder enc;
        decoder dec{map_double(enc, value)};
        {
            auto m = dec.map();
            auto missing = m["missing"];
            expect_error([&] { (void)missing.get_uint64(); }, errc::label_not_found);
            expect_error([&] { (void)missing.get_double(); }, errc::label_not_found);
            CHECK_FALSE(dec.error_state());
            expect_error([&] { (void)m["v"].as_date_epoch(tag_requirement::optional_tag); },
                         errc::date_overflow);
            expect_error([&] { (void)missing.get_double(); }, errc::date_overflow);
            expect_error([&] { (void)m["v"].as_string(); }, errc::date_overflow);
            CHECK(dec.error_state() == errc::date_overflow);
        }
        CHECK(dec.finish() == errc::date_overflow);
    }
}

TEST_CASE("integer labels support tagged and untagged values before and after resolution",
          "[tagged_contract][int_keys]") {
    const uint8_t data[] = {
        0xA6,
        0x20, 0xF4,                                  // -1: false
        2, 0x42, 0x00, 0xFF,                         // 2: h'00ff'
        3, 0xC3, 0x42, 0x01, 0x23,                   // 3: negative bignum
        4, 0xD9, 0x01, 0x01, 0x43, 'a', 0, 'b',     // 4: binary MIME
        5, 0xD8, 37, 0x50, 0, 1, 2, 3, 4, 5, 6, 7,  // 5: UUID
                           8, 9, 10, 11, 12, 13, 14, 15,
        6, 0x81, 0x18, 42                            // 6: [42]
    };
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK_FALSE(m[-1].as_bool());
            CHECK_FALSE(m[-1].is_tag());
            const auto bytes = m[2].as_bytes();
            REQUIRE(bytes.size() == 2);
            CHECK(bytes[0] == 0);
            CHECK(bytes[1] == 0xFF);

            auto number = m[3];
            CHECK(number.type() == cbor_type::neg_bignum);
            CHECK(number.is_tag());
            CHECK(number.is_resolved() == prefetch);
            const auto magnitude = number.as_bignum();
            REQUIRE(magnitude.size() == 2);
            CHECK(magnitude[0] == 1);
            CHECK(magnitude[1] == 0x23);
            CHECK(number.tag_number() == 3);
            CHECK(number.is_resolved());
            CHECK(number.as_bignum().data() == magnitude.data());

            bool binary = false;
            CHECK(m[4].as_mime_data(&binary) == std::string_view("a\0b", 3));
            CHECK(binary);
            const auto uuid = m[5].as_uuid();
            REQUIRE(uuid.size() == 16);
            for (size_t i = 0; i < uuid.size(); ++i)
                CHECK(uuid[i] == i);

            auto a = m[6].as_array();
            CHECK(a.next().as_int64() == 42);
            CHECK(a.done());
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("folded text tags keep their exact tag number", "[tagged_contract]") {
    dynamic_encoder enc;
    enc.open_array()
       .add_tag(0).add_text("2024-01-01T00:00:00Z")
       .add_tag(33).add_text("YQ")
       .add_tag(34).add_text("YQ==")
       .add_tag(35).add_text("^a$")
       .add_tag(1004).add_text("2024-01-01")
       .close_array();
    decoder dec{enc.finish()};
    {
        auto a = dec.array();
        for (uint64_t tag : {0, 33, 34, 35, 1004}) {
            CAPTURE(tag);
            auto p = a.next();
            CHECK(p.is_tag());
            CHECK(p.tag_number() == tag);
        }
        CHECK(a.done());
    }
    CHECK_FALSE(dec.finish());
}

TEST_CASE("R02: cached as_mime_data distinguishes tag 36 and 257",
          "[tagged_contract][R02]") {
    dynamic_encoder text_enc;
    text_enc.open_map(); text_enc.add_text("v"); text_enc.add_tag(36);
    text_enc.add_text("text/plain"); text_enc.close_map();
    const auto text_mime = text_enc.finish();
    for_both_modes(text_mime, [](item_proxy& p) {
        bool is_binary = true;
        CHECK(p.as_mime_data(&is_binary) == "text/plain");
        CHECK_FALSE(is_binary);
    });

    dynamic_encoder bin_enc;
    const uint8_t bin[] = {0xDE, 0xAD, 0xBE, 0xEF};
    bin_enc.open_map(); bin_enc.add_text("v"); bin_enc.add_tag(257);
    bin_enc.add_bytes(const_byte_span{bin, sizeof(bin)}); bin_enc.close_map();
    const auto binary_mime = bin_enc.finish();
    for_both_modes(binary_mime, [](item_proxy& p) {
        bool is_binary = false;
        auto v = p.as_mime_data(&is_binary);
        CHECK(is_binary);
        REQUIRE(v.size() == sizeof(bin));
        CHECK(static_cast<uint8_t>(v[0]) == 0xDE);
        CHECK(static_cast<uint8_t>(v[3]) == 0xEF);
    });

    dynamic_encoder plain_enc;
    const auto plain = map_text(plain_enc, "hello");
    for_both_modes(plain, [](item_proxy& p) {
        bool is_binary = true;
        CHECK(p.as_mime_data(&is_binary, tag_requirement::optional_tag) == "hello");
        CHECK_FALSE(is_binary);
    });

    dynamic_encoder bytes_enc;
    const uint8_t raw[] = {0xAA, 0xBB, 0xCC};
    bytes_enc.open_map(); bytes_enc.add_text("v");
    bytes_enc.add_bytes(const_byte_span{raw, sizeof(raw)}); bytes_enc.close_map();
    const auto plain_bytes = bytes_enc.finish();
    for_both_modes(plain_bytes, [](item_proxy& p) {
        bool is_binary = false;
        auto v = p.as_mime_data(&is_binary, tag_requirement::optional_tag);
        CHECK(is_binary);
        REQUIRE(v.size() == sizeof(raw));
        CHECK(static_cast<uint8_t>(v[0]) == 0xAA);
        CHECK(static_cast<uint8_t>(v[2]) == 0xCC);
    });
}

TEST_CASE("R02: cached as_uuid enforces tag 37 and 16 bytes",
          "[tagged_contract][R02]") {
    dynamic_encoder uuid_enc;
    const uint8_t uuid[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    uuid_enc.open_map(); uuid_enc.add_text("v"); uuid_enc.add_tag(37);
    uuid_enc.add_bytes(const_byte_span{uuid, 16}); uuid_enc.close_map();
    const auto good = uuid_enc.finish();
    for_both_modes(good, [](item_proxy& p) {
        auto v = p.as_uuid();
        REQUIRE(v.size() == 16);
        CHECK(v[0] == 0);
        CHECK(v[15] == 15);
    });

    dynamic_encoder short_enc;
    const uint8_t short_uuid[8] = {0,1,2,3,4,5,6,7};
    short_enc.open_map(); short_enc.add_text("v"); short_enc.add_tag(37);
    short_enc.add_bytes(const_byte_span{short_uuid, 8}); short_enc.close_map();
    const auto short_data = short_enc.finish();
    for_both_modes(short_data, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uuid(); }, errc::unexpected_type);
        expect_error([&] { (void)p.as_uuid(tag_requirement::optional_tag); },
                     errc::unexpected_type);
    });

    dynamic_encoder plain_enc;
    const uint8_t plain[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    plain_enc.open_map(); plain_enc.add_text("v");
    plain_enc.add_bytes(const_byte_span{plain, 16}); plain_enc.close_map();
    const auto plain_data = plain_enc.finish();
    for_both_modes(plain_data, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uuid(); }, errc::unexpected_type);
        CHECK(p.as_uuid(tag_requirement::optional_tag).size() == 16);
    });
}

TEST_CASE("R02: tag_number reports 257 and unknown/outer tags",
          "[tagged_contract][R02]") {
    dynamic_encoder bin_enc;
    const uint8_t bin[] = {1, 2};
    bin_enc.open_map(); bin_enc.add_text("v"); bin_enc.add_tag(257);
    bin_enc.add_bytes(const_byte_span{bin, sizeof(bin)}); bin_enc.close_map();
    const auto mime257 = bin_enc.finish();
    for_both_modes(mime257, [](item_proxy& p) {
        CHECK(p.type() == cbor_type::binary_mime);
        CHECK(p.tag_number() == std::optional<uint64_t>(257));
    });

    dynamic_encoder text_enc;
    text_enc.open_map(); text_enc.add_text("v"); text_enc.add_tag(36);
    text_enc.add_text("text/plain"); text_enc.close_map();
    const auto mime36 = text_enc.finish();
    for_both_modes(mime36, [](item_proxy& p) {
        CHECK(p.tag_number() == std::optional<uint64_t>(36));
    });

    dynamic_encoder tag999_enc;
    tag999_enc.open_map(); tag999_enc.add_text("v"); tag999_enc.add_tag(999);
    tag999_enc.add_text("weird"); tag999_enc.close_map();
    const auto tag999 = tag999_enc.finish();
    for_both_modes(tag999, [](item_proxy& p) {
        CHECK(p.type() == cbor_type::text_string);
        CHECK(p.tag_number() == std::optional<uint64_t>(999));
        CHECK(p.is_tag());
    });

    dynamic_encoder nested_enc;
    const auto nested = map_nested_uri(nested_enc, "https://nested.example");
    for_both_modes(nested, [](item_proxy& p) {
        CHECK(p.type() == cbor_type::uri);
        CHECK(p.tag_number() == std::optional<uint64_t>(999));
    });

    dynamic_encoder plain_enc;
    const auto plain = map_text(plain_enc, "hello");
    for_both_modes(plain, [](item_proxy& p) {
        CHECK_FALSE(p.tag_number().has_value());
        CHECK_FALSE(p.is_tag());
    });
}

TEST_CASE("R02: array path applies the same checks with prefetch=false",
          "[tagged_contract][R02]") {
    dynamic_encoder enc;
    enc.open_array();
    enc.add_text("hello");                       // [0] plain text
    enc.add_tag(32); enc.add_text("https://a");  // [1] URI
    enc.add_tag(257); { uint8_t b[2] = {0xAA, 0xBB};
                        enc.add_bytes(const_byte_span{b, 2}); }  // [2] binary MIME
    enc.add_tag(999); enc.add_text("weird");     // [3] unknown tag
    enc.close_array();
    const auto data = enc.finish();

    {
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto a = dec.array();
        expect_error([&] { (void)a.next().as_uri(); }, errc::unexpected_type);
    }
    {
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto a = dec.array();
        a.next();
        CHECK(a.next().as_uri() == "https://a");
    }
    {
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto a = dec.array();
        a.next(); a.next();
        bool is_binary = false;
        auto v = a.next().as_mime_data(&is_binary);
        CHECK(is_binary);
        CHECK(v.size() == 2);
    }
    {
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto a = dec.array();
        a.next(); a.next(); a.next();
        CHECK(a.next().tag_number() == std::optional<uint64_t>(999));
    }
}

TEST_CASE("R02: resolved lazy proxy still enforces tag checks",
          "[tagged_contract][R02]") {
    dynamic_encoder enc;
    const auto data = map_text(enc, "hello");

    decoder dec(data);
    dec.set_force_prefetch(false);
    auto m = dec.map();
    auto p = m["v"];
    CHECK_FALSE(p.is_resolved());
    CHECK_FALSE(p.tag_number().has_value());
    CHECK(p.is_resolved());
    expect_error([&] { (void)p.as_uri(); }, errc::unexpected_type);
}

TEST_CASE("R02: union-mismatch reads are rejected",
          "[tagged_contract][R02]") {
    dynamic_encoder enc;
    enc.open_map(); enc.add_text("v"); enc.add_decimal_fraction(314159, -5);
    enc.close_map();
    const auto data = enc.finish();
    for_both_modes(data, [](item_proxy& p) {
        expect_error([&] { (void)p.as_uri(); }, errc::unexpected_type);
        expect_error([&] { (void)p.as_uuid(); }, errc::unexpected_type);
    });
}

TEST_CASE("R02: fresh lazy is_tag sees unknown tags",
          "[tagged_contract][R02]") {
    dynamic_encoder tag_enc;
    tag_enc.open_map(); tag_enc.add_text("v"); tag_enc.add_tag(999);
    tag_enc.add_text("weird"); tag_enc.close_map();
    const auto tagged = tag_enc.finish();

    {
        decoder dec(tagged);
        dec.set_force_prefetch(false);
        auto m = dec.map();
        CHECK(m["v"].is_tag());          // fresh proxy, no resolve/tag_number
        CHECK(m["v"].type() == cbor_type::text_string);
        CHECK(m["v"].tag_number() == std::optional<uint64_t>(999));
    }

    dynamic_encoder plain_enc;
    const auto plain = map_text(plain_enc, "hello");
    {
        decoder dec(plain);
        dec.set_force_prefetch(false);
        auto m = dec.map();
        CHECK_FALSE(m["v"].is_tag());
    }

    dynamic_encoder uri_enc;
    const auto uri = map_uri(uri_enc, "https://example.com");
    {
        decoder dec(uri);
        dec.set_force_prefetch(false);
        auto m = dec.map();
        CHECK(m["v"].is_tag());
    }
}

TEST_CASE("R02: untagged array is not a decimal fraction",
          "[tagged_contract][R02]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("v");
    enc.open_array();
    enc.add_int64(-5);
    enc.add_int64(314159);
    enc.close_array();
    enc.close_map();
    const auto data = enc.finish();

    for_both_modes(data, [](item_proxy& p) {
        CHECK_THROWS_AS(p.as_decimal_fraction(tag_requirement::optional_tag),
                        error);
        CHECK_THROWS_AS(p.as_bigfloat(tag_requirement::optional_tag),
                        error);
    });
}

TEST_CASE("R02: add_text_uuid accepts hyphenated and compact UUIDs",
          "[tagged_contract][R02]") {
    const uint8_t expected[16] = {
        0x55, 0x0E, 0x84, 0x00, 0xE2, 0x9B, 0x41, 0xD4,
        0xA7, 0x16, 0x44, 0x66, 0x55, 0x44, 0x00, 0x00
    };

    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("a");
    enc.add_text_uuid("550e8400-e29b-41d4-a716-446655440000");
    enc.add_text("b");
    enc.add_text_uuid("550e8400e29b41d4a716446655440000");
    enc.add_text("c");
    enc.add_text_uuid("urn:uuid:550E8400-E29B-41D4-A716-446655440000");
    enc.close_map();
    const auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    for (const char* key : {"a", "b", "c"}) {
        auto u = m[key].as_uuid();
        REQUIRE(u.size() == 16);
        for (size_t i = 0; i < 16; ++i)
            CHECK(u[i] == expected[i]);
    }
}

TEST_CASE("R02: UUID encoders reject bad lengths and bad text",
          "[tagged_contract][R02]") {
    dynamic_encoder enc;
    const uint8_t short_uuid[8] = {0};
    CHECK_THROWS_AS(enc.add_binary_uuid(const_byte_span{short_uuid, 8}),
                    error);
    CHECK_THROWS_AS(enc.add_text_uuid("550e8400-e29b-41d4-a716-44665544000"),
                    error);
    CHECK_THROWS_AS(enc.add_text_uuid("550e8400-e29b-41d4-a716-4466554400000"),
                    error);
    CHECK_THROWS_AS(enc.add_text_uuid("550e8400-e29b41d4-a716-446655440000"),
                    error);
    CHECK_THROWS_AS(enc.add_text_uuid("550e8400-e29b-41d4-a716-44665544zzzz"),
                    error);

    uint8_t buf[128];
    encoder stat(byte_span{buf, sizeof(buf)});
    CHECK_THROWS_AS(stat.add_binary_uuid(const_byte_span{short_uuid, 8}),
                    error);
    CHECK_THROWS_AS(stat.add_text_uuid("not-a-uuid"), error);
}

TEST_CASE("R02: cached as_bignum rejects extra tags",
          "[tagged_contract][R02]") {
    dynamic_encoder plain_enc;
    const uint8_t big[] = {1, 2, 3, 4};
    plain_enc.open_map(); plain_enc.add_text("v");
    plain_enc.add_bignum_positive(const_byte_span{big, sizeof(big)});
    plain_enc.close_map();
    const auto plain = plain_enc.finish();
    for_both_modes(plain, [](item_proxy& p) {
        CHECK(p.as_bignum().size() == sizeof(big));
    });

    dynamic_encoder nested_enc;
    nested_enc.open_map(); nested_enc.add_text("v");
    nested_enc.add_tag(999);
    nested_enc.add_bignum_positive(const_byte_span{big, sizeof(big)});
    nested_enc.close_map();
    const auto nested = nested_enc.finish();
    for_both_modes(nested, [](item_proxy& p) {
        CHECK(p.type() == cbor_type::pos_bignum);
        expect_error([&] { (void)p.as_bignum(); }, errc::unexpected_type);
    });
}
