/*
 * tests/test_decimal_bigfloat_rules.cpp
 *
 * R13 regression tests: as_decimal_fraction()/as_bigfloat() must use the same
 * mantissa representation and tag-requirement rules in prefetch and lazy
 * modes. Bignum mantissas keep their raw magnitude bytes; tag requirement
 * combinations agree with QCBOR's CheckTagRequirement.
 *
 * Covered:
 *   - Tag 4 / Tag 5 with bignum mantissa: 1-byte, 9-byte, positive and
 *     negative bignum mantissas
 *   - ordinary integer mantissa (Tag 4 / Tag 5)
 *   - extra outer tag 999 with and without allow_additional
 *   - all tag_requirement combinations (must/optional/notag x add/no-add)
 *   - untagged content array stays rejected
 *
 * Tag: [decimal_rules][R13]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string>
#include <vector>

using namespace qcborpp;

namespace {

const tag_requirement kMust     = tag_requirement::must_be_tag;
const tag_requirement kOptional = tag_requirement::optional_tag;
const tag_requirement kNotag    = tag_requirement::must_not_be_tag;
const tag_requirement kMustAdd  = static_cast<tag_requirement>(0x80);
const tag_requirement kOptAdd   = static_cast<tag_requirement>(0x82);
const tag_requirement kNotagAdd = static_cast<tag_requirement>(0x81);

} // namespace

TEST_CASE("R13: bignum mantissa stays a raw bignum in both modes",
          "[decimal_rules][R13]") {
    auto check_bn = [](const char* what, std::vector<uint8_t> mant,
                       bool neg, bool decimal) {
        dynamic_encoder enc;
        enc.open_map();
        enc.add_text("v");
        const_byte_span ms{mant.data(), mant.size()};
        if (decimal)
            enc.add_decimal_fraction_bignum(ms, neg, -1, true);
        else
            enc.add_bigfloat_bignum(ms, neg, -1, true);
        enc.close_map();
        const auto data = enc.finish();

        for (bool pf : {true, false}) {
            INFO(what << " force_prefetch=" << pf);
            decoder dec(data);
            dec.set_force_prefetch(pf);
            bool ok = false;
            {
                auto m = dec.map();
                auto p = m["v"];
                try {
                    exp_and_mantissa em = decimal ? p.as_decimal_fraction()
                                                  : p.as_bigfloat();
                    CHECK(em.exponent == -1);
                    CHECK(em.is_bignum());
                    if (em.is_bignum()) {
                        const auto bn = *em.as_big_num();
                        CHECK(bn.size() == mant.size());
                        if (bn.size() == mant.size()) {
                            for (size_t i = 0; i < mant.size(); ++i)
                                CHECK(bn[i] == mant[i]);
                            ok = true;
                        }
                    }
                } catch (const error& e) {
                    INFO("threw " << (int)e.code());
                }
            }
            CHECK(ok);
            CHECK_FALSE(dec.error_state());
            CHECK_FALSE(dec.finish());
        }
    };

    const std::vector<uint8_t> one = {0x05};
    const std::vector<uint8_t> nine = {1, 2, 3, 4, 5, 6, 7, 8, 9};

    // Tag 4 (decimal fraction)
    check_bn("tag4 bignum 1B positive", one, false, true);
    check_bn("tag4 bignum 1B negative", one, true, true);
    check_bn("tag4 bignum 9B positive", nine, false, true);

    // Tag 5 (bigfloat)
    check_bn("tag5 bignum 1B positive", one, false, false);
    check_bn("tag5 bignum 1B negative", one, true, false);
    check_bn("tag5 bignum 9B positive", nine, false, false);
}

TEST_CASE("R13: tag requirement combinations agree in both modes",
          "[decimal_rules][R13]") {
    struct cell {
        tag_requirement req;
        bool accept;
    };
    const cell cells[] = {
        {kMust, true}, {kOptional, true},
        {kMustAdd, true}, {kOptAdd, true},
        {kNotag, false}, {kNotagAdd, false},
    };

    auto run = [&](const char* what, bool decimal, bool extra_tag,
                   auto&& build_value) {
        dynamic_encoder enc;
        enc.open_map();
        enc.add_text("v");
        build_value(enc);
        enc.close_map();
        const auto data = enc.finish();

        for (bool pf : {true, false}) {
            for (const auto& c : cells) {
                // An extra outer tag (999) is only accepted when
                // allow_additional is set; must_not_be_tag still rejects a
                // tagged value even with allow_additional.
                const bool accept = extra_tag
                    ? (c.req == kMustAdd || c.req == kOptAdd)
                    : c.accept;
                INFO(what << " force_prefetch=" << pf
                          << " req=" << (int)static_cast<uint8_t>(c.req));
                decoder dec(data);
                dec.set_force_prefetch(pf);
                {
                    auto m = dec.map();
                    auto p = m["v"];
                    bool threw = false;
                    exp_and_mantissa em{0, 0};
                    try {
                        em = decimal ? p.as_decimal_fraction(c.req)
                                     : p.as_bigfloat(c.req);
                    } catch (const error& e) {
                        threw = true;
                        if (!accept)
                            CHECK(e.code() == errc::unexpected_type);
                    }
                    if (accept) {
                        REQUIRE_FALSE(threw);
                        CHECK(em.exponent == -1);
                        CHECK_FALSE(em.is_bignum());
                        CHECK(*em.as_integer() == 5);
                    } else {
                        CHECK(threw);
                    }
                    CHECK_FALSE(dec.error_state());
                }
                CHECK_FALSE(dec.finish());
            }
        }
    };

    run("tag4 int mantissa", true, false, [](dynamic_encoder& e) {
        e.add_decimal_fraction(5, -1, true);
    });
    run("tag5 int mantissa", false, false, [](dynamic_encoder& e) {
        e.add_bigfloat(5, -1, true);
    });
    run("tag4 int mantissa + extra 999", true, true, [](dynamic_encoder& e) {
        e.add_tag(999);
        e.add_decimal_fraction(5, -1, true);
    });
    run("tag5 int mantissa + extra 999", false, true, [](dynamic_encoder& e) {
        e.add_tag(999);
        e.add_bigfloat(5, -1, true);
    });
}

TEST_CASE("R13: untagged content array stays rejected in both modes",
          "[decimal_rules][R13]") {
    auto run = [](bool decimal) {
        dynamic_encoder enc;
        enc.open_map();
        enc.add_text("v");
        if (decimal)
            enc.add_decimal_fraction(314159, -5, false);
        else
            enc.add_bigfloat(13107, -13, false);
        enc.close_map();
        const auto data = enc.finish();

        for (bool pf : {true, false}) {
            for (tag_requirement r : {kMust, kOptional, kNotag, kMustAdd,
                                      kOptAdd, kNotagAdd}) {
                INFO((decimal ? "tag4 " : "tag5 ")
                     << "force_prefetch=" << pf
                     << " req=" << (int)static_cast<uint8_t>(r));
                decoder dec(data);
                dec.set_force_prefetch(pf);
                {
                    auto m = dec.map();
                    bool threw = false;
                    try {
                        (void)(decimal
                                   ? m["v"].as_decimal_fraction(r)
                                   : m["v"].as_bigfloat(r));
                    } catch (const error&) {
                        threw = true;
                    }
                    CHECK(threw);
                }
                CHECK_FALSE(dec.finish());
            }
        }
    };
    run(true);
    run(false);
}
