/*
 * tests/test_encoder_parity.cpp
 *
 * R19 regression tests: encoder (static buffer) and dynamic_encoder must keep
 * producing identical CBOR bytes for every cbor_ref kind, nested structure,
 * initializer-list inference rule, tag / semantic type and invalid-input
 * path.  The two encoders currently duplicate those serialization rules
 * (is_map_list, encode_ref/write_ref, top-level init-list validation,
 * date/day/tag helpers); these parity tests pin the shared contract so the
 * duplicated implementations can be factored into common helpers without
 * behavioural drift.  The public interfaces of both encoders are pinned as
 * well.
 *
 * Tag: [encoder_parity][R19]
 */
#include <catch2/catch_test_macros.hpp>

#include <qcborpp/qcborpp.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace qcborpp;

namespace {

using byte_vec = std::vector<uint8_t>;

byte_vec to_vec(const_byte_span s) {
    return byte_vec(s.data(), s.data() + s.size());
}

// Run the same steps against both encoders and return the encoded bytes.
template <typename Fn>
std::pair<byte_vec, byte_vec> encode_both(Fn&& fn) {
    uint8_t buf[8192];
    encoder enc(byte_span{buf, sizeof(buf)});
    fn(enc);
    byte_vec a = to_vec(enc.finish());

    dynamic_encoder denc;
    fn(denc);
    byte_vec b = to_vec(denc.finish());
    return {std::move(a), std::move(b)};
}

// Same via the top-level initializer-list constructors.
std::pair<byte_vec, byte_vec> encode_both_init(std::initializer_list<cbor_ref> init) {
    uint8_t buf[8192];
    encoder enc(byte_span{buf, sizeof(buf)}, init);
    byte_vec a = to_vec(enc.finish());

    dynamic_encoder denc(init);
    byte_vec b = to_vec(denc.finish());
    return {std::move(a), std::move(b)};
}

void check_same(const std::pair<byte_vec, byte_vec>& r, const char* what) {
    INFO("parity case: " << what << " | static=" << r.first.size()
         << " bytes, dynamic=" << r.second.size() << " bytes");
    CHECK(r.first == r.second);
}

} // namespace

TEST_CASE("R19: every cbor_ref scalar kind encodes identically",
          "[encoder_parity][R19]") {
    static const uint8_t kBytes[] = {0x00, 0xFF, 0x7F};
    const std::string long_text(30, 'x');

    const auto r = encode_both_init({
        {"null",       nullptr},
        {"false",      false},
        {"true",       true},
        {"i0",         cbor_ref(int64_t{0})},
        {"i23",        cbor_ref(int64_t{23})},
        {"i24",        cbor_ref(int64_t{24})},
        {"i255",       cbor_ref(int64_t{255})},
        {"i256",       cbor_ref(int64_t{256})},
        {"i65535",     cbor_ref(int64_t{65535})},
        {"i65536",     cbor_ref(int64_t{65536})},
        {"i32bit",     cbor_ref(int64_t{4294967296LL})},
        {"imax",       cbor_ref(std::numeric_limits<int64_t>::max())},
        {"imin",       cbor_ref(std::numeric_limits<int64_t>::min())},
        {"ineg1",      cbor_ref(int64_t{-1})},
        {"ineg24",     cbor_ref(int64_t{-24})},
        {"ineg25",     cbor_ref(int64_t{-25})},
        {"u0",         cbor_ref(uint64_t{0})},
        {"u23",        cbor_ref(uint64_t{23})},
        {"u32bit",     cbor_ref(uint64_t{4294967296ULL})},
        {"uabove",     cbor_ref(uint64_t{9223372036854775808ULL})},
        {"umax",       cbor_ref(std::numeric_limits<uint64_t>::max())},
        {"d0",         cbor_ref(0.0)},
        {"dnegzero",   cbor_ref(-0.0)},
        {"d15",        cbor_ref(1.5)},
        {"dneg",       cbor_ref(-2.25)},
        {"flt",        cbor_ref(1.5f)},
        {"dnan",       cbor_ref(std::numeric_limits<double>::quiet_NaN())},
        {"dinf",       cbor_ref(std::numeric_limits<double>::infinity())},
        {"dninf",      cbor_ref(-std::numeric_limits<double>::infinity())},
        {"emptyText",  std::string_view{}},
        {"text",       std::string_view{"hello"}},
        {"longText",   std::string_view{long_text}},
        {"nulText",    std::string_view{"a\0b", 3}},
        {"emptyBytes", const_byte_span{}},
        {"bytes",      const_byte_span{kBytes, sizeof(kBytes)}},
        {"epoch0",     std::chrono::system_clock::time_point{}},
        {"epochPos",   std::chrono::system_clock::time_point{
                           std::chrono::seconds{1700000000}}},
        {"epochNeg",   std::chrono::system_clock::time_point{
                           std::chrono::seconds{-86400}}},
        {"days0",      std::chrono::hours{0}},
        {"daysPos",    std::chrono::hours{72}},
        {"daysNeg",    std::chrono::hours{-48}},
    });
    check_same(r, "scalar kinds");
}

