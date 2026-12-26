/*
 * tests/test_error.cpp
 *
 * Tests for error handling, exceptions, and error_code mapping.
 */

#include <qcborpp/qcborpp.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace qcborpp;

TEST_CASE("error: qcborpp_category name", "[error]") {
    REQUIRE(std::string(qcborpp_category().name()) == "qcborpp");
}

TEST_CASE("error: make_error_code", "[error]") {
    auto ec = make_error_code(errc::success);
    REQUIRE(!ec);
    REQUIRE(ec.value() == 0);
    REQUIRE(ec.category() == qcborpp_category());
}

TEST_CASE("error: error exception message", "[error]") {
    error e(errc::buffer_too_small);
    REQUIRE(e.code() == errc::buffer_too_small);
    REQUIRE(std::string(e.what()).find("buffer too small") != std::string::npos);
}

TEST_CASE("error: named codes match QCBOR and have specific messages", "[error]") {
    const struct {
        errc code;
        QCBORError native;
    } cases[] = {
        {errc::success, QCBOR_SUCCESS},
        {errc::buffer_too_small, QCBOR_ERR_BUFFER_TOO_SMALL},
        {errc::encode_unsupported, QCBOR_ERR_ENCODE_UNSUPPORTED},
        {errc::buffer_too_large, QCBOR_ERR_BUFFER_TOO_LARGE},
        {errc::array_nesting_too_deep, QCBOR_ERR_ARRAY_NESTING_TOO_DEEP},
        {errc::close_mismatch, QCBOR_ERR_CLOSE_MISMATCH},
        {errc::array_too_long, QCBOR_ERR_ARRAY_TOO_LONG},
        {errc::too_many_closes, QCBOR_ERR_TOO_MANY_CLOSES},
        {errc::array_or_map_still_open, QCBOR_ERR_ARRAY_OR_MAP_STILL_OPEN},
        {errc::open_byte_string, QCBOR_ERR_OPEN_BYTE_STRING},
        {errc::cannot_cancel, QCBOR_ERR_CANNOT_CANCEL},
        {errc::bad_type_7, QCBOR_ERR_BAD_TYPE_7},
        {errc::extra_bytes, QCBOR_ERR_EXTRA_BYTES},
        {errc::unsupported, QCBOR_ERR_UNSUPPORTED},
        {errc::array_or_map_unconsumed, QCBOR_ERR_ARRAY_OR_MAP_UNCONSUMED},
        {errc::bad_int, QCBOR_ERR_BAD_INT},
        {errc::indefinite_string_chunk, QCBOR_ERR_INDEFINITE_STRING_CHUNK},
        {errc::hit_end, QCBOR_ERR_HIT_END},
        {errc::bad_break, QCBOR_ERR_BAD_BREAK},
        {errc::input_too_large, QCBOR_ERR_INPUT_TOO_LARGE},
        {errc::array_decode_nesting_too_deep, QCBOR_ERR_ARRAY_DECODE_NESTING_TOO_DEEP},
        {errc::array_decode_too_long, QCBOR_ERR_ARRAY_DECODE_TOO_LONG},
        {errc::string_too_long, QCBOR_ERR_STRING_TOO_LONG},
        {errc::bad_exp_and_mantissa, QCBOR_ERR_BAD_EXP_AND_MANTISSA},
        {errc::no_string_allocator, QCBOR_ERR_NO_STRING_ALLOCATOR},
        {errc::string_allocate, QCBOR_ERR_STRING_ALLOCATE},
        {errc::map_label_type, QCBOR_ERR_MAP_LABEL_TYPE},
        {errc::unrecoverable_tag_content, QCBOR_ERR_UNRECOVERABLE_TAG_CONTENT},
        {errc::indef_len_strings_disabled, QCBOR_ERR_INDEF_LEN_STRINGS_DISABLED},
        {errc::indef_len_arrays_disabled, QCBOR_ERR_INDEF_LEN_ARRAYS_DISABLED},
        {errc::tags_disabled, QCBOR_ERR_TAGS_DISABLED},
        {errc::too_many_tags, QCBOR_ERR_TOO_MANY_TAGS},
        {errc::unexpected_type, QCBOR_ERR_UNEXPECTED_TYPE},
        {errc::duplicate_label, QCBOR_ERR_DUPLICATE_LABEL},
        {errc::mem_pool_size, QCBOR_ERR_MEM_POOL_SIZE},
        {errc::int_overflow, QCBOR_ERR_INT_OVERFLOW},
        {errc::date_overflow, QCBOR_ERR_DATE_OVERFLOW},
        {errc::exit_mismatch, QCBOR_ERR_EXIT_MISMATCH},
        {errc::no_more_items, QCBOR_ERR_NO_MORE_ITEMS},
        {errc::label_not_found, QCBOR_ERR_LABEL_NOT_FOUND},
        {errc::number_sign_conversion, QCBOR_ERR_NUMBER_SIGN_CONVERSION},
        {errc::conversion_under_over_flow, QCBOR_ERR_CONVERSION_UNDER_OVER_FLOW},
        {errc::map_not_entered, QCBOR_ERR_MAP_NOT_ENTERED},
        {errc::callback_fail, QCBOR_ERR_CALLBACK_FAIL},
        {errc::float_date_disabled, QCBOR_ERR_FLOAT_DATE_DISABLED},
        {errc::half_precision_disabled, QCBOR_ERR_HALF_PRECISION_DISABLED},
        {errc::hw_float_disabled, QCBOR_ERR_HW_FLOAT_DISABLED},
        {errc::float_exception, QCBOR_ERR_FLOAT_EXCEPTION},
        {errc::all_float_disabled, QCBOR_ERR_ALL_FLOAT_DISABLED},
        {errc::recoverable_bad_tag_content, QCBOR_ERR_RECOVERABLE_BAD_TAG_CONTENT},
    };
    for (const auto& test : cases) {
        const std::error_code ec = test.code;
        CAPTURE(ec.value(), test.native);
        CHECK(ec.value() == static_cast<int>(test.native));
        CHECK_FALSE(ec.message().empty());
        CHECK(ec.message() != "unknown error");
    }
}

