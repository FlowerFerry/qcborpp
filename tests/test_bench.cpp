/*
 * tests/test_bench.cpp
 *
 * Performance benchmarks: qcborpp vs raw QCBOR C.
 *
 * Uses manual timing (std::chrono) — no external benchmark framework
 * dependency.  Each scenario runs N iterations and reports average
 * microseconds per operation.
 *
 * Scenarios:
 *   encode_flat_map   — 100 KV pairs, mixed types
 *   encode_array_1k   — 1000 int64 values
 *   encode_nested     — map→array→map, 3 levels
 *   encode_strings    — 200 short text strings
 *   decode_flat_map   — 100 KV pairs from CBOR bytes
 *   decode_array_1k   — 1000 int64 from CBOR bytes
 *   decode_nested     — 3-level nested structure
 *   roundtrip_map     — encode+decode 100 KV pairs
 *   roundtrip_array   — encode+decode 1000 int64
 *
 * Each scenario compares:
 *   - Raw QCBOR C API        (baseline)
 *   - qcborpp::encoder        (static buffer)
 *   - qcborpp::dynamic_encoder (deferred encoding)
 *   - qcborpp encoder + map_builder (when applicable)
 */

#include <qcborpp/qcborpp.hpp>
#include "qcbor/qcbor_encode.h"
#include "qcbor/qcbor_decode.h"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <cstring>
#include <cstdio>
#include <cmath>

using namespace qcborpp;

// ══════════════════════════════════════════════════════════════════════════
// Timing helper
// ══════════════════════════════════════════════════════════════════════════

using Clock = std::chrono::steady_clock;

struct bench_result {
    const char* name;
    double      us_per_op;
    size_t      iterations;
};

inline bench_result measure(const char* name, size_t iters,
                            const std::function<void()>& fn) {
    auto start = Clock::now();
    for (size_t i = 0; i < iters; ++i) fn();
    auto end = Clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    return {name, double(ns) / 1000.0 / double(iters), iters};
}

// ══════════════════════════════════════════════════════════════════════════
// Correctness helpers
// ══════════════════════════════════════════════════════════════════════════

// Raw QCBOR two-pass encode into an owned byte vector.
static std::vector<uint8_t> raw_encode_bytes(
    const std::function<void(QCBOREncodeContext*)>& populate) {
    QCBOREncodeContext ctx;
    QCBOREncode_Init(&ctx, UsefulBuf{nullptr, SIZE_MAX});
    populate(&ctx);
    size_t needed = 0;
    QCBORError err = QCBOREncode_FinishGetSize(&ctx, &needed);
    if (err != QCBOR_SUCCESS)
        throw error(static_cast<errc>(err));

    std::vector<uint8_t> bytes(needed);
    QCBOREncode_Init(&ctx, UsefulBuf{bytes.data(), bytes.size()});
    populate(&ctx);
    UsefulBufC out{};
    err = QCBOREncode_Finish(&ctx, &out);
    if (err != QCBOR_SUCCESS)
        throw error(static_cast<errc>(err));
    bytes.resize(out.len);
    return bytes;
}

// qcborpp static-buffer encode into an owned byte vector.
static std::vector<uint8_t> static_encode_bytes(
    const std::function<void(encoder&)>& populate) {
    uint8_t buf[131072];
    encoder enc(byte_span{buf, sizeof(buf)});
    populate(enc);
    const auto data = enc.finish();
    return std::vector<uint8_t>(data.data(), data.data() + data.size());
}

// qcborpp dynamic_encoder encode into an owned byte vector.
static std::vector<uint8_t> dynamic_encode_bytes(
    const std::function<void(dynamic_encoder&)>& populate) {
    dynamic_encoder enc;
    populate(enc);
    const auto data = enc.finish();
    return std::vector<uint8_t>(data.data(), data.data() + data.size());
}

static void check_flat_map_bytes(const std::vector<uint8_t>& bytes) {
    decoder dec(const_byte_span{bytes.data(), bytes.size()});
    {
        auto m = dec.map();
        CHECK(m.size() == 100);
        for (int i = 0; i < 50; ++i) {
            const std::string ik = "int_key_" + std::to_string(i);
            const std::string sk = "str_key_" + std::to_string(i);
            INFO("flat map entry " << i);
            CHECK(m[ik].as_int64() == static_cast<int64_t>(i) * 100);
            CHECK(m[sk].as_string() ==
                  "a moderately sized string value for benchmarking");
        }
    }
    CHECK_FALSE(dec.finish());
}

// Validate the 100-entry map using raw QCBOR normal-mode traversal (labels
// arrive with their values) and return the int_key_i checksum.
static int64_t check_flat_map_raw(const std::vector<uint8_t>& bytes) {
    QCBORDecodeContext ctx;
    QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                     QCBOR_DECODE_MODE_NORMAL);
    QCBORDecode_EnterMap(&ctx, nullptr);
    int64_t sum = 0;
    for (int i = 0; i < 50; ++i) {
        QCBORItem int_entry;
        QCBORError err = QCBORDecode_GetNext(&ctx, &int_entry);
        REQUIRE(err == QCBOR_SUCCESS);
        const std::string ik = "int_key_" + std::to_string(i);
        REQUIRE(int_entry.uLabelType == QCBOR_TYPE_TEXT_STRING);
        CHECK(int_entry.label.string.len == ik.size());
        CHECK(std::memcmp(int_entry.label.string.ptr, ik.data(), ik.size()) == 0);
        REQUIRE(int_entry.uDataType == QCBOR_TYPE_INT64);
        CHECK(int_entry.val.int64 == static_cast<int64_t>(i) * 100);
        sum += int_entry.val.int64;

        QCBORItem str_entry;
        err = QCBORDecode_GetNext(&ctx, &str_entry);
        REQUIRE(err == QCBOR_SUCCESS);
        const std::string sk = "str_key_" + std::to_string(i);
        REQUIRE(str_entry.uLabelType == QCBOR_TYPE_TEXT_STRING);
        CHECK(str_entry.label.string.len == sk.size());
        CHECK(std::memcmp(str_entry.label.string.ptr, sk.data(), sk.size()) == 0);
        REQUIRE(str_entry.uDataType == QCBOR_TYPE_TEXT_STRING);
    }
    QCBORDecode_ExitMap(&ctx);
    CHECK(QCBORDecode_Finish(&ctx) == QCBOR_SUCCESS);
    return sum;
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode a flat map with 100 KV pairs (mixed types)
// ══════════════════════════════════════════════════════════════════════════