TEST_CASE("R19: initializer-list inference and forced collections are byte-identical",
          "[encoder_parity][R19]") {
    static const uint8_t kKeyBytes[] = {0x01, 0x02};

    const cbor_ref empty_list{std::initializer_list<cbor_ref>{}};
    const cbor_ref pairs_map{{"x", 1}, {"y", 2}};
    const cbor_ref int_key_pairs{{1, "a"}, {2, "b"}};
    const cbor_ref mixed_pairs{{"x", 1}, 2};
    const cbor_ref string_pair{"x", 1};
    const cbor_ref nested{{"a", {{"b", {1, 2}}}}};

    const auto r = encode_both_init({
        {"inferArray",        cbor_ref{1, 2, 3}},
        {"inferMap",          pairs_map},
        {"inferMixed",        mixed_pairs},
        {"inferIntKeyPairs",  int_key_pairs},
        {"inferStringPair",   string_pair},
        {"inferNested",       nested},
        {"emptyList",         empty_list},
        {"emptyArray",        arr({})},
        {"emptyMap",          map({})},
        {"emptyImap",         imap({})},
        {"forcedArray",       arr({1, "two", true, nullptr})},
        {"forcedMapMixedKeys",
            map({{1, "int key"}, {std::string_view{"str key"}, 2}})},
        {"forcedMapBytesKey",
            map({{const_byte_span{kKeyBytes, sizeof(kKeyBytes)}, 7}})},
        {"forcedImap",
            imap({{1, "one"}, {-2, "minus two"},
                  {cbor_ref(uint64_t{9223372036854775808ULL}), "u64"}})},
        {"nestedCollections",
            arr({map({{"k", {1, 2}}}), imap({{3, {4, 5}}})})},
        {"imapInMap", map({{"m", imap({{1, "a"}, {2, "b"}})}})},
    });
    check_same(r, "list inference / forced collections");

    // Shape checks on the static result: the inference rules are shared, so
    // the dynamic result (byte-identical) has the same structure.
    {
        decoder dec(const_byte_span{r.first.data(), r.first.size()});
        auto m = dec.map();
        CHECK(m["inferArray"].type() == cbor_type::array);
        CHECK(m["inferMap"].type() == cbor_type::map);
        CHECK(m["inferMixed"].type() == cbor_type::array);
        CHECK(m["inferIntKeyPairs"].type() == cbor_type::array);
        CHECK(m["inferStringPair"].type() == cbor_type::array);
        CHECK(m["inferNested"].type() == cbor_type::map);
        CHECK(m["emptyList"].type() == cbor_type::array);
        CHECK(m["emptyArray"].type() == cbor_type::array);
        CHECK(m["emptyMap"].type() == cbor_type::map);
        CHECK(m["emptyImap"].type() == cbor_type::map);
        CHECK(m["forcedArray"].type() == cbor_type::array);
        CHECK(m["forcedMapMixedKeys"].type() == cbor_type::map);
        CHECK(m["forcedMapBytesKey"].type() == cbor_type::map);
        CHECK(m["forcedImap"].type() == cbor_type::map);
        CHECK(m["nestedCollections"].type() == cbor_type::array);
        CHECK(m["imapInMap"].type() == cbor_type::map);
    }

    // Top-level initializer list edge cases: empty list and non-string keys.
    check_same(encode_both_init({}), "empty top-level init list");
    check_same(encode_both_init({{1, 2}, {3, 4}}), "integer-keyed top-level pairs");

    // Top-level array/forced forms via the init-list constructors: the top
    // level is always a map, so verify the empty map byte pattern explicitly.
    const auto empty = encode_both_init({});
    CHECK(empty.first == byte_vec{0xA0});
    CHECK(empty.second == byte_vec{0xA0});
}

