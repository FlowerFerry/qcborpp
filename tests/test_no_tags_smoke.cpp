/*
 * tests/test_no_tags_smoke.cpp
 *
 * QCBOR and the wrapper are compiled together with QCBOR_DISABLE_TAGS.
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>

using namespace qcborpp;

TEST_CASE("tag-free values have no tag metadata in either lookup mode") {
    dynamic_encoder enc;
    enc.open_map().add_text("v").add_int64(42)
       .add_int64(1).open_array().add_text("text").close_array().close_map();
    const auto data = enc.finish();
    for (bool prefetch : {false, true}) {
        CAPTURE(prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();
            auto value = m["v"];
            CHECK_FALSE(value.is_tag());
            CHECK_FALSE(value.tag_number().has_value());
            CHECK(value.as_int64() == 42);
            auto a = m[1].as_array();
            auto text = a.next();
            CHECK_FALSE(text.is_tag());
            CHECK(text.as_string() == "text");
            CHECK(a.done());
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("a tagged input reports tags_disabled instead of exposing its payload") {
    const uint8_t tagged[] = {0xC1, 0x01}; // 1(1), epoch date
    decoder dec{const_byte_span{tagged, sizeof(tagged)}};
    try {
        (void)dec.v_get_next();
        FAIL("tagged input was accepted");
    } catch (const error& e) {
        CHECK(e.code() == errc::tags_disabled);
    }
    CHECK(dec.error_state() == errc::tags_disabled);
    CHECK(dec.finish() == errc::tags_disabled);
}