static void qcbor_c_encode_flat_map(QCBOREncodeContext* ctx) {
    QCBOREncode_OpenMap(ctx);
    for (int i = 0; i < 50; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "int_key_%d", i);
        QCBOREncode_AddSZString(ctx, key);
        QCBOREncode_AddInt64(ctx, i * 100);

        snprintf(key, sizeof(key), "str_key_%d", i);
        QCBOREncode_AddSZString(ctx, key);
        QCBOREncode_AddSZString(ctx, "a moderately sized string value for benchmarking");
    }
    QCBOREncode_CloseMap(ctx);
}

template<typename Enc>
static void bench_encode_flat_map(Enc& enc) {
    auto m = enc.map();
    for (int i = 0; i < 50; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "int_key_%d", i);
        m[key] = i * 100;
        snprintf(key, sizeof(key), "str_key_%d", i);
        m[key] = "a moderately sized string value for benchmarking";
    }
}

TEST_CASE("bench: encode flat map 100 KV", "[bench][encode]") {
    constexpr size_t ITERS = 200;

    // ── Raw QCBOR C ──
    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[16384];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        qcbor_c_encode_flat_map(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    // ── qcborpp static encoder ──
    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        bench_encode_flat_map(enc);
        enc.finish();
    });

    // ── qcborpp dynamic_encoder ──
    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        bench_encode_flat_map(enc);
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op (" << r1.iterations << " iters)");
    WARN(r2.name << " : " << r2.us_per_op << " us/op (" << r2.iterations << " iters)");
    WARN(r3.name << " : " << r3.us_per_op << " us/op (" << r3.iterations << " iters)");

    // Correctness preflight: every encoder must emit the same flat map bytes.
    {
        const auto raw = raw_encode_bytes(qcbor_c_encode_flat_map);
        const auto st = static_encode_bytes([](encoder& enc) {
            bench_encode_flat_map(enc);
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            bench_encode_flat_map(enc);
        });
        CHECK(st == raw);
        CHECK(dyn == raw);
        check_flat_map_bytes(raw);
        CHECK(check_flat_map_raw(raw) == 122500);
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode a flat array of 1000 int64 values
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: encode array 1000 int64", "[bench][encode]") {
    constexpr size_t ITERS = 500;

    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[16384];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 1000; ++i)
            QCBOREncode_AddInt64(&ctx, i * 7);
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 1000; ++i)
            enc.add_int64(i * 7);
        enc.close_array();
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 1000; ++i)
            enc.add_int64(i * 7);
        enc.close_array();
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: all encoders emit the same array bytes.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 1000; ++i)
                QCBOREncode_AddInt64(ctx, i * 7);
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 1000; ++i)
                enc.add_int64(i * 7);
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 1000; ++i)
                enc.add_int64(i * 7);
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 1000);
            int i = 0;
            while (!a.done()) {
                CHECK(int64_t(a.next()) == static_cast<int64_t>(i) * 7);
                ++i;
            }
            CHECK(i == 1000);
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode nested map→array→map (3 levels, 50 items total)
// ══════════════════════════════════════════════════════════════════════════

static void qcbor_c_encode_nested(QCBOREncodeContext* ctx) {
    QCBOREncode_OpenMap(ctx);                       // L0
    for (int i = 0; i < 5; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "g%d", i);
        QCBOREncode_AddSZString(ctx, key);
        QCBOREncode_OpenArray(ctx);                 // L1
        for (int j = 0; j < 5; ++j) {
            QCBOREncode_OpenMap(ctx);               // L2
            QCBOREncode_AddSZString(ctx, "x");
            QCBOREncode_AddInt64(ctx, j);
            QCBOREncode_AddSZString(ctx, "y");
            QCBOREncode_AddInt64(ctx, i);
            QCBOREncode_CloseMap(ctx);              // L2
        }
        QCBOREncode_CloseArray(ctx);                // L1
    }
    QCBOREncode_CloseMap(ctx);                      // L0
}

template<typename Enc>
static void bench_encode_nested(Enc& enc) {
    auto m = enc.map();
    for (int i = 0; i < 5; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "g%d", i);
        auto a = m[key].array();
        for (int j = 0; j < 5; ++j) {
            auto inner = a.add_map();
            inner["x"] = j;
            inner["y"] = i;
        }
    }
}