TEST_CASE("error: check_qcbor_err throws on non-zero", "[error]") {
    REQUIRE_THROWS_AS(check_qcbor_err(1), error);
    REQUIRE_NOTHROW(check_qcbor_err(0));
}

TEST_CASE("error: finish twice throws error", "[error]") {
    dynamic_encoder enc;
    enc.open_array();
    enc.close_array();
    enc.finish();
    REQUIRE_THROWS_AS(enc.finish(), error);
}

TEST_CASE("error: double map() throws", "[error]") {
    dynamic_encoder enc;
    enc.map();
    REQUIRE_THROWS_AS(enc.map(), error);
}

TEST_CASE("error: double array() throws", "[error]") {
    dynamic_encoder enc;
    enc.array();
    REQUIRE_THROWS_AS(enc.array(), error);
}

TEST_CASE("error: decoder finish with unconsumed returns error_code", "[error]") {
    dynamic_encoder enc;
    {
        auto m = enc.map();
        m["a"] = 1;
        m["b"] = 2;
    }
    auto data = enc.finish();

    decoder dec(data);
    auto m = dec.map();
    int64_t v = m["a"];
    REQUIRE(v == 1);
    auto ec = dec.finish();
    REQUIRE(ec != std::error_code{});
}

TEST_CASE("error: is_error_code_enum specialization", "[error]") {
    // This is a compile-time check - if it compiles, it works.
    std::error_code ec = errc::label_not_found;
    REQUIRE(ec == make_error_code(errc::label_not_found));
}

TEST_CASE("error: unknown QCBOR codes retain their value and use the fallback message", "[error]") {
    try {
        check_qcbor_err(255);
        FAIL("an unknown nonzero code must throw");
    } catch (const error& e) {
        const std::error_code ec = e.code();
        CHECK(ec.value() == 255);
        CHECK(ec.category() == qcborpp_category());
        CHECK(ec.message() == "unknown error");
    }
}
