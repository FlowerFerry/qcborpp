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