TEST_CASE("bench: encode nested 3-level", "[bench][encode]") {
    constexpr size_t ITERS = 500;

    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[8192];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        qcbor_c_encode_nested(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[8192];
        encoder enc(byte_span{buf, sizeof(buf)});
        bench_encode_nested(enc);
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        bench_encode_nested(enc);
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: verify the actual 3-level nested structure.
    {
        const auto raw = raw_encode_bytes(qcbor_c_encode_nested);
        const auto st = static_encode_bytes([](encoder& enc) {
            bench_encode_nested(enc);
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            bench_encode_nested(enc);
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        int64_t sum = 0;
        {
            auto m = dec.map();
            CHECK(m.size() == 5);
            for (int i = 0; i < 5; ++i) {
                const std::string key = "g" + std::to_string(i);
                auto a = m[key].as_array();
                CHECK(a.size() == 5);
                for (int j = 0; j < 5; ++j) {
                    auto inner = a.next().as_map();
                    const int64_t x = int64_t(inner["x"]);
                    const int64_t y = int64_t(inner["y"]);
                    INFO("nested i=" << i << " j=" << j);
                    CHECK(x == j);
                    CHECK(y == i);
                    sum += x + y;
                }
            }
        }
        CHECK(sum == 100);
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode 200 short text strings
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: encode 200 short strings", "[bench][encode]") {
    constexpr size_t ITERS = 300;

    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[8192];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 200; ++i)
            QCBOREncode_AddSZString(&ctx, "benchmark_string_42");
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[8192];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 200; ++i)
            enc.add_text("benchmark_string_42");
        enc.close_array();
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 200; ++i)
            enc.add_text("benchmark_string_42");
        enc.close_array();
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: all encoders emit the same 200-string array.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 200; ++i)
                QCBOREncode_AddSZString(ctx, "benchmark_string_42");
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 200; ++i)
                enc.add_text("benchmark_string_42");
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 200; ++i)
                enc.add_text("benchmark_string_42");
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 200);
            int i = 0;
            while (!a.done()) {
                CHECK(a.next().as_string() == "benchmark_string_42");
                ++i;
            }
            CHECK(i == 200);
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: decode a flat map with 100 KV pairs
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: decode flat map 100 KV", "[bench][decode]") {
    // Produce CBOR bytes once
    const auto bytes = raw_encode_bytes(qcbor_c_encode_flat_map);

    // Stable key storage and batch specs (label_str must outlive the call).
    std::vector<std::string> keys;
    keys.reserve(50);
    for (int i = 0; i < 50; ++i)
        keys.push_back("int_key_" + std::to_string(i));

    std::vector<decoder::item_spec> specs;
    specs.reserve(50);
    for (int i = 0; i < 50; ++i) {
        decoder::item_spec s;
        s.label_str = keys[static_cast<size_t>(i)].c_str();
        s.type = cbor_type::int64;
        specs.push_back(s);
    }

    constexpr size_t ITERS = 200;

    // ── Raw QCBOR C decode ──
    auto r1 = measure("QCBOR C raw", ITERS, [&]() {
        QCBORDecodeContext ctx;
        QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterMap(&ctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 50; ++i) {
            QCBORItem int_entry;
            QCBORDecode_GetNext(&ctx, &int_entry); // int_key_i -> int value
            sum += int_entry.val.int64;
            QCBORItem str_entry;
            QCBORDecode_GetNext(&ctx, &str_entry); // str_key_i -> text value
        }
        QCBORDecode_ExitMap(&ctx);
        if (QCBORDecode_Finish(&ctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    // ── qcborpp lazy lookup (explicitly disable auto-prefetch) ──
    auto r2 = measure("qcborpp lazy []", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(false);
        int64_t sum = 0;
        {
            auto m = dec.map();
            for (int i = 0; i < 50; ++i)
                sum += int64_t(m[std::string_view{keys[static_cast<size_t>(i)]}]);
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");

    // ── qcborpp get_items() batch (no prefetch overhead) ──
    auto r3 = measure("qcborpp get_items", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(false);
        std::vector<decoded_item> out;
        {
            auto m = dec.map();
            if (m.get_items(specs, out)) std::abort();
        }
        int64_t sum = 0;
        for (auto& item : out) sum += item.value.int64_val;
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    // ── qcborpp explicit prefetch + cached operator[] ──
    auto r4 = measure("qcborpp prefetch+[]", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(false);
        int64_t sum = 0;
        {
            auto m = dec.map();
            m.prefetch();
            for (int i = 0; i < 50; ++i)
                sum += int64_t(m[std::string_view{keys[static_cast<size_t>(i)]}]);
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r3.name << " : " << r3.us_per_op << " us/op");
    WARN(r4.name << " : " << r4.us_per_op << " us/op");

    // Correctness preflight: verify the actual input and every lookup path.
    {
        CHECK(check_flat_map_raw(bytes) == 122500);
        check_flat_map_bytes(bytes);

        // Lazy operator[]
        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(false);
            int64_t sum = 0;
            {
                auto m = dec.map();
                CHECK(m.size() == 100);
                for (int i = 0; i < 50; ++i) {
                    const int64_t got = m[std::string_view{
                        keys[static_cast<size_t>(i)]}].as_int64();
                    CHECK(got == static_cast<int64_t>(i) * 100);
                    sum += got;
                }
            }
            CHECK(sum == 122500);
            CHECK_FALSE(dec.finish());
        }

        // get_items()
        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(false);
            std::vector<decoded_item> out;
            std::error_code ec;
            {
                auto m = dec.map();
                ec = m.get_items(specs, out);
            }
            CHECK_FALSE(ec);
            REQUIRE(out.size() == 50);
            int64_t sum = 0;
            for (int i = 0; i < 50; ++i) {
                CHECK(out[static_cast<size_t>(i)].type == cbor_type::int64);
                CHECK(out[static_cast<size_t>(i)].value.int64_val ==
                      static_cast<int64_t>(i) * 100);
                sum += out[static_cast<size_t>(i)].value.int64_val;
            }
            CHECK(sum == 122500);
            CHECK_FALSE(dec.finish());
        }

        // Explicit prefetch + cached operator[]
        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(false);
            int64_t sum = 0;
            {
                auto m = dec.map();
                m.prefetch();
                CHECK(m.size() == 100);
                for (int i = 0; i < 50; ++i) {
                    const int64_t got = m[std::string_view{
                        keys[static_cast<size_t>(i)]}].as_int64();
                    CHECK(got == static_cast<int64_t>(i) * 100);
                    sum += got;
                }
            }
            CHECK(sum == 122500);
            CHECK_FALSE(dec.finish());
        }
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: decode an array of 1000 int64 values
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: decode array 1000 int64", "[bench][decode]") {
    const auto bytes = raw_encode_bytes([](QCBOREncodeContext* ctx) {
        QCBOREncode_OpenArray(ctx);
        for (int i = 0; i < 1000; ++i)
            QCBOREncode_AddInt64(ctx, i * 3);
        QCBOREncode_CloseArray(ctx);
    });

    constexpr size_t ITERS = 500;

    auto r1 = measure("QCBOR C raw", ITERS, [&]() {
        QCBORDecodeContext ctx;
        QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterArray(&ctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 1000; ++i) {
            QCBORItem item;
            QCBORDecode_GetNext(&ctx, &item);
            sum += item.val.int64;
        }
        QCBORDecode_ExitArray(&ctx);
        if (QCBORDecode_Finish(&ctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r2 = measure("qcborpp decoder", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        int64_t sum = 0;
        {
            auto a = dec.array();
            for (int i = 0; i < 1000; ++i)
                sum += int64_t(a.next());
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");

    // Correctness preflight: verify all 1000 values on both APIs.
    {
        int64_t raw_sum = 0;
        {
            QCBORDecodeContext ctx;
            QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                             QCBOR_DECODE_MODE_NORMAL);
            QCBORDecode_EnterArray(&ctx, nullptr);
            for (int i = 0; i < 1000; ++i) {
                QCBORItem item;
                REQUIRE(QCBORDecode_GetNext(&ctx, &item) == QCBOR_SUCCESS);
                REQUIRE(item.uDataType == QCBOR_TYPE_INT64);
                CHECK(item.val.int64 == static_cast<int64_t>(i) * 3);
                raw_sum += item.val.int64;
            }
            QCBORDecode_ExitArray(&ctx);
            CHECK(QCBORDecode_Finish(&ctx) == QCBOR_SUCCESS);
        }
        CHECK(raw_sum == 1498500);

        int64_t pp_sum = 0;
        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            {
                auto a = dec.array();
                CHECK(a.size() == 1000);
                for (int i = 0; i < 1000; ++i) {
                    const int64_t v = int64_t(a.next());
                    CHECK(v == static_cast<int64_t>(i) * 3);
                    pp_sum += v;
                }
            }
            CHECK(pp_sum == raw_sum);
            CHECK_FALSE(dec.finish());
        }
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: roundtrip (encode + decode) — 100 KV map
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: roundtrip flat map 100 KV", "[bench][roundtrip]") {
    constexpr size_t ITERS = 100;

    std::vector<std::string> keys;
    keys.reserve(50);
    for (int i = 0; i < 50; ++i)
        keys.push_back("int_key_" + std::to_string(i));

    auto r1 = measure("QCBOR C encode+decode", ITERS, []() {
        // encode
        QCBOREncodeContext ectx;
        QCBOREncode_Init(&ectx, UsefulBuf{nullptr, SIZE_MAX});
        qcbor_c_encode_flat_map(&ectx);
        size_t needed;
        if (QCBOREncode_FinishGetSize(&ectx, &needed) != QCBOR_SUCCESS)
            std::abort();
        std::vector<uint8_t> buf(needed);
        QCBOREncode_Init(&ectx, UsefulBuf{buf.data(), buf.size()});
        qcbor_c_encode_flat_map(&ectx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ectx, &out) != QCBOR_SUCCESS)
            std::abort();

        // decode
        QCBORDecodeContext dctx;
        QCBORDecode_Init(&dctx, UsefulBufC{buf.data(), buf.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterMap(&dctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 50; ++i) {
            QCBORItem int_entry;
            QCBORDecode_GetNext(&dctx, &int_entry);
            sum += int_entry.val.int64;
            QCBORItem str_entry;
            QCBORDecode_GetNext(&dctx, &str_entry);
        }
        QCBORDecode_ExitMap(&dctx);
        if (QCBORDecode_Finish(&dctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r2 = measure("qcborpp static encode+decode", ITERS, [&]() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        bench_encode_flat_map(enc);
        auto data = enc.finish();

        decoder dec(data);
        dec.set_force_prefetch(true);
        int64_t sum = 0;
        {
            auto m = dec.map();
            for (int i = 0; i < 50; ++i)
                sum += int64_t(m[std::string_view{keys[static_cast<size_t>(i)]}]);
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r3 = measure("qcborpp dynamic encode+decode", ITERS, [&]() {
        dynamic_encoder enc;
        bench_encode_flat_map(enc);
        auto data = enc.finish();

        decoder dec(data);
        dec.set_force_prefetch(true);
        int64_t sum = 0;
        {
            auto m = dec.map();
            for (int i = 0; i < 50; ++i)
                sum += int64_t(m[std::string_view{keys[static_cast<size_t>(i)]}]);
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: encoders agree and the roundtrip decodes to the
    // exact 100-entry map (same checksum through raw and qcborpp decoders).
    {
        const auto raw = raw_encode_bytes(qcbor_c_encode_flat_map);
        const auto st = static_encode_bytes([](encoder& enc) {
            bench_encode_flat_map(enc);
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            bench_encode_flat_map(enc);
        });
        CHECK(st == raw);
        CHECK(dyn == raw);
        CHECK(check_flat_map_raw(raw) == 122500);
        check_flat_map_bytes(raw);
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: roundtrip array 1000 int64
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: roundtrip array 1000 int64", "[bench][roundtrip]") {
    constexpr size_t ITERS = 300;

    auto r1 = measure("QCBOR C encode+decode", ITERS, []() {
        QCBOREncodeContext ectx;
        QCBOREncode_Init(&ectx, UsefulBuf{nullptr, SIZE_MAX});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 1000; ++i)
            QCBOREncode_AddInt64(&ectx, i * 3);
        QCBOREncode_CloseArray(&ectx);
        size_t needed;
        if (QCBOREncode_FinishGetSize(&ectx, &needed) != QCBOR_SUCCESS)
            std::abort();
        std::vector<uint8_t> buf(needed);
        QCBOREncode_Init(&ectx, UsefulBuf{buf.data(), buf.size()});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 1000; ++i)
            QCBOREncode_AddInt64(&ectx, i * 3);
        QCBOREncode_CloseArray(&ectx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ectx, &out) != QCBOR_SUCCESS)
            std::abort();
        buf.resize(out.len);

        QCBORDecodeContext dctx;
        QCBORDecode_Init(&dctx, UsefulBufC{buf.data(), buf.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterArray(&dctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 1000; ++i) {
            QCBORItem item;
            QCBORDecode_GetNext(&dctx, &item);
            sum += item.val.int64;
        }
        QCBORDecode_ExitArray(&dctx);
        if (QCBORDecode_Finish(&dctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r2 = measure("qcborpp static encode+decode", ITERS, []() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 1000; ++i)
            enc.add_int64(i * 3);
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        int64_t sum = 0;
        {
            auto a = dec.array();
            for (int i = 0; i < 1000; ++i)
                sum += int64_t(a.next());
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r3 = measure("qcborpp dynamic encode+decode", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 1000; ++i)
            enc.add_int64(i * 3);
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        int64_t sum = 0;
        {
            auto a = dec.array();
            for (int i = 0; i < 1000; ++i)
                sum += int64_t(a.next());
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: encoders agree on the actual 1000-value array.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 1000; ++i)
                QCBOREncode_AddInt64(ctx, i * 3);
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 1000; ++i)
                enc.add_int64(i * 3);
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 1000; ++i)
                enc.add_int64(i * 3);
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        int64_t sum = 0;
        {
            auto a = dec.array();
            CHECK(a.size() == 1000);
            for (int i = 0; i < 1000; ++i) {
                const int64_t v = int64_t(a.next());
                CHECK(v == static_cast<int64_t>(i) * 3);
                sum += v;
            }
        }
        CHECK(sum == 1498500);
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode 100 float values (preferred — slow path)
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: encode 100 floats", "[bench][encode]") {
    constexpr size_t ITERS = 500;

    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[4096];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 100; ++i)
            QCBOREncode_AddFloat(&ctx, static_cast<float>(i) * 1.1f);
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[4096];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_float(static_cast<float>(i) * 1.1f);
        enc.close_array();
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_float(static_cast<float>(i) * 1.1f);
        enc.close_array();
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: all encoders emit the same 100-float array.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 100; ++i)
                QCBOREncode_AddFloat(ctx, static_cast<float>(i) * 1.1f);
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_float(static_cast<float>(i) * 1.1f);
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_float(static_cast<float>(i) * 1.1f);
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 100);
            for (int i = 0; i < 100; ++i) {
                const double expected =
                    static_cast<double>(static_cast<float>(i) * 1.1f);
                const double got = double(a.next());
                CHECK(std::fabs(got - expected) <=
                      1e-7 * std::max(1.0, std::fabs(expected)));
            }
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode 100 doubles no-preferred (fast-path, fixed 9 bytes)
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: encode 100 doubles no-preferred", "[bench][encode]") {
    constexpr size_t ITERS = 500;

    auto r1 = measure("QCBOR C raw", ITERS, []() {
        uint8_t buf[4096];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 100; ++i)
            QCBOREncode_AddDoubleNoPreferred(&ctx, static_cast<double>(i) * 1.5);
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, []() {
        uint8_t buf[4096];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_double_no_preferred(static_cast<double>(i) * 1.5);
        enc.close_array();
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_double_no_preferred(static_cast<double>(i) * 1.5);
        enc.close_array();
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: all encoders emit the same 100-double array.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 100; ++i)
                QCBOREncode_AddDoubleNoPreferred(
                    ctx, static_cast<double>(i) * 1.5);
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_double_no_preferred(static_cast<double>(i) * 1.5);
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_double_no_preferred(static_cast<double>(i) * 1.5);
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 100);
            for (int i = 0; i < 100; ++i) {
                INFO("double index " << i);
                CHECK(double(a.next()) == static_cast<double>(i) * 1.5);
            }
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: encode 1 KiB byte string x50
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: encode 1KB bytes x50", "[bench][encode]") {
    constexpr size_t ITERS = 500;
    static const std::vector<uint8_t> kPayload(1024, 0xAB);

    auto r1 = measure("QCBOR C raw", ITERS, [&]() {
        uint8_t buf[65536];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 50; ++i)
            QCBOREncode_AddBytes(&ctx, UsefulBufC{kPayload.data(), kPayload.size()});
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r2 = measure("qcborpp static", ITERS, [&]() {
        uint8_t buf[65536];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 50; ++i)
            enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
        enc.close_array();
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic", ITERS, [&]() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 50; ++i)
            enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
        enc.close_array();
        enc.finish();
    });

    auto r4 = measure("qcborpp dynamic ref", ITERS, [&]() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 50; ++i)
            enc.add_bytes_ref(const_byte_span{kPayload.data(), kPayload.size()});
        enc.close_array();
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");
    WARN(r4.name << " : " << r4.us_per_op << " us/op");

    // Correctness preflight: all four encoders emit identical 1KB x50 bytes.
    {
        const auto raw = raw_encode_bytes([&](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 50; ++i)
                QCBOREncode_AddBytes(
                    ctx, UsefulBufC{kPayload.data(), kPayload.size()});
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([&](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 50; ++i)
                enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([&](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 50; ++i)
                enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
            enc.close_array();
        });
        const auto dyn_ref = dynamic_encode_bytes([&](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 50; ++i)
                enc.add_bytes_ref(
                    const_byte_span{kPayload.data(), kPayload.size()});
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);
        CHECK(dyn_ref == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 50);
            int i = 0;
            while (!a.done()) {
                const auto sp = static_cast<const_byte_span>(a.next());
                CHECK(sp.size() == kPayload.size());
                CHECK(std::memcmp(sp.data(), kPayload.data(),
                                  kPayload.size()) == 0);
                ++i;
            }
            CHECK(i == 50);
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: text_ref zero-copy vs add_text copy
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: text_ref vs add_text", "[bench][encode]") {
    constexpr size_t ITERS = 1000;
    std::string long_str(256, 'x');

    auto r0 = measure("QCBOR C raw", ITERS, [&]() {
        uint8_t buf[65536];
        QCBOREncodeContext ctx;
        QCBOREncode_Init(&ctx, UsefulBuf{buf, sizeof(buf)});
        QCBOREncode_OpenArray(&ctx);
        for (int i = 0; i < 200; ++i)
            QCBOREncode_AddSZString(&ctx, long_str.c_str());
        QCBOREncode_CloseArray(&ctx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ctx, &out) != QCBOR_SUCCESS)
            std::abort();
    });

    auto r1 = measure("dynamic add_text (copy)", ITERS, [&]() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 200; ++i)
            enc.add_text(long_str);
        enc.close_array();
        enc.finish();
    });

    auto r2 = measure("dynamic add_text_ref (ref)", ITERS, [&]() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 200; ++i)
            enc.add_text_ref(long_str);
        enc.close_array();
        enc.finish();
    });

    WARN(r0.name << " : " << r0.us_per_op << " us/op");
    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");

    // Correctness preflight: all three encoders emit the same 256-byte x200
    // text array.
    {
        const auto raw = raw_encode_bytes([&](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 200; ++i)
                QCBOREncode_AddSZString(ctx, long_str.c_str());
            QCBOREncode_CloseArray(ctx);
        });
        const auto copied = dynamic_encode_bytes([&](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 200; ++i)
                enc.add_text(long_str);
            enc.close_array();
        });
        const auto ref = dynamic_encode_bytes([&](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 200; ++i)
                enc.add_text_ref(long_str);
            enc.close_array();
        });
        CHECK(copied == raw);
        CHECK(ref == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 200);
            int i = 0;
            while (!a.done()) {
                CHECK(a.next().as_string() == long_str);
                ++i;
            }
            CHECK(i == 200);
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: decode nested 3-level structure
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: decode nested 3-level", "[bench][decode]") {
    const auto bytes = raw_encode_bytes(qcbor_c_encode_nested);

    std::vector<std::string> group_keys;
    group_keys.reserve(5);
    for (int i = 0; i < 5; ++i)
        group_keys.push_back("g" + std::to_string(i));

    constexpr size_t ITERS = 1000;

    auto r1 = measure("QCBOR C raw", ITERS, [&]() {
        QCBORDecodeContext ctx;
        QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterMap(&ctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 5; ++i) {
            QCBORDecode_EnterArray(&ctx, nullptr);
            for (int j = 0; j < 5; ++j) {
                QCBORDecode_EnterMap(&ctx, nullptr);
                QCBORItem item;
                QCBORDecode_GetNext(&ctx, &item); // x -> j
                sum += item.val.int64;
                QCBORDecode_GetNext(&ctx, &item); // y -> i
                sum += item.val.int64;
                QCBORDecode_ExitMap(&ctx);
            }
            QCBORDecode_ExitArray(&ctx);
        }
        QCBORDecode_ExitMap(&ctx);
        if (QCBORDecode_Finish(&ctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r2 = measure("qcborpp decoder", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(false);
        int64_t sum = 0;
        {
            auto m = dec.map();
            for (int i = 0; i < 5; ++i) {
                auto a = m[std::string_view{
                    group_keys[static_cast<size_t>(i)]}].as_array();
                while (!a.done()) {
                    auto item = a.next();
                    auto inner = item.as_map();
                    sum += int64_t(inner["x"]);
                    sum += int64_t(inner["y"]);
                }
            }
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");

    // Correctness preflight: verify the actual nested input with both decoders.
    {
        int64_t raw_sum = 0;
        {
            QCBORDecodeContext ctx;
            QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                             QCBOR_DECODE_MODE_NORMAL);
            QCBORDecode_EnterMap(&ctx, nullptr);
            for (int i = 0; i < 5; ++i) {
                QCBORDecode_EnterArray(&ctx, nullptr);
                for (int j = 0; j < 5; ++j) {
                    QCBORDecode_EnterMap(&ctx, nullptr);
                    QCBORItem x_entry;
                    QCBORItem y_entry;
                    REQUIRE(QCBORDecode_GetNext(&ctx, &x_entry) == QCBOR_SUCCESS);
                    REQUIRE(QCBORDecode_GetNext(&ctx, &y_entry) == QCBOR_SUCCESS);
                    REQUIRE(x_entry.uDataType == QCBOR_TYPE_INT64);
                    REQUIRE(y_entry.uDataType == QCBOR_TYPE_INT64);
                    CHECK(x_entry.val.int64 == j);
                    CHECK(y_entry.val.int64 == i);
                    raw_sum += x_entry.val.int64 + y_entry.val.int64;
                    QCBORDecode_ExitMap(&ctx);
                }
                QCBORDecode_ExitArray(&ctx);
            }
            QCBORDecode_ExitMap(&ctx);
            CHECK(QCBORDecode_Finish(&ctx) == QCBOR_SUCCESS);
        }
        CHECK(raw_sum == 100);

        int64_t pp_sum = 0;
        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(false);
            {
                auto m = dec.map();
                CHECK(m.size() == 5);
                for (int i = 0; i < 5; ++i) {
                    auto a = m[std::string_view{
                        group_keys[static_cast<size_t>(i)]}].as_array();
                    CHECK(a.size() == 5);
                    for (int j = 0; j < 5; ++j) {
                        auto inner = a.next().as_map();
                        const int64_t x = int64_t(inner["x"]);
                        const int64_t y = int64_t(inner["y"]);
                        CHECK(x == j);
                        CHECK(y == i);
                        pp_sum += x + y;
                    }
                }
            }
            CHECK(pp_sum == raw_sum);
            CHECK_FALSE(dec.finish());
        }
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: decode for_each vs operator[]
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: decode for_each 50 KV", "[bench][decode]") {
    const auto bytes = raw_encode_bytes([](QCBOREncodeContext* ctx) {
        QCBOREncode_OpenMap(ctx);
        for (int i = 0; i < 50; ++i) {
            char key[16];
            snprintf(key, sizeof(key), "int_key_%d", i);
            QCBOREncode_AddSZString(ctx, key);
            QCBOREncode_AddInt64(ctx, i * 100);
        }
        QCBOREncode_CloseMap(ctx);
    });

    std::vector<std::string> keys;
    keys.reserve(50);
    for (int i = 0; i < 50; ++i)
        keys.push_back("int_key_" + std::to_string(i));

    constexpr size_t ITERS = 300;

    auto r0 = measure("QCBOR C raw", ITERS, [&]() {
        QCBORDecodeContext dctx;
        QCBORDecode_Init(&dctx, UsefulBufC{bytes.data(), bytes.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterMap(&dctx, nullptr);
        int64_t sum = 0;
        for (int i = 0; i < 50; ++i) {
            QCBORItem item;
            QCBORDecode_GetNext(&dctx, &item); // text_key_i -> int value
            sum += item.val.int64;
        }
        QCBORDecode_ExitMap(&dctx);
        if (QCBORDecode_Finish(&dctx) != QCBOR_SUCCESS)
            std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r1 = measure("qcborpp operator[]", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(true);
        int64_t sum = 0;
        {
            auto m = dec.map();
            for (int i = 0; i < 50; ++i)
                sum += int64_t(m[std::string_view{keys[static_cast<size_t>(i)]}]);
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    auto r2 = measure("qcborpp for_each", ITERS, [&]() {
        decoder dec(const_byte_span{bytes.data(), bytes.size()});
        dec.set_force_prefetch(true);
        int64_t sum = 0;
        {
            auto m = dec.map();
            m.for_each([&](std::string_view /*key*/, decoded_item val) {
                sum += val.value.int64_val;
            });
        }
        if (dec.finish()) std::abort();
        volatile int64_t v = sum; (void)v;
    });

    WARN(r0.name << " : " << r0.us_per_op << " us/op");
    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");

    // Correctness preflight: verify the actual 50 KV map on all three paths.
    {
        int64_t raw_sum = 0;
        {
            QCBORDecodeContext ctx;
            QCBORDecode_Init(&ctx, UsefulBufC{bytes.data(), bytes.size()},
                             QCBOR_DECODE_MODE_NORMAL);
            QCBORDecode_EnterMap(&ctx, nullptr);
            for (int i = 0; i < 50; ++i) {
                QCBORItem item;
                REQUIRE(QCBORDecode_GetNext(&ctx, &item) == QCBOR_SUCCESS);
                REQUIRE(item.uLabelType == QCBOR_TYPE_TEXT_STRING);
                REQUIRE(item.uDataType == QCBOR_TYPE_INT64);
                CHECK(item.val.int64 == static_cast<int64_t>(i) * 100);
                raw_sum += item.val.int64;
            }
            QCBORDecode_ExitMap(&ctx);
            CHECK(QCBORDecode_Finish(&ctx) == QCBOR_SUCCESS);
        }
        CHECK(raw_sum == 122500);

        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(true);
            int64_t sum = 0;
            {
                auto m = dec.map();
                CHECK(m.size() == 50);
                for (int i = 0; i < 50; ++i) {
                    const int64_t got = m[std::string_view{
                        keys[static_cast<size_t>(i)]}].as_int64();
                    CHECK(got == static_cast<int64_t>(i) * 100);
                    sum += got;
                }
            }
            CHECK(sum == raw_sum);
            CHECK_FALSE(dec.finish());
        }

        {
            decoder dec(const_byte_span{bytes.data(), bytes.size()});
            dec.set_force_prefetch(true);
            int64_t sum = 0;
            std::size_t visited = 0;
            {
                auto m = dec.map();
                m.for_each([&](std::string_view /*key*/, decoded_item val) {
                    sum += val.value.int64_val;
                    ++visited;
                });
            }
            CHECK(visited == 50);
            CHECK(sum == raw_sum);
            CHECK_FALSE(dec.finish());
        }
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: array_builder operator<< vs add()
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: array_builder operator<< vs add", "[bench][encode]") {
    constexpr size_t ITERS = 500;

    auto r1 = measure("qcborpp static add()", ITERS, []() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i) {
                arr.add(int64_t(i));
                arr.add(std::string_view("hello"));
                arr.add(true);
            }
        }
        enc.finish();
    });

    auto r2 = measure("qcborpp static operator<<", ITERS, []() {
        uint8_t buf[16384];
        encoder enc(byte_span{buf, sizeof(buf)});
        {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i)
                arr << i << "hello" << true;
        }
        enc.finish();
    });

    auto r3 = measure("qcborpp dynamic add()", ITERS, []() {
        dynamic_encoder enc;
        {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i) {
                arr.add(int64_t(i));
                arr.add(std::string_view("hello"));
                arr.add(true);
            }
        }
        enc.finish();
    });

    auto r4 = measure("qcborpp dynamic operator<<", ITERS, []() {
        dynamic_encoder enc;
        {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i)
                arr << i << "hello" << true;
        }
        enc.finish();
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");
    WARN(r4.name << " : " << r4.us_per_op << " us/op");

    // Correctness preflight: all four implementations emit the same array,
    // and the decoded 600 items match the actual values.
    {
        const auto static_add = static_encode_bytes([](encoder& enc) {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i) {
                arr.add(int64_t(i));
                arr.add(std::string_view("hello"));
                arr.add(true);
            }
        });
        const auto static_stream = static_encode_bytes([](encoder& enc) {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i)
                arr << i << "hello" << true;
        });
        const auto dynamic_add = dynamic_encode_bytes([](dynamic_encoder& enc) {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i) {
                arr.add(int64_t(i));
                arr.add(std::string_view("hello"));
                arr.add(true);
            }
        });
        const auto dynamic_stream = dynamic_encode_bytes([](dynamic_encoder& enc) {
            auto arr = enc.array();
            for (int i = 0; i < 200; ++i)
                arr << i << "hello" << true;
        });
        CHECK(static_stream == static_add);
        CHECK(dynamic_add == static_add);
        CHECK(dynamic_stream == static_add);

        decoder dec(const_byte_span{static_add.data(), static_add.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 600);
            for (int i = 0; i < 200; ++i) {
                CHECK(int64_t(a.next()) == i);
                CHECK(a.next().as_string() == "hello");
                CHECK(a.next().as_bool());
            }
        }
        CHECK_FALSE(dec.finish());
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: roundtrip 100 floats
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: roundtrip 100 floats", "[bench][roundtrip]") {
    constexpr size_t ITERS = 300;

    auto r1 = measure("QCBOR C encode+decode", ITERS, []() {
        QCBOREncodeContext ectx;
        QCBOREncode_Init(&ectx, UsefulBuf{nullptr, SIZE_MAX});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 100; ++i)
            QCBOREncode_AddFloat(&ectx, static_cast<float>(i) * 1.5f);
        QCBOREncode_CloseArray(&ectx);
        size_t needed;
        if (QCBOREncode_FinishGetSize(&ectx, &needed) != QCBOR_SUCCESS)
            std::abort();
        std::vector<uint8_t> buf(needed);
        QCBOREncode_Init(&ectx, UsefulBuf{buf.data(), buf.size()});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 100; ++i)
            QCBOREncode_AddFloat(&ectx, static_cast<float>(i) * 1.5f);
        QCBOREncode_CloseArray(&ectx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ectx, &out) != QCBOR_SUCCESS)
            std::abort();

        QCBORDecodeContext dctx;
        QCBORDecode_Init(&dctx, UsefulBufC{buf.data(), buf.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterArray(&dctx, nullptr);
        double sum = 0;
        for (int i = 0; i < 100; ++i) {
            QCBORItem item;
            QCBORDecode_GetNext(&dctx, &item);
            sum += (item.uDataType == QCBOR_TYPE_FLOAT)
                       ? static_cast<double>(item.val.fnum)
                       : item.val.dfnum;
        }
        QCBORDecode_ExitArray(&dctx);
        if (QCBORDecode_Finish(&dctx) != QCBOR_SUCCESS)
            std::abort();
        volatile double v = sum; (void)v;
    });

    auto r2 = measure("qcborpp static encode+decode", ITERS, []() {
        uint8_t buf[4096];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_float(static_cast<float>(i) * 1.5f);
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        double sum = 0;
        {
            auto a = dec.array();
            while (!a.done())
                sum += static_cast<double>(a.next());
        }
        if (dec.finish()) std::abort();
        volatile double v = sum; (void)v;
    });

    auto r3 = measure("qcborpp dynamic encode+decode", ITERS, []() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 100; ++i)
            enc.add_float(static_cast<float>(i) * 1.5f);
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        double sum = 0;
        {
            auto a = dec.array();
            while (!a.done())
                sum += static_cast<double>(a.next());
        }
        if (dec.finish()) std::abort();
        volatile double v = sum; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: encoders agree and all 100 floats decode exactly.
    {
        const auto raw = raw_encode_bytes([](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 100; ++i)
                QCBOREncode_AddFloat(ctx, static_cast<float>(i) * 1.5f);
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_float(static_cast<float>(i) * 1.5f);
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 100; ++i)
                enc.add_float(static_cast<float>(i) * 1.5f);
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        double raw_sum = 0.0;
        {
            QCBORDecodeContext ctx;
            QCBORDecode_Init(&ctx, UsefulBufC{raw.data(), raw.size()},
                             QCBOR_DECODE_MODE_NORMAL);
            QCBORDecode_EnterArray(&ctx, nullptr);
            for (int i = 0; i < 100; ++i) {
                QCBORItem item;
                REQUIRE(QCBORDecode_GetNext(&ctx, &item) == QCBOR_SUCCESS);
                const double expected =
                    static_cast<double>(static_cast<float>(i) * 1.5f);
                double got = 0.0;
                if (item.uDataType == QCBOR_TYPE_FLOAT) {
                    got = static_cast<double>(item.val.fnum);
                } else {
                    REQUIRE(item.uDataType == QCBOR_TYPE_DOUBLE);
                    got = item.val.dfnum;
                }
                CHECK(std::fabs(got - expected) <=
                      1e-12 * std::max(1.0, std::fabs(expected)));
                raw_sum += got;
            }
            QCBORDecode_ExitArray(&ctx);
            CHECK(QCBORDecode_Finish(&ctx) == QCBOR_SUCCESS);
        }

        double pp_sum = 0.0;
        {
            decoder dec(const_byte_span{raw.data(), raw.size()});
            {
                auto a = dec.array();
                CHECK(a.size() == 100);
                for (int i = 0; i < 100; ++i) {
                    const double expected =
                        static_cast<double>(static_cast<float>(i) * 1.5f);
                    const double got = double(a.next());
                    CHECK(std::fabs(got - expected) <=
                          1e-12 * std::max(1.0, std::fabs(expected)));
                    pp_sum += got;
                }
            }
            CHECK(std::fabs(pp_sum - raw_sum) <=
                  1e-9 * std::max(1.0, std::fabs(raw_sum)));
            CHECK_FALSE(dec.finish());
        }
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Scenario: roundtrip 1KB bytes x20
// ══════════════════════════════════════════════════════════════════════════

TEST_CASE("bench: roundtrip 1KB bytes x20", "[bench][roundtrip]") {
    constexpr size_t ITERS = 200;
    static const std::vector<uint8_t> kPayload(1024, 0xCD);

    auto r1 = measure("QCBOR C encode+decode", ITERS, [&]() {
        QCBOREncodeContext ectx;
        QCBOREncode_Init(&ectx, UsefulBuf{nullptr, SIZE_MAX});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 20; ++i)
            QCBOREncode_AddBytes(&ectx, UsefulBufC{kPayload.data(), kPayload.size()});
        QCBOREncode_CloseArray(&ectx);
        size_t needed;
        if (QCBOREncode_FinishGetSize(&ectx, &needed) != QCBOR_SUCCESS)
            std::abort();
        std::vector<uint8_t> buf(needed);
        QCBOREncode_Init(&ectx, UsefulBuf{buf.data(), buf.size()});
        QCBOREncode_OpenArray(&ectx);
        for (int i = 0; i < 20; ++i)
            QCBOREncode_AddBytes(&ectx, UsefulBufC{kPayload.data(), kPayload.size()});
        QCBOREncode_CloseArray(&ectx);
        UsefulBufC out;
        if (QCBOREncode_Finish(&ectx, &out) != QCBOR_SUCCESS)
            std::abort();

        QCBORDecodeContext dctx;
        QCBORDecode_Init(&dctx, UsefulBufC{buf.data(), buf.size()},
                         QCBOR_DECODE_MODE_NORMAL);
        QCBORDecode_EnterArray(&dctx, nullptr);
        size_t total = 0;
        for (int i = 0; i < 20; ++i) {
            QCBORItem item;
            QCBORDecode_GetNext(&dctx, &item);
            total += item.val.string.len;
        }
        QCBORDecode_ExitArray(&dctx);
        if (QCBORDecode_Finish(&dctx) != QCBOR_SUCCESS)
            std::abort();
        volatile size_t v = total; (void)v;
    });

    auto r2 = measure("qcborpp static encode+decode", ITERS, [&]() {
        uint8_t buf[32768];
        encoder enc(byte_span{buf, sizeof(buf)});
        enc.open_array();
        for (int i = 0; i < 20; ++i)
            enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        size_t total = 0;
        {
            auto a = dec.array();
            while (!a.done())
                total += static_cast<const_byte_span>(a.next()).size();
        }
        if (dec.finish()) std::abort();
        volatile size_t v = total; (void)v;
    });

    auto r3 = measure("qcborpp dynamic encode+decode", ITERS, [&]() {
        dynamic_encoder enc;
        enc.open_array();
        for (int i = 0; i < 20; ++i)
            enc.add_bytes_ref(const_byte_span{kPayload.data(), kPayload.size()});
        enc.close_array();
        auto data = enc.finish();

        decoder dec(data);
        size_t total = 0;
        {
            auto a = dec.array();
            while (!a.done())
                total += static_cast<const_byte_span>(a.next()).size();
        }
        if (dec.finish()) std::abort();
        volatile size_t v = total; (void)v;
    });

    WARN(r1.name << " : " << r1.us_per_op << " us/op");
    WARN(r2.name << " : " << r2.us_per_op << " us/op");
    WARN(r3.name << " : " << r3.us_per_op << " us/op");

    // Correctness preflight: encoders agree and all 20 1KB payloads decode
    // with their exact bytes.
    {
        const auto raw = raw_encode_bytes([&](QCBOREncodeContext* ctx) {
            QCBOREncode_OpenArray(ctx);
            for (int i = 0; i < 20; ++i)
                QCBOREncode_AddBytes(
                    ctx, UsefulBufC{kPayload.data(), kPayload.size()});
            QCBOREncode_CloseArray(ctx);
        });
        const auto st = static_encode_bytes([&](encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 20; ++i)
                enc.add_bytes(const_byte_span{kPayload.data(), kPayload.size()});
            enc.close_array();
        });
        const auto dyn = dynamic_encode_bytes([&](dynamic_encoder& enc) {
            enc.open_array();
            for (int i = 0; i < 20; ++i)
                enc.add_bytes_ref(
                    const_byte_span{kPayload.data(), kPayload.size()});
            enc.close_array();
        });
        CHECK(st == raw);
        CHECK(dyn == raw);

        decoder dec(const_byte_span{raw.data(), raw.size()});
        {
            auto a = dec.array();
            CHECK(a.size() == 20);
            int i = 0;
            size_t total = 0;
            while (!a.done()) {
                const auto sp = static_cast<const_byte_span>(a.next());
                CHECK(sp.size() == kPayload.size());
                CHECK(std::memcmp(sp.data(), kPayload.data(),
                                  kPayload.size()) == 0);
                total += sp.size();
                ++i;
            }
            CHECK(i == 20);
            CHECK(total == 20 * kPayload.size());
        }
        CHECK_FALSE(dec.finish());
    }
}

