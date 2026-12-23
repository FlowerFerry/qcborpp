/*
 * tests/test_batch_get_items_limit.cpp
 *
 * R05 regression tests: map_scope::get_items() and decoder::get_items_in_map()
 * must not expose QCBOR's 64-entry found-item bitmap limit.
 *
 * Covered:
 *   - 63/64/65/100/128 specs: every found item returned in request order with
 *     exact label and value, decoder state clean
 *   - missing specs inside and beyond the 64-entry boundary come back as
 *     cbor_type::none (never a fabricated int64 value)
 *   - a real duplicate label in a small batch and past the 64-spec boundary
 *     still reports duplicate_label (62)
 *   - both APIs, error_state() and finish()
 *
 * Tag: [batch_items][R05]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <vector>

using namespace qcborpp;

namespace {

using spec_t = decoder::item_spec;

spec_t int_spec(int64_t label) {
    return spec_t{label, nullptr, cbor_type::int64, true};
}

// Map with integer labels first..first+count-1; value for label k is k + 1000.
std::vector<uint8_t> make_int_map_range(int first, int count) {
    uint8_t buf[8192];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        for (int i = 0; i < count; ++i) {
            const int64_t label = first + i;
            m[label] = int64_t{label + 1000};
        }
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<uint8_t> make_int_map(int nkeys) {
    return make_int_map_range(0, nkeys);
}

// Duplicate integer key 1 followed by key 2.
std::vector<uint8_t> make_dup_map() {
    uint8_t buf[256];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        m[int64_t{1}] = int64_t{100};
        m[int64_t{1}] = int64_t{200};
        m[int64_t{2}] = int64_t{300};
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

// Keys 0..69 with key 67 written twice: the duplicate sits in the tail of a
// 70-spec request, past the 64-entry boundary.
std::vector<uint8_t> make_late_dup_map() {
    uint8_t buf[4096];
    encoder enc(byte_span{buf, sizeof(buf)});
    {
        auto m = enc.map();
        for (int i = 0; i <= 69; ++i)
            m[int64_t{i}] = int64_t{2000 + i};
        m[int64_t{67}] = int64_t{9999};
    }
    const auto out = enc.finish();
    return std::vector<uint8_t>(out.data(), out.data() + out.size());
}

std::vector<spec_t> spec_range(int begin, int end) {
    std::vector<spec_t> v;
    for (int i = begin; i < end; ++i) v.push_back(int_spec(i));
    return v;
}

struct batch_result {
    std::error_code ec;
    std::vector<decoded_item> out;
    std::error_code state;
    std::error_code finish;
};

// map_scope::get_items on an entered map scope.
batch_result run_scope(const std::vector<uint8_t>& data,
                       const std::vector<spec_t>& specs) {
    batch_result r;
    decoder dec(const_byte_span{data.data(), data.size()});
    {
        auto m = dec.map();
        r.ec = m.get_items(specs, r.out);
    }
    r.state  = dec.error_state();
    r.finish = dec.finish();
    return r;
}

// decoder::get_items_in_map (enters/exits the map internally).
batch_result run_decoder(const std::vector<uint8_t>& data,
                         const std::vector<spec_t>& specs) {
    batch_result r;
    decoder dec(const_byte_span{data.data(), data.size()});
    r.ec     = dec.get_items_in_map(specs, r.out);
    r.state  = dec.error_state();
    r.finish = dec.finish();
    return r;
}

// Every requested label is present: exact request order, value 1000+label.
void check_all_present(const batch_result& r, int n) {
    INFO("n=" << n);
    REQUIRE(!r.ec);
    REQUIRE(r.out.size() == static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        INFO("item " << i);
        CHECK(r.out[i].type == cbor_type::int64);
        CHECK(r.out[i].label_type == cbor_type::int64);
        CHECK(r.out[i].label.int64_label == i);
        CHECK(r.out[i].value.int64_val == 1000 + i);
    }
    CHECK(!r.state);
    CHECK(!r.finish);
}

// First n_present specs found (labels 0..n_present-1), trailing specs missing.
void check_tail_missing(const batch_result& r, int n_present) {
    INFO("n_present=" << n_present);
    REQUIRE(!r.ec);
    REQUIRE(r.out.size() == static_cast<size_t>(n_present) + 1);
    for (int i = 0; i < n_present; ++i) {
        INFO("item " << i);
        CHECK(r.out[i].type == cbor_type::int64);
        CHECK(r.out[i].value.int64_val == 1000 + i);
    }
    INFO("missing tail item");
    CHECK(r.out[n_present].type == cbor_type::none);
    CHECK(!r.state);
    CHECK(!r.finish);
}

} // namespace

TEST_CASE("R05: batch lookup across the 64-spec boundary returns every item",
          "[batch_items][R05]") {
    for (int n : {63, 64, 65, 100, 128}) {
        INFO("n=" << n);
        const auto data  = make_int_map(n);
        const auto specs = spec_range(0, n);
        check_all_present(run_scope(data, specs), n);
        check_all_present(run_decoder(data, specs), n);
    }
}

TEST_CASE("R05: missing specs above 64 come back as cbor_type::none",
          "[batch_items][R05]") {
    // Baseline: missing label well below the limit.
    {
        const auto data = make_int_map(8);
        auto specs = spec_range(0, 8);
        specs.push_back(int_spec(999));
        check_tail_missing(run_scope(data, specs), 8);
        check_tail_missing(run_decoder(data, specs), 8);
    }

    // Missing spec at index 64 (65 specs: labels 0..63 present, 999 missing).
    {
        const auto data = make_int_map(64);
        auto specs = spec_range(0, 64);
        specs.push_back(int_spec(999));
        check_tail_missing(run_scope(data, specs), 64);
        check_tail_missing(run_decoder(data, specs), 64);
    }

    // Missing spec at index 0 (map holds keys 1..64, request is 0..64).
    {
        const auto data = make_int_map_range(1, 64);
        const auto specs = spec_range(0, 65);
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 65);
            INFO("missing first item");
            CHECK(r.out[0].type == cbor_type::none);
            for (int i = 1; i <= 64; ++i) {
                INFO("item " << i);
                CHECK(r.out[i].type == cbor_type::int64);
                CHECK(r.out[i].value.int64_val == 1000 + i);
            }
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }

    // 128 specs: labels 0..99 present, 28 trailing missing labels.
    {
        const auto data = make_int_map(100);
        auto specs = spec_range(0, 100);
        for (int i = 0; i < 28; ++i) specs.push_back(int_spec(500 + i));
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            REQUIRE(!r.ec);
            REQUIRE(r.out.size() == 128);
            for (int i = 0; i < 100; ++i) {
                INFO("present item " << i);
                CHECK(r.out[i].type == cbor_type::int64);
                CHECK(r.out[i].value.int64_val == 1000 + i);
            }
            for (int i = 100; i < 128; ++i) {
                INFO("missing item " << i);
                CHECK(r.out[i].type == cbor_type::none);
            }
            CHECK(!r.state);
            CHECK(!r.finish);
        }
    }
}

TEST_CASE("R05: true duplicate labels still report duplicate_label",
          "[batch_items][R05]") {
    // Small batch: duplicate integer key 1.
    {
        const auto data = make_dup_map();
        const std::vector<spec_t> specs{int_spec(1), int_spec(2)};
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::duplicate_label);
            CHECK(r.out.empty());
            CHECK(r.state == errc::duplicate_label);
            CHECK(r.finish == errc::duplicate_label);
        }
    }

    // Duplicate key 67 sits past the 64-spec boundary of a 70-spec request.
    {
        const auto data = make_late_dup_map();
        const auto specs = spec_range(0, 70);
        for (const auto& r : {run_scope(data, specs), run_decoder(data, specs)}) {
            CHECK(r.ec == errc::duplicate_label);
            CHECK(r.out.empty());
            CHECK(r.state == errc::duplicate_label);
            CHECK(r.finish == errc::duplicate_label);
        }
    }
}