TEST_CASE("R19: tag and semantic-type adders are byte-identical",
          "[encoder_parity][R19]") {
    static const uint8_t kUuid[16] = {
        0x55, 0x0E, 0x84, 0x00, 0xE2, 0x9B, 0x41, 0xD4,
        0xA7, 0x16, 0x44, 0x66, 0x55, 0x44, 0x00, 0x00};
    static const uint8_t kMag[] = {0x01, 0x00, 0x00};
    static const uint8_t kEncoded[] = {0x82, 0x01, 0x02}; // [1, 2]

    const auto tp = std::chrono::system_clock::time_point{
        std::chrono::seconds{1700000000}};
    const auto tp_neg = std::chrono::system_clock::time_point{
        std::chrono::seconds{-3600}};

    const auto r = encode_both([&](auto& e) {
        e.open_array();
        e.add_tag(999); e.add_int64(5);
        e.add_date_epoch(1234);
        e.add_date_epoch(1234, false);
        e.add_date(tp);
        e.add_date(tp_neg);
        e.add_date(tp, false);
        e.add_days_epoch(30);
        e.add_days_epoch(30, false);
        e.add_days(std::chrono::hours{72});
        e.add_days(std::chrono::hours{72}, false);
        e.add_date_string("2024-01-02T03:04:05Z");
        e.add_date_string("2024-01-02T03:04:05Z", false);
        e.add_days_string("2024-01-02");
        e.add_days_string("2024-01-02", false);
        e.add_bignum_positive(const_byte_span{kMag, sizeof(kMag)});
        e.add_bignum_positive(const_byte_span{kMag, sizeof(kMag)}, false);
        e.add_bignum_negative(const_byte_span{kMag, sizeof(kMag)});
        e.add_bignum_negative(const_byte_span{kMag, sizeof(kMag)}, false);
        e.add_decimal_fraction(-123, -2);
        e.add_decimal_fraction(-123, -2, false);
        e.add_decimal_fraction_bignum(const_byte_span{kMag, sizeof(kMag)},
                                      false, -2);
        e.add_decimal_fraction_bignum(const_byte_span{kMag, sizeof(kMag)},
                                      true, -2);
        e.add_decimal_fraction_bignum(const_byte_span{kMag, sizeof(kMag)},
                                      true, -2, false);
        e.add_bigfloat(-5, 3);
        e.add_bigfloat(-5, 3, false);
        e.add_bigfloat_bignum(const_byte_span{kMag, sizeof(kMag)}, false, 3);
        e.add_bigfloat_bignum(const_byte_span{kMag, sizeof(kMag)}, true, 3);
        e.add_bigfloat_bignum(const_byte_span{kMag, sizeof(kMag)}, true, 3, false);
        e.add_bignum_positive(const_byte_span{});
        e.add_bignum_negative(const_byte_span{}, false);
        e.add_decimal_fraction(0, 0);
        e.add_bigfloat(0, 0, false);
        e.add_days(std::chrono::minutes{1000});
        e.add_uri("");
        e.add_uri("https://example.com/x");
        e.add_uri("https://example.com/x", false);
        e.add_b64_text("AQID");
        e.add_b64_text("AQID", false);
        e.add_b64url_text("AQID");
        e.add_b64url_text("AQID", false);
        e.add_regex("^a+b$");
        e.add_regex("^a+b$", false);
        e.add_mime_data("text/plain");
        e.add_mime_data("text/plain", false);
        e.add_binary_uuid(const_byte_span{kUuid, sizeof(kUuid)});
        e.add_binary_uuid(const_byte_span{kUuid, sizeof(kUuid)}, false);
        e.add_text_uuid("550e8400-e29b-41d4-a716-446655440000");
        e.add_text_uuid("550e8400-e29b-41d4-a716-446655440000", false);
        e.add_text_uuid("550E8400E29B41D4A716446655440000");
        e.add_encoded(const_byte_span{kEncoded, sizeof(kEncoded)});
        e.add_encoded(encoded_item{const_byte_span{kEncoded, sizeof(kEncoded)}});
        e.add_float(1.5f);
        e.add_float_no_preferred(2.5f);
        e.add_double(3.25);
        e.add_double_no_preferred(4.5);
        e.add_simple(255);
        e.add_undef();
        e.close_array();
    });
    check_same(r, "semantic adders");
}

