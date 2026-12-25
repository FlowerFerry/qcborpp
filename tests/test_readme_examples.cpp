/*
 * tests/test_readme_examples.cpp
 *
 * R20 regression tests: every complete example in README.md must compile and
 * run as documented.  Each TEST_CASE reproduces one README example (only the
 * surrounding context such as `data` / decoder construction is supplied where
 * the README shows a fragment) and checks the documented output.
 *
 * Keep these cases in sync with README.md when an example changes.
 *
 * Tag: [readme][R20]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace qcborpp;

namespace {

// [{"x":1}, 42]
const uint8_t kArrayData[] = {0x82, 0xA1, 0x61, 'x', 0x01, 0x18, 42};

template <typename Fn>
int error_code_of(Fn&& fn) {
    try {
        fn();
        return 0;
    } catch (const error& e) {
        return static_cast<int>(e.code());
    }
}

} // namespace

TEST_CASE("R20: README Quick Start encoding and decoding", "[readme][R20]") {
    // ── Encoding ──
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});

    {
        auto m = enc.map();
        m["name"]    = "example";
        m["count"]   = 42;
        m["active"]  = true;
        m["version"] = 1.5;
        m["comment"] = nullptr;       // CBOR null

        // Nested array
        {
            auto arr = m["tags"].array();
            arr << "cbor" << "c++" << "header-only";
        }

        // Nested map (chained)
        m["meta"]["author"] = "qcborpp team";
    }

    auto data = enc.finish();  // const_byte_span

    // ── Decoding ──
    decoder dec(data);

    std::string_view name;
    int64_t count = 0;
    bool active = false;
    double version = 0.0;
    std::vector<std::string_view> tags;
    std::string_view author;

    if (dec.is_map()) {
        auto m = dec.map();

        name    = std::string_view{m["name"]};
        count   = int64_t{m["count"]};
        active  = bool{m["active"]};
        version = double{m["version"]};

        // Nested array
        {
            auto tags_scope = m["tags"].as_array();
            while (!tags_scope.done()) {
                std::string_view tag = tags_scope.next();
                tags.push_back(tag);
            }
        }

        // Chained nested map
        author = std::string_view{m["meta"]["author"]};
    }

    auto ec = dec.finish();
    CHECK(!ec);

    CHECK(name == "example");
    CHECK(count == 42);
    CHECK(active);
    CHECK(version == 1.5);
    REQUIRE(tags.size() == 3);
    CHECK(tags[0] == "cbor");
    CHECK(tags[1] == "c++");
    CHECK(tags[2] == "header-only");
    CHECK(author == "qcborpp team");
}

TEST_CASE("R20: README Quick Start dynamic encoder", "[readme][R20]") {
    // dynamic_encoder: auto-sizing buffer, two-pass deferred encoding
    dynamic_encoder enc;

    {
        auto m = enc.map();
        m["key"] = "value";
        m["num"] = 100;
    }

    auto data = enc.finish();

    decoder dec(data);
    {
        auto m = dec.map();
        CHECK(std::string_view{m["key"]} == "value");
        CHECK(int64_t{m["num"]} == 100);
        CHECK(m.size() == 2);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook Dates and Times", "[readme][R20]") {
    // ── encode ──
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        using namespace std::chrono;

        // epoch seconds (CBOR tag 1)
        m["created"] = system_clock::time_point{seconds(1710000000)};
        m["updated"] = system_clock::now();

        // epoch days (CBOR tag 100)
        m["expires"] = duration<unsigned, std::ratio<86400>>(30);

        // date string (CBOR tag 0) / days string (CBOR tag 1004)
        m["date_str"].tag(0) = std::string_view{"2024-03-09"};
        m["days_str"].tag(1004) = std::string_view{"2024-03-09"};
    }
    auto data = enc.finish();

    // ── decode ──
    decoder dec(data);
    {
        auto m = dec.map();
        auto created = m["created"].as_time_point();          // → time_point
        auto expires = m["expires"].as_days_duration();       // → duration<int64_t,ratio<86400>>
        int64_t raw_sec  = m["created"].as_date_epoch();      // → 1710000000
        int64_t raw_days = m["expires"].as_days_epoch();      // → 30
        auto date_str = m["date_str"].as_date_string();
        auto days_str = m["days_str"].as_days_string();

        CHECK(created == std::chrono::system_clock::time_point{
                              std::chrono::seconds(1710000000)});
        CHECK(expires == std::chrono::duration<int64_t, std::ratio<86400>>(30));
        CHECK(raw_sec == 1710000000);
        CHECK(raw_days == 30);
        CHECK(date_str == "2024-03-09");
        CHECK(days_str == "2024-03-09");
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook semantic tags (URI, base64, UUID, regex, MIME)",
          "[readme][R20]") {
    uint8_t buf[512];
    uint8_t uuid_bytes[16] = {};
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();

        // keyed values with the required tags
        m["homepage"].tag(32) = std::string_view{"https://example.com"}; // URI
        m["payload"].tag(34)  = std::string_view{"SGVsbG8="};            // base64
        m["id"].tag(37)       = const_byte_span{uuid_bytes, 16};         // UUID
        m["pattern"].tag(35)  = std::string_view{"^[a-z]+@[a-z]+\\.com$"};
        m["mime"].tag(36)     = std::string_view{"{\"key\": 1}"};
    }
    auto data = enc.finish();

    // decode
    decoder dec(data);
    {
        auto m = dec.map();
        std::string_view uri = m["homepage"].as_uri();    // requires tag 32
        std::string_view b64 = m["payload"].as_b64_text();
        const_byte_span uuid  = m["id"].as_uuid();        // requires tag 37, 16 bytes
        auto regex  = m["pattern"].as_regex();
        auto mime   = m["mime"].as_mime_data();

        CHECK(uri == "https://example.com");
        CHECK(b64 == "SGVsbG8=");
        CHECK(uuid.size() == 16);
        CHECK(regex == "^[a-z]+@[a-z]+\\.com$");
        CHECK(mime == "{\"key\": 1}");
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook bignums, decimal fractions, bigfloats",
          "[readme][R20]") {
    uint8_t buf[512];
    uint8_t big[] = {0x01, 0x00, 0x00, 0x00};   // 16777216 in big-endian
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["big"].tag(2) = const_byte_span{big, sizeof(big)}; // positive bignum
        m["neg"].tag(3) = const_byte_span{big, sizeof(big)}; // negative bignum

        {
            auto df = m["val"].tag(4).array();               // decimal fraction
            df << -5 << 314159;                              // 3.14159
        }
        {
            auto bf = m["bf"].tag(5).array();                // bigfloat
            bf << -13 << 13107;                              // 1.6
        }
    }
    auto data = enc.finish();

    // decode
    decoder dec(data);
    {
        auto m = dec.map();
        auto bn = m["big"].as_bignum();     // const_byte_span magnitude; sign via type()
        auto df = m["val"].as_decimal_fraction();  // exp_and_mantissa
        auto bf = m["bf"].as_bigfloat();           // exp_and_mantissa
        // df.is_bignum() → false: df.as_integer() → std::optional<int64_t>
        // df.is_bignum() → true: df.as_big_num() → std::optional<const_byte_span>

        CHECK(bn.size() == sizeof(big));
        if (bn.size() == sizeof(big)) {
            CHECK(bn[0] == 0x01);
            CHECK(bn[1] == 0x00);
            CHECK(bn[2] == 0x00);
            CHECK(bn[3] == 0x00);
        }
        CHECK(m["big"].type() == cbor_type::pos_bignum);
        CHECK(m["neg"].type() == cbor_type::neg_bignum);

        CHECK_FALSE(df.is_bignum());
        CHECK(df.exponent == -5);
        CHECK(df.as_integer().has_value());
        if (df.as_integer()) CHECK(*df.as_integer() == 314159);

        CHECK_FALSE(bf.is_bignum());
        CHECK(bf.exponent == -13);
        CHECK(bf.as_integer().has_value());
        if (bf.as_integer()) CHECK(*bf.as_integer() == 13107);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook integer-keyed maps", "[readme][R20]") {
    // encode
    uint8_t buf[256];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m[1] = "first";
        m[2] = true;
        m[3] = 3.14;
    }
    auto data = enc.finish();

    // decode
    decoder dec(data);
    {
        auto m = dec.map();
        auto v1 = std::string_view{m[1]};
        auto v2 = m[2].as_bool();
        auto v3 = double{m[3]};

        CHECK(v1 == "first");
        CHECK(v2 == true);
        CHECK(v3 == 3.14);
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook complex nesting map -> array -> map",
          "[readme][R20]") {
    // encode
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        {
            auto arr = m["items"].array();
            {
                auto item = arr.add_map();
                item["id"] = 1;
                item["name"] = "alpha";
            }
            {
                auto item = arr.add_map();
                item["id"] = 2;
                item["name"] = "beta";
            }
        }
    }
    auto data = enc.finish();

    // decode
    decoder dec(data);
    {
        auto m = dec.map();
        std::vector<std::pair<int64_t, std::string>> items_out;
        {
            auto items = m["items"].as_array();
            while (!items.done()) {
                auto item = items.next().as_map();
                auto id   = int64_t{item["id"]};
                auto name = std::string_view{item["name"]};
                items_out.emplace_back(id, std::string(name));
            }
        }
        REQUIRE(items_out.size() == 2);
        CHECK(items_out[0].first == 1);
        CHECK(items_out[0].second == "alpha");
        CHECK(items_out[1].first == 2);
        CHECK(items_out[1].second == "beta");
    }
    CHECK(!dec.finish());
}

TEST_CASE("R20: README cookbook initializer-list encoding", "[readme][R20]") {
    // Flat map with mixed types
    {
        uint8_t buf[512];
        encoder enc(byte_span{buf, sizeof(buf)}, {
            {"pi",      3.141},
            {"happy",   true},
            {"name",    "Niels"},
            {"nothing", nullptr},
        });
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(double{m["pi"]} == 3.141);
            CHECK(bool{m["happy"]} == true);
            CHECK(std::string_view{m["name"]} == "Niels");
            CHECK(m["nothing"].type() == cbor_type::null_v);
        }
        CHECK(!dec.finish());
    }

    // Nested structures + decoding init-list output
    {
        uint8_t buf[512];
        encoder enc(byte_span{buf, sizeof(buf)}, {
            {"answer", {{"everything", 42}}},             // nested map
            {"list",   {1, 0, 2}},                         // array (auto-detected)
            {"object", {{"currency", "USD"}, {"value", 42.99}}},
        });
        auto data = enc.finish();

        // Decoding init-list output: decode normally
        decoder dec(data);
        {
            auto m = dec.map();
            auto v = int64_t{m["answer"]["everything"]};  // 42
            CHECK(v == 42);

            {
                auto list = m["list"].as_array();
                std::vector<int64_t> values;
                while (!list.done()) values.push_back(int64_t{list.next()});
                REQUIRE(values.size() == 3);
                CHECK(values[0] == 1);
                CHECK(values[1] == 0);
                CHECK(values[2] == 2);
            }
            CHECK(std::string_view{m["object"]["currency"]} == "USD");
            CHECK(double{m["object"]["value"]} == 42.99);
        }
        CHECK(!dec.finish());
    }

    // Override inference with factories
    {
        uint8_t buf[512];
        encoder enc(byte_span{buf, sizeof(buf)}, {
            {"tags",     arr({"a", "b", "c"})},            // force array
            {"metadata", map({{"ver", 1}, {"lang", "en"}})}, // force map (any key type)
            {"dict",     imap({{1, "first"}, {2, "second"}})},// force int-keyed map
        });
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(m["tags"].type() == cbor_type::array);
            CHECK(m["metadata"].type() == cbor_type::map);
            CHECK(m["dict"].type() == cbor_type::map);
            CHECK(int64_t{m["metadata"]["ver"]} == 1);
            CHECK(std::string_view{m["metadata"]["lang"]} == "en");
            CHECK(std::string_view{m["dict"][1]} == "first");
            CHECK(std::string_view{m["dict"][2]} == "second");
        }
        CHECK(!dec.finish());
    }

    // Arrays of objects
    {
        uint8_t buf[1024];
        encoder enc(byte_span{buf, sizeof(buf)}, {
            {"rows", arr({
                map({{"id", 1}, {"name", "alpha"}}),
                map({{"id", 2}, {"name", "beta"}}),
                map({{"id", 3}, {"name", "gamma"}}),
            })},
        });
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            auto rows = m["rows"].as_array();
            CHECK(rows.size() == 3);
            std::size_t n = 0;
            while (!rows.done()) {
                auto row = rows.next().as_map();
                CHECK(int64_t{row["id"]} == static_cast<int64_t>(n) + 1);
                ++n;
            }
            CHECK(n == 3);
        }
        CHECK(!dec.finish());
    }

    // Dynamic encoder (auto-sizing)
    {
        dynamic_encoder enc({
            {"key", "value"},
            {"nested", {{"inner", 99}}},
            {"items", arr({1, 2, 3})},
        });
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(std::string_view{m["key"]} == "value");
            CHECK(int64_t{m["nested"]["inner"]} == 99);
            CHECK(m["items"].type() == cbor_type::array);
        }
        CHECK(!dec.finish());
    }

    // Chrono support
    {
        uint8_t buf[512];
        using namespace std::chrono;
        encoder enc(byte_span{buf, sizeof(buf)}, {
            {"created", system_clock::now()},
            {"expires", duration<int, std::ratio<86400>>(30)},
        });
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            auto expires = m["expires"].as_days_duration();
            CHECK(expires == duration<int64_t, std::ratio<86400>>(30));
            CHECK(m["created"].type() == cbor_type::date_epoch);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R20: README cookbook map_builder::merge", "[readme][R20]") {
    // Single key-value merge (chaining returns *this)
    {
        uint8_t buf[512];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m["base"] = "static_value";
            m.merge("count", 42)
             .merge("name", std::string_view{"Niels"})
             .merge("active", true);        // map stays open after merge
        }
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(std::string_view{m["base"]} == "static_value");
            CHECK(int64_t{m["count"]} == 42);
            CHECK(std::string_view{m["name"]} == "Niels");
            CHECK(bool{m["active"]} == true);
        }
        CHECK(!dec.finish());
    }

    // Initializer-list merge
    {
        uint8_t buf[512];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m.merge({{"a", 1}, {"b", "hello"}, {"c", 3.14}});
        }
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(int64_t{m["a"]} == 1);
            CHECK(std::string_view{m["b"]} == "hello");
            CHECK(double{m["c"]} == 3.14);
        }
        CHECK(!dec.finish());
    }

    // Works with dynamic_encoder too
    {
        dynamic_encoder enc;
        {
            auto m = enc.map();
            m.merge("version", 1.5);
            m.merge("flag", nullptr);
        }
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(double{m["version"]} == 1.5);
            CHECK(m["flag"].type() == cbor_type::null_v);
        }
        CHECK(!dec.finish());
    }

    // Additional types (uint64_t, byte span, chrono)
    {
        uint8_t buf[512];
        uint8_t raw_data[] = {0xDE, 0xAD, 0xBE, 0xEF};
        size_t len = sizeof(raw_data);
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m.merge("max_val", uint64_t(18446744073709551615ULL));
            m.merge("blob", const_byte_span{raw_data, len});
            m.merge("timestamp", std::chrono::system_clock::now());
            m.merge("expiry", std::chrono::duration<int, std::ratio<86400>>(30));
        }
        auto data = enc.finish();

        decoder dec(data);
        {
            auto m = dec.map();
            CHECK(uint64_t{m["max_val"]} == 18446744073709551615ULL);
            auto blob = const_byte_span{m["blob"]};
            CHECK(blob.size() == 4);
            CHECK(m["timestamp"].type() == cbor_type::date_epoch);
            CHECK(m["expiry"].type() == cbor_type::days_epoch);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R20: README cookbook decode performance strategies", "[readme][R20]") {
    // Strategy A: default auto-prefetch — best for many lookups
    {
        uint8_t buf[256];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m["key1"] = 1;
            m["key2"] = 2;
        }
        auto data = enc.finish();

        std::vector<std::string_view> keys = {"key1", "key2"};
        std::vector<int64_t> seen;
        {
            decoder dec(data);
            auto m = dec.map();                    // prefetches the whole map on entry
            for (auto& key : keys) {               // 50 keys → ~16 us
                auto v = int64_t{m[key]};          // O(1) cache hit
                seen.push_back(v);
            }
        }
        REQUIRE(seen.size() == 2);
        CHECK(seen[0] == 1);
        CHECK(seen[1] == 2);
    }

    // Strategy B: batch — best for a known key list
    {
        uint8_t buf[256];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m["key1"] = 1;
            m["key2"] = "two";
        }
        auto data = enc.finish();

        {
            decoder dec(data);
            auto m = dec.map();
            std::vector<decoder::item_spec> specs = {
                {0, "key1", cbor_type::int64, false},
                {0, "key2", cbor_type::text_string, false},
            };
            std::vector<decoded_item> out;
            m.get_items(specs, out);               // single pass for all keys
            REQUIRE(out.size() == 2);
            CHECK(out[0].type == cbor_type::int64);
            CHECK(out[0].value.int64_val == 1);
            CHECK(out[1].type == cbor_type::text_string);
            CHECK(out[1].value.text == "two");
        }
    }

    // Strategy C: lazy — best for 1-2 lookups
    {
        uint8_t buf[256];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto m = enc.map();
            m["key1"] = 1;
        }
        auto data = enc.finish();

        {
            decoder dec(data);
            dec.set_force_prefetch(false);         // opt out of auto-prefetch
            auto m = dec.map();                    // no cache build
            auto v = int64_t{m["key1"]};           // QCBOR Spiffy single-key scan
            CHECK(v == 1);
        }
    }
}

TEST_CASE("R20: README scope and lifetime examples", "[readme][R20]") {
    uint8_t map_buf[256];
    encoder map_enc(byte_span{map_buf, sizeof(map_buf)});
    {
        auto m = map_enc.map();
        m["key"] = 42;
        m["outer"]["inner"] = 1;
    }
    const auto map_data = map_enc.finish();
    const const_byte_span array_data{kArrayData, sizeof(kArrayData)};

    // Cached scalar proxies (prefetch mode)
    {
        decoder dec(map_data);
        item_proxy p([&]() {
            auto m = dec.map();       // prefetches entire map
            return m["key"];           // cached scalar
        }());                          // map_scope destroyed

        int64_t v = p.get_or(-1);      // OK: cached -> 42
        CHECK(v == 42);
        CHECK(p.as_int64() == 42);     // OK: cached scalar
    }

    // A cached container does not become enterable after its scope is gone
    {
        decoder dec(map_data);
        item_proxy p([&]() {
            auto m = dec.map();
            return m["outer"];         // cached map item
        }());

        CHECK(p.is_resolved());        // true
        CHECK(error_code_of([&] { p.as_map(); }) ==
              static_cast<int>(errc::map_not_entered));
    }

    // Lazy proxies (force_prefetch=false)
    {
        decoder dec(map_data);
        dec.set_force_prefetch(false);
        item_proxy p([&]() {
            auto m = dec.map();
            return m["key"];
        }());                          // map_scope destroyed

        CHECK_FALSE(p.is_resolved());  // false
        CHECK(error_code_of([&] { (void)p.get_or(-1); }) ==
              static_cast<int>(errc::map_not_entered));
        CHECK(error_code_of([&] { p.as_map(); }) ==
              static_cast<int>(errc::map_not_entered));
    }

    // Explicit resolve
    {
        decoder dec(map_data);
        item_proxy p([&]() {
            auto m = dec.map();
            auto q = m["key"];
            q.resolve();               // cache while the map is entered
            return q;
        }());

        CHECK(p.get_or(-1) == 42);     // OK: scalar cached -> 42
    }

    // Array scope: scalar
    {
        decoder dec_scalar(array_data);
        item_proxy scalar([&]() {
            auto a = dec_scalar.array();
            { auto inner = a.next().as_map(); (void)inner; } // consume the map
            return a.next();           // cached scalar 42
        }());
        CHECK(scalar.get_or(-1) == 42);  // OK -> 42
    }

    // Array scope: container (fresh decoder: one top-level entry per decoder)
    {
        decoder dec_container(array_data);
        item_proxy container([&]() {
            auto a = dec_container.array();
            return a.next();           // bare map proxy
        }());
        CHECK_FALSE(container.is_resolved());  // false
        CHECK(error_code_of([&] { container.as_map(); }) ==
              static_cast<int>(errc::map_not_entered));
    }
}

TEST_CASE("R20: README safe-decode helper snippets", "[readme][R20]") {
    // ── data for the get_or / try_get snippets ──
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m["name"]  = "Niels";
        m["count"] = 7;
        m["debug"] = true;
        m["ratio"] = 0.25;
        m[42]      = int64_t{42};
    }
    const auto data = enc.finish();

    // get_or — safe access with default fallback
    {
        decoder dec(data);
        {
            auto m = dec.map();
            int64_t port = m["port"].get_or(8080);           // missing key → default
            auto name    = m["name"].get_or(std::string_view{"anonymous"});
            bool debug   = m["debug"].get_or(false);
            double ratio = m["ratio"].get_or(0.5);
            // Also works for uint64_t, and has an int overload for literals:
            int64_t count = m["count"].get_or(0);            // 0 deduces to int → int64_t

            CHECK(port == 8080);
            CHECK(name == "Niels");
            CHECK(debug == true);
            CHECK(ratio == 0.25);
            CHECK(count == 7);
        }
        CHECK(!dec.finish());
    }

    // get_or — key+default on the map itself
    {
        decoder dec(data);
        {
            auto m = dec.map();
            int64_t port  = m.get_or("port", 8080);        // one call, no operator[]
            auto name     = m.get_or("name", std::string_view{"anonymous"});
            bool debug    = m.get_or("debug", false);
            // Also supports int64_t key:
            int64_t val   = m.get_or(42, -1);

            CHECK(port == 8080);
            CHECK(name == "Niels");
            CHECK(debug == true);
            CHECK(val == 42);
        }
        CHECK(!dec.finish());
    }

    // try_get — std::optional access (C++17)
    {
        decoder dec(data);
        {
            auto m = dec.map();

            // Clean separation: nullopt means "absent", 0 means "explicitly zero"
            auto count = m["count"].try_get<int64_t>();  // std::optional<int64_t>
            CHECK(count.has_value());
            if (count) CHECK(*count == 7);

            auto opt = m["optional_key"].try_get<std::string_view>();
            CHECK_FALSE(opt.has_value());

            // Works with any supported type and returns nullopt on type mismatch
            auto bad = m["name"].try_get<int64_t>();     // "Niels" is string → nullopt
            CHECK_FALSE(bad.has_value());

            // Also works directly on map_scope for one less bracket:
            auto count2 = m.try_get<int64_t>("count");     // same as m["count"].try_get<int64_t>()
            CHECK(count2.has_value());
            if (count2) CHECK(*count2 == 7);
            auto ghost = m.try_get<std::string_view>("ghost"); // nullopt
            CHECK_FALSE(ghost.has_value());
        }
        CHECK(!dec.finish());
    }

    // ── data for contains / size / empty / for_each snippets ──
    uint8_t buf2[512];
    encoder enc2(byte_span{buf2, sizeof(buf2)});
    {
        auto m = enc2.map();
        m["name"]           = "Niels";
        m["count"]          = 7;
        m["optional_field"] = "present";
        {
            auto items = m["items"].array();
            items << 1 << 2;
        }
        m["meta"]["author"] = "qcborpp team";
        m[42]               = "forty-two";
    }
    const auto data2 = enc2.finish();

    // contains — key existence check without consuming the cursor
    {
        decoder dec(data2);
        {
            auto m = dec.map();
            CHECK(m.contains("optional_field"));
            if (m.contains("optional_field")) {
                auto val = m["optional_field"];               // safe to access after check
                CHECK(std::string_view{val} == "present");
            }
            // contains() auto-prefetches; subsequent operator[] is O(1) from cache
        }
        CHECK(!dec.finish());

        // Integer-keyed maps also supported:
        decoder dec2(data2);
        {
            auto m2 = dec2.map();
            CHECK(m2.contains(42));
            if (m2.contains(42)) {
                auto val = std::string_view{m2[42]};           // safe access by integer key
                CHECK(val == "forty-two");
            }
        }
        CHECK(!dec2.finish());
    }

    // size — map entry count
    {
        decoder dec(data2);
        {
            auto m = dec.map();
            size_t n = m.size();                               // key-value pair count from CBOR header
            CHECK(n == 6);
        }
        CHECK(!dec.finish());
    }

    // empty — check if map has no entries
    {
        decoder dec(data2);
        {
            auto m = dec.map();
            CHECK_FALSE(m.empty());
            if (m.empty()) { /* nothing to do */ }
        }
        CHECK(!dec.finish());
    }

    // for_each — iterate all entries in one pass
    {
        decoder dec(data2);
        {
            auto m = dec.map();
            bool saw_name = false;
            m.for_each([&](std::string_view key, decoded_item val) {
                if (key == "name") {
                    std::string_view name = val.value.text;
                    saw_name = (name == "Niels");
                }
            });
            // for_each auto-prefetches and returns *this for chaining
            CHECK(saw_name);
        }
        CHECK(!dec.finish());
    }

    // for_each_int — iterate integer-keyed entries
    {
        uint8_t ibuf[128];
        encoder ienc(byte_span{ibuf, sizeof(ibuf)});
        {
            auto m = ienc.map();
            m[1] = 10;
            m[2] = 20;
        }
        const auto idata = ienc.finish();

        decoder dec(idata);
        {
            auto m = dec.map();
            int64_t sum = 0;
            m.for_each_int([&](int64_t key, decoded_item val) {
                // key is the CBOR integer label
                int64_t v = val.value.int64_val;
                sum += key * 100 + v;
            });
            // for_each_int auto-prefetches and returns *this for chaining
            // A UINT64 key above INT64_MAX throws errc::int_overflow instead of
            // fabricating a negative signed key; use for_each_integer() for those maps.
            CHECK(sum == (100 + 10) + (200 + 20));
        }
        CHECK(!dec.finish());
    }

    // for_each_integer — iterate integer-keyed entries with full key types
    {
        uint8_t ubuf[256];
        encoder uenc(byte_span{ubuf, sizeof(ubuf)});
        uenc.open_map();
        uenc.add_int64(1); uenc.add_int64(10);
        uenc.add_uint64(9223372036854775808ULL); uenc.add_int64(20); // UINT64 label > INT64_MAX
        uenc.close_map();
        const auto udata = uenc.finish();

        decoder dec(udata);
        {
            auto m = dec.map();
            int signed_count = 0;
            int unsigned_count = 0;
            m.for_each_integer([&](std::variant<int64_t, uint64_t> key, decoded_item val) {
                (void)val;
                if (std::holds_alternative<uint64_t>(key)) {
                    uint64_t ukey = std::get<uint64_t>(key);  // CBOR UINT64 label > INT64_MAX
                    CHECK(ukey == 9223372036854775808ULL);
                    ++unsigned_count;
                } else {
                    int64_t skey = std::get<int64_t>(key);    // CBOR INT64 label
                    CHECK(skey == 1);
                    ++signed_count;
                }
            });
            // for_each_integer auto-prefetches and returns *this for chaining
            CHECK(signed_count == 1);
            CHECK(unsigned_count == 1);
        }
        CHECK(!dec.finish());
    }

    // Combined pattern
    {
        decoder dec(data2);
        {
            auto m = dec.map();
            if (m.contains("items") && m.size() > 0) {
                auto items = m["items"].as_array();
                CHECK(items.size() == 2);
                while (!items.done()) { (void)items.next(); }
            }
            int64_t count = m["count"].get_or(0);
            CHECK(count == 7);
        }
        CHECK(!dec.finish());
    }
}

TEST_CASE("R20: README low-level API example", "[readme][R20]") {
    // Direct QCBOR calls — no builders, no RAII
    uint8_t buf[512];
    encoder enc(byte_span{buf, sizeof(buf)});
    enc.open_map();
        enc.add_text("key");
        enc.add_int64(42);
    enc.close_map();
    auto data = enc.finish();

    {
        decoder dec(data);
        auto m = dec.map();
        CHECK(int64_t{m["key"]} == 42);
    }

    // Works with both encoder types
    dynamic_encoder dyn;
    dyn.open_array();
        dyn.add_int64(1); dyn.add_int64(2); dyn.add_int64(3);
    dyn.close_array();
    auto result = dyn.finish();

    {
        decoder dec(result);
        auto a = dec.array();
        CHECK(a.size() == 3);
        CHECK(int64_t{a.next()} == 1);
        CHECK(int64_t{a.next()} == 2);
        CHECK(int64_t{a.next()} == 3);
    }
}
