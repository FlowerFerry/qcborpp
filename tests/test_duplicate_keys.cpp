/*
 * tests/test_duplicate_keys.cpp
 *
 * R04 regression tests: duplicate map keys must be rejected by prefetch,
 * and INT64 / UINT64 keys must stay distinct.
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
    enc.close_map();
    return enc.finish();
}

const_byte_span dup_int_map(dynamic_encoder& enc) {
    enc.open_map();
    enc.add_int64(1); enc.add_int64(10);
    enc.add_int64(1); enc.add_int64(20);
    enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R04: prefetch rejects duplicate text keys",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(true);
    bool threw = false;
    try {
        auto m = dec.map();
        (void)m;
    } catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::duplicate_label);
    }
    CHECK(threw);
    CHECK(dec.error_state().value() ==
          static_cast<int>(errc::duplicate_label));
    CHECK(dec.finish().value() == static_cast<int>(errc::duplicate_label));
}

TEST_CASE("R04: prefetch rejects duplicate integer keys",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_int_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(true);
    bool threw = false;
    try {
        auto m = dec.map();
        (void)m;
    } catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::duplicate_label);
    }
    CHECK(threw);
    CHECK(dec.error_state().value() ==
          static_cast<int>(errc::duplicate_label));
    CHECK(dec.finish().value() == static_cast<int>(errc::duplicate_label));
}

TEST_CASE("R04: lazy lookup still rejects duplicate keys",
          "[duplicate_keys][R04]") {
    {
        dynamic_encoder enc;
        const auto data = dup_text_map(enc);
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto m = dec.map();
        bool threw = false;
        try { (void)m["a"].as_int64(); }
        catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::duplicate_label);
        }
        CHECK(threw);
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
    {
        dynamic_encoder enc;
        const auto data = dup_int_map(enc);
        decoder dec(data);
        dec.set_force_prefetch(false);
        auto m = dec.map();
        bool threw = false;
        try { (void)m[1].as_int64(); }
        catch (const error& e) {
            threw = true;
            CHECK(e.code() == errc::duplicate_label);
        }
        CHECK(threw);
        CHECK(dec.finish().value() ==
              static_cast<int>(errc::duplicate_label));
    }
}

TEST_CASE("R04: contains/size cannot mask duplicates",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    const auto data = dup_text_map(enc);

    decoder dec(data);
    dec.set_force_prefetch(false);
    auto m = dec.map();

    bool threw = false;
    try { (void)m.contains("a"); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::duplicate_label);
    }
    CHECK(threw);

    // The failed prefetch must not expose the partial cache.
    threw = false;
    try { (void)m["a"].as_int64(); }
    catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::duplicate_label);
    }
    CHECK(threw);
    CHECK(dec.finish().value() == static_cast<int>(errc::duplicate_label));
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

TEST_CASE("R04: duplicate UINT64 keys are rejected by prefetch",
          "[duplicate_keys][R04]") {
    dynamic_encoder enc;
    enc.open_map();
    enc.add_uint64(UINT64_MAX); enc.add_int64(1);
    enc.add_uint64(UINT64_MAX); enc.add_int64(2);
    enc.close_map();
    const auto data = enc.finish();

    decoder dec(data);
    dec.set_force_prefetch(true);
    bool threw = false;
    try {
        auto m = dec.map();
        (void)m;
    } catch (const error& e) {
        threw = true;
        CHECK(e.code() == errc::duplicate_label);
    }
    CHECK(threw);
    CHECK(dec.finish().value() ==
          static_cast<int>(errc::duplicate_label));
}