TEST_CASE("R19: builder, key-proxy and merge paths are byte-identical",
          "[encoder_parity][R19]") {
    static const uint8_t kBytes[] = {0xDE, 0xAD};
    const auto tp = std::chrono::system_clock::time_point{
        std::chrono::seconds{1234567890}};

    const auto r = encode_both([&](auto& e) {
        auto m = e.map();
        m["i64"] = int64_t{-7};
        m["i"] = 5;
        m["u32"] = 7u;
        m["u64"] = uint64_t{1} << 40;
        m["text"] = "hi";
        m["sv"] = std::string_view{"view"};
        m["dbl"] = 2.5;
        m["fl"] = 1.25f;
        m["b"] = true;
        m["n"] = nullptr;
        m["bytes"] = const_byte_span{kBytes, sizeof(kBytes)};
        m["tp"] = tp;
        m["days"] = std::chrono::hours{24};
        m["taggedInt"].tag(999) = int64_t{1};
        m["taggedText"].tag(32) = "https://x";
        m["taggedDbl"].tag(999) = 2.5;
        m["taggedFlt"].tag(999) = 1.25f;
        m["taggedBool"].tag(999) = true;
        m["taggedNull"].tag(999) = nullptr;
        m["taggedU64"].tag(999) = uint64_t{1} << 41;
        m["taggedCstr"].tag(999) = "cs";
        m["taggedBytes"].tag(999) = const_byte_span{kBytes, sizeof(kBytes)};
        m["taggedMap"].tag(99).map()["inner"] = 3;
        m["taggedArr"].tag(99).array().add(1).add(2);
        m["nested"]["a"]["b"] = 11;
        {
            auto sub = m["submap"].map();
            sub["k"] = "v";
        }
        {
            auto arr = m["arr"].array();
            arr.add(1).add("two").add(true).add(nullptr).add(3.5);
            arr << int64_t{9} << 10u << "s" << false;
            auto inner = arr.add_map();
            inner["x"] = 1;
            auto inner2 = arr.add_array();
            inner2.add(1).add(2);
        }
        m.merge("mk_int", 1);
        m.merge("mk_u32", 2u);
        m.merge("mk_text", std::string_view{"t"});
        m.merge("mk_cstr", "cs");
        m.merge("mk_dbl", 1.5);
        m.merge("mk_bool", true);
        m.merge("mk_null", nullptr);
        m.merge("mk_u64", uint64_t{7});
        m.merge("mk_bytes", const_byte_span{kBytes, sizeof(kBytes)});
        m.merge("mk_tp", tp);
        m.merge("mk_days", std::chrono::hours{48});
        m.merge({{"mk_pair_a", 1}, {"mk_pair_b", "x"}});
        m.merge({{1, "int key"}, {std::string_view{"str key"}, 2}});
        m.merge({{"mk_nested", {{"a", 1}, {"b", {2, 3}}}},
                 {"mk_list", arr({1, 2})},
                 {"mk_imap", imap({{1, "u"}})},
                 {"mk_bytes", const_byte_span{kBytes, sizeof(kBytes)}},
                 {"mk_tp", tp},
                 {"mk_u64", cbor_ref(uint64_t{9})}});
    });
    check_same(r, "builder paths");
}

