/*
 * tests/test_duplicate_keys.cpp
 *
 * R04 regression tests: prefetch continues after a duplicate key, records
 * the duplicate, and reports duplicate_label only for that key.  Other keys
 * stay usable; finish() still reports the duplicate.  INT64 / UINT64 labels
 * stay distinct.
 *
 * Tag: [duplicate_keys][R04]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string_view>
#include <vector>

using namespace qcborpp;

namespace {

const_byte_span dup_text_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text("a"); enc.add_int64(1);
    enc.add_text("a"); enc.add_int64(2);
    enc.add_text("b"); enc.add_int64(3);
    enc.close_map();
    return enc.finish();
}

const_byte_span dup_int_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_int64(1); enc.add_int64(10);
    enc.add_int64(1); enc.add_int64(20);
    enc.add_int64(2); enc.add_int64(30);
    enc.close_map();
    return enc.finish();
}

template <class F>
void expect_error(F&& f, errc code) {
    bool threw = false;
    try { f(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == code);
    }
    CHECK(threw);
}

} // namespace

TEST_CASE("R04: prefetch continues after a duplicate text key",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(true);
    {
        auto m = dec.map();          // must not throw; prefetch continues
        CHECK(m["b"].as_int64() == 3);
        expect_error([&] { (void)m["a"].as_int64(); },
                     errc::duplicate_label);
        // A duplicate on "a" must not poison the other keys.
        CHECK(m["b"].as_int64() == 3);
        CHECK(m.contains("b"));
        expect_error([&] { (void)m.contains("a"); },
                     errc::duplicate_label);
        expect_error([&] { (void)m.size(); }, errc::duplicate_label);
    }
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

TEST_CASE("R04: prefetch continues after a duplicate integer key",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_int_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(true);
    {
        auto m = dec.map();
        CHECK(m[2].as_int64() == 30);
        expect_error([&] { (void)m[1].as_int64(); },
                     errc::duplicate_label);
        CHECK(m[2].as_int64() == 30);
        CHECK(m.contains(2));
        expect_error([&] { (void)m.contains(1); },
                     errc::duplicate_label);
        expect_error([&] { (void)m.size(); }, errc::duplicate_label);
    }
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

TEST_CASE("R04: lazy duplicate lookup does not poison other keys",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(false);
    {
        auto m = dec.map();
        expect_error([&] { (void)m["a"].as_int64(); },
                     errc::duplicate_label);
        // The duplicate error is recoverable for other keys.
        CHECK(m["b"].as_int64() == 3);
    }
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

TEST_CASE("find and integer iteration reject duplicates before returning any entries",
          "[duplicate_keys][find_api]") {
    // {"a": 1, 1: 2, "a": 3, 1: 4, 2: 5}
    const uint8_t data[] = {0xA5, 0x61, 'a', 1, 1, 2, 0x61, 'a', 3, 1, 4, 2, 5};
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder dec{const_byte_span{data, sizeof(data)}};
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_error([&] { (void)m.find("a"); }, errc::duplicate_label);
            expect_error([&] { (void)m.find(1); }, errc::duplicate_label);
            int visits = 0;
            auto visit = [&](const auto&, const decoded_item&) { ++visits; };
            expect_error([&] { m.for_each_integer(visit); }, errc::duplicate_label);
            CHECK(visits == 0);
            const auto other = m.find(2);
            REQUIRE(other.has_value());
            CHECK(other->as_int64() == 5);
        }
        CHECK(dec.error_state() == errc::duplicate_label);
        expect_error([&] { dec.finish_or_throw(); }, errc::duplicate_label);
        CHECK(dec.is_finished());
    }
}

TEST_CASE("R04: lazy contains/size cannot mask duplicates",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(false);
    {
        auto m = dec.map();

        expect_error([&] { (void)m.contains("a"); },
                     errc::duplicate_label);
        CHECK(m["b"].as_int64() == 3);
        expect_error([&] { (void)m.size(); }, errc::duplicate_label);
    }
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

TEST_CASE("R04: text and integer keys with the same spelling are distinct",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_text("1"); enc.add_int64(10);
    enc.add_int64(1);  enc.add_int64(20);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 2);
            CHECK(m["1"].as_int64() == 10);
            CHECK(m[1].as_int64() == 20);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R04: INT64 -1 and UINT64_MAX keys are distinct",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_uint64(UINT64_MAX); enc.add_int64(100);
    enc.add_int64(-1);          enc.add_int64(200);
    enc.close_map();
    const auto data = enc.finish();

    for (bool prefetch : {true, false}) {
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m.size() == 2);
            // The int64 API must not pick up the UINT64_MAX entry.
            CHECK(m[-1].as_int64() == 200);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R04: duplicate UINT64 keys are recorded but other keys work",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_uint64(UINT64_MAX); enc.add_int64(1);
    enc.add_uint64(UINT64_MAX); enc.add_int64(2);
    enc.add_int64(2);           enc.add_int64(3);
    enc.close_map();
    const auto data = enc.finish();

    decoder dec(data);
    dec.set_force_prefetch(true);
    {
        auto m = dec.map();
        CHECK(m[2].as_int64() == 3);
        expect_error([&] { (void)m.size(); }, errc::duplicate_label);
    }
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}

// ============================================================================
// R09: lazy duplicate lookups for special text keys (empty / embedded NUL),
// duplicate container chains and batch lookups must not poison subsequent
// normal keys; the duplicate stays recorded so finish() still reports it.
// Tag: [duplicate_keys][R09]
// ============================================================================

namespace {

const_byte_span dup_empty_key_map_r09(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text(""); enc.add_int64(1);
    enc.add_text(""); enc.add_int64(2);
    enc.add_text("b"); enc.add_int64(3);
    enc.close_map();
    return enc.finish();
}

const_byte_span dup_nul_key_map_r09(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text(std::string_view{"a\0b", 3}); enc.add_int64(1);
    enc.add_text(std::string_view{"a\0b", 3}); enc.add_int64(2);
    enc.add_text("b"); enc.add_int64(3);
    enc.close_map();
    return enc.finish();
}

// {"a":{"z":1}, "a":{"z":2}, "b":3}
const_byte_span dup_container_map_r09(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_text("a"); enc.open_map();
        enc.add_text("z"); enc.add_int64(1);
    enc.close_map();
    enc.add_text("a"); enc.open_map();
        enc.add_text("z"); enc.add_int64(2);
    enc.close_map();
    enc.add_text("b"); enc.add_int64(3);
    enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R09: lazy duplicate special text keys keep normal keys usable",
          "[duplicate_keys][R09]") {
    // Empty-string key written twice.
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch << " key=\"\"");
        dynamic_encoder enc;
        const auto data = dup_empty_key_map_r09(enc);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m["b"].as_int64() == 3);

            expect_error([&] { (void)m[""].as_int64(); },
                         errc::duplicate_label);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));

            // The duplicate is confined to the empty key: a normal sibling
            // key must keep working and the duplicate stays recorded.
            CHECK(m["b"].as_int64() == 3);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }

    // NUL-containing key written twice.
    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch << " key=a\\0b");
        dynamic_encoder enc;
        const auto data = dup_nul_key_map_r09(enc);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            CHECK(m["b"].as_int64() == 3);

            expect_error(
                [&] { (void)m[std::string_view{"a\0b", 3}].as_int64(); },
                errc::duplicate_label);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));

            CHECK(m["b"].as_int64() == 3);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
}

TEST_CASE("R09: batch lookup of a duplicate label keeps other keys usable",
          "[duplicate_keys][R09]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            std::vector<decoder::item_spec> specs{
                decoder::item_spec{0, "a", cbor_type::int64, false}};
            std::vector<decoded_item> out;
            const auto ec = m.get_items(specs, out);
            CHECK(ec == errc::duplicate_label);
            CHECK(out.empty());
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));

            // Other keys remain readable; the duplicate stays recorded.
            CHECK(m["b"].as_int64() == 3);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
}

TEST_CASE("R09: duplicate container chain keeps normal keys usable",
          "[duplicate_keys][R09]") {
    dynamic_encoder enc;
    const auto data = dup_container_map_r09(enc);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            expect_error([&] { (void)m["a"]["z"]; },
                         errc::duplicate_label);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));

            CHECK(m["b"].as_int64() == 3);
            CHECK(dec.error_state().value() ==
                  static_cast<int>(errc::duplicate_label));
        }
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
}