TEST_CASE("R19: invalid inputs raise the same error code in both encoders",
          "[encoder_parity][R19]") {
    // Top-level initializer list element that is not a {key, value} pair.
    {
        int static_code = 0, dyn_code = 0;
        try {
            uint8_t buf[64];
            encoder enc(byte_span{buf, sizeof(buf)},
                        std::initializer_list<cbor_ref>{cbor_ref(int64_t{1})});
            (void)enc.finish();
        } catch (const error& e) {
            static_code = static_cast<int>(e.code());
        }
        try {
            dynamic_encoder enc(
                std::initializer_list<cbor_ref>{cbor_ref(int64_t{1})});
            (void)enc.finish();
        } catch (const error& e) {
            dyn_code = static_cast<int>(e.code());
        }
        CHECK(static_code == static_cast<int>(errc::close_mismatch));
        CHECK(dyn_code == static_code);
    }

    // Top-level element that is a 3-element list, not a 2-element pair.
    {
        int static_code = 0, dyn_code = 0;
        try {
            uint8_t buf[64];
            encoder enc(byte_span{buf, sizeof(buf)}, {{"a", 1, 2}});
            (void)enc.finish();
        } catch (const error& e) {
            static_code = static_cast<int>(e.code());
        }
        try {
            dynamic_encoder enc(
                std::initializer_list<cbor_ref>{{"a", 1, 2}});
            (void)enc.finish();
        } catch (const error& e) {
            dyn_code = static_cast<int>(e.code());
        }
        CHECK(static_code == static_cast<int>(errc::close_mismatch));
        CHECK(dyn_code == static_code);
    }

    // Calls that throw from either encoder through the same API.
    auto codes_of = [](auto&& fn) {
        int s = 0, d = 0;
        try {
            uint8_t buf[1024];
            encoder enc(byte_span{buf, sizeof(buf)});
            fn(enc);
            (void)enc.finish();
        } catch (const error& e) {
            s = static_cast<int>(e.code());
        }
        try {
            dynamic_encoder enc;
            fn(enc);
            (void)enc.finish();
        } catch (const error& e) {
            d = static_cast<int>(e.code());
        }
        return std::pair<int, int>{s, d};
    };

    {
        const uint8_t short_uuid[15] = {};
        const auto c = codes_of([&](auto& e) {
            e.add_binary_uuid(const_byte_span{short_uuid, sizeof(short_uuid)});
        });
        CHECK(c.first == static_cast<int>(errc::unexpected_type));
        CHECK(c.second == c.first);
    }
    {
        const auto c = codes_of([](auto& e) { e.add_text_uuid("not-a-uuid"); });
        CHECK(c.first == static_cast<int>(errc::unexpected_type));
        CHECK(c.second == c.first);
    }
    {
        const auto c = codes_of([](auto& e) {
            auto m = e.map();
            m.merge({{"ok", 1}, 2});
        });
        CHECK(c.first == static_cast<int>(errc::unexpected_type));
        CHECK(c.second == c.first);
    }
    {
        // A complex (list) map key is accepted by both encoders; QCBOR's
        // decoder, not the encoder, rejects such labels later.
        const auto r = encode_both([](auto& e) {
            auto m = e.map();
            m.merge({{{1, 2}, "list key"}});
        });
        check_same(r, "complex list map key");
    }

    // A rejected merge must leave the map untouched in both encoders.
    {
        int static_code = 0, dyn_code = 0;
        byte_vec sa, sb;
        {
            uint8_t buf[1024];
            encoder enc(byte_span{buf, sizeof(buf)});
            {
                auto m = enc.map();
                try {
                    m.merge({{"ok", 1}, 2});
                } catch (const error& e) {
                    static_code = static_cast<int>(e.code());
                }
            }
            sa = to_vec(enc.finish());
        }
        {
            dynamic_encoder enc;
            {
                auto m = enc.map();
                try {
                    m.merge({{"ok", 1}, 2});
                } catch (const error& e) {
                    dyn_code = static_cast<int>(e.code());
                }
            }
            sb = to_vec(enc.finish());
        }
        CHECK(static_code == static_cast<int>(errc::unexpected_type));
        CHECK(dyn_code == static_code);
        CHECK(sa == sb);
        CHECK(sa == byte_vec{0xA0}); // empty map, nothing written
    }

    // Forced map factories validate before an encoder is involved.
    auto factory_code = [](auto&& fn) {
        try {
            (void)fn();
            return 0;
        } catch (const error& e) {
            return static_cast<int>(e.code());
        }
    };
    CHECK(factory_code([] { (void)map({cbor_ref(1)}); })
          == static_cast<int>(errc::unexpected_type));
    CHECK(factory_code([] { (void)map({{"a", 1}, 2}); })
          == static_cast<int>(errc::unexpected_type));
    CHECK(factory_code([] { (void)imap({{"k", 1}}); })
          == static_cast<int>(errc::unexpected_type));
    CHECK(factory_code([] { (void)imap({{1, 2}, {"bad", 3}}); })
          == static_cast<int>(errc::unexpected_type));

    // Calling finish() twice fails the same way in both encoders.
    {
        uint8_t buf[64];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        enc.close_array();
        (void)enc.finish();
        int static_code = 0;
        try {
            (void)enc.finish();
        } catch (const error& e) {
            static_code = static_cast<int>(e.code());
        }

        dynamic_encoder denc;
        denc.open_array();
        denc.close_array();
        (void)denc.finish();
        int dyn_code = 0;
        try {
            (void)denc.finish();
        } catch (const error& e) {
            dyn_code = static_cast<int>(e.code());
        }
        CHECK(static_code != 0);
        CHECK(dyn_code == static_code);
    }

    // Buffer exhaustion is the static encoder's own limit; the dynamic
    // encoder accepts the same logical input.
    {
        uint8_t tiny[2];
        encoder enc(byte_span{tiny, sizeof(tiny)});
        int static_code = 0;
        try {
            enc.add_text("too long");
        } catch (const error& e) {
            static_code = static_cast<int>(e.code());
        }
        CHECK(static_code == static_cast<int>(errc::buffer_too_small));

        dynamic_encoder denc;
        denc.add_text("too long");
        const byte_vec expected = {
            0x68, 't', 'o', 'o', ' ', 'l', 'o', 'n', 'g'};
        CHECK(to_vec(denc.finish()) == expected);
    }
}

TEST_CASE("R19: both encoder public interfaces remain available",
          "[encoder_parity][R19]") {
    // Public type aliases.
    static_assert(std::is_same_v<key_proxy, basic_key_proxy<encoder>>);
    static_assert(std::is_same_v<map_builder, basic_map_builder<encoder>>);
    static_assert(std::is_same_v<array_builder, basic_array_builder<encoder>>);
    static_assert(std::is_same_v<dynamic_key_proxy,
                                 basic_key_proxy<dynamic_encoder>>);
    static_assert(std::is_same_v<dynamic_map_builder,
                                 basic_map_builder<dynamic_encoder>>);
    static_assert(std::is_same_v<dynamic_array_builder,
                                 basic_array_builder<dynamic_encoder>>);

    // Fluent return types and result types used by callers.
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().add_int64(0)), encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().add_int64(0)),
        dynamic_encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().add_uri(std::string_view{})),
        encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().add_uri(std::string_view{})),
        dynamic_encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().add_binary_uuid(const_byte_span{})),
        encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().add_binary_uuid(const_byte_span{})),
        dynamic_encoder&>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().map()), map_builder>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().map()), dynamic_map_builder>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().array()), array_builder>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().array()), dynamic_array_builder>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().finish()), const_byte_span>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().finish()), const_byte_span>);
    static_assert(std::is_same_v<
        decltype(std::declval<encoder&>().is_map()), bool>);
    static_assert(std::is_same_v<
        decltype(std::declval<dynamic_encoder&>().is_map()), bool>);

    // cbor_ref factory functions keep returning cbor_ref.
    static_assert(std::is_same_v<decltype(arr({})), cbor_ref>);
    static_assert(std::is_same_v<decltype(map({})), cbor_ref>);
    static_assert(std::is_same_v<decltype(imap({})), cbor_ref>);

    // Runtime shape of the top-level state queries.
    {
        uint8_t buf[64];
        encoder enc(byte_span{buf, sizeof(buf)});
        CHECK_FALSE(enc.is_map());
        CHECK_FALSE(enc.is_array());
        {
            auto m = enc.map();
            CHECK(enc.is_map());
            CHECK_FALSE(enc.is_array());
        }
        (void)enc.finish();
    }
    {
        dynamic_encoder enc;
        CHECK_FALSE(enc.is_map());
        CHECK_FALSE(enc.is_array());
        {
            auto m = enc.map();
            CHECK(enc.is_map());
            CHECK_FALSE(enc.is_array());
        }
        (void)enc.finish();
    }

    // dynamic_encoder construction / reservation / data() contracts.
    {
        dynamic_encoder enc(64);
        enc.reserve(256);
        CHECK(enc.capacity() >= 256);
        enc.add_int64(1);
        CHECK(enc.data().size() == 0);
        const auto out = enc.finish();
        CHECK(out.size() == 1);
        CHECK(enc.data().size() == 1);
    }
}
