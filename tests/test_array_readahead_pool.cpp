/*
 * tests/test_array_readahead_pool.cpp
 *
 * R14 regression tests: array read-ahead must not re-decode (and re-allocate
 * from the QCBOR memory pool) the same element on every done()/type() query.
 *
 * QCBOR v1.2 QCBORDecode_PeekNext() decodes the item for real and then
 * restores the input cursor and nesting state, but memory-pool allocations
 * made during that decode are not rolled back.  array_scope::done(),
 * array_scope::next() and the container exit scan must therefore share one
 * read-ahead decode per element instead of draining the pool on every query.
 *
 * Pool accounting: QCBOR's built-in memory pool packs its size and free
 * offset into the first 8 bytes of the pool as two big-endian uint32 values
 * (MemPool_Pack / MemPool_Unpack in qcbor_decode.c), so the bytes in use are
 * observable from the pool buffer itself.
 *
 * Contract pinned here for one 4-byte string element ("test"):
 *   - repeated done() / type() queries parse the element at most once;
 *   - the read path (queries + next() + value extraction) parses it once;
 *   - exiting the array parses it once more: QCBOR ExitBoundedMapOrArray
 *     without a cached end offset runs a MapSearch re-scan, and every one of
 *     its decodes needs pool room again;
 *   - a 20-byte pool and the minimal 16-byte pool (8-byte pool header +
 *     2 x 4-byte parses) complete with a clean finish(), while a 12-byte pool
 *     (room for a single parse) cannot finish cleanly and reports error 46
 *     (QCBOR_ERR_STRING_ALLOCATE).
 *
 * Shapes: definite and indefinite arrays holding an indefinite-length text
 * string, an indefinite-length byte string, and definite-length text/bytes
 * with all_strings=true.  Definite-length strings with all_strings=false
 * never allocate from the pool.
 *
 * Tag: [array_readahead][R14]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>
#include <cstdint>
#include <string>
#include <string_view>

using namespace qcborpp;

namespace {

constexpr uint32_t kPoolHeader = 8;    // QCBOR_DECODE_MIN_MEM_POOL_SIZE
constexpr uint32_t kPayload    = 4;    // "test"

// Bytes consumed from the pool: free offset minus the 8-byte pool header.
uint32_t pool_used(const uint8_t* pool) {
    const uint32_t free_off =
        (static_cast<uint32_t>(pool[4]) << 24) |
        (static_cast<uint32_t>(pool[5]) << 16) |
        (static_cast<uint32_t>(pool[6]) << 8)  |
         static_cast<uint32_t>(pool[7]);
    return free_off - kPoolHeader;
}

// [ _ "test" ]
const uint8_t kDefArrIndefText[]   = {0x81, 0x7F, 0x64, 't','e','s','t', 0xFF};
const uint8_t kIndefArrIndefText[] = {0x9F, 0x7F, 0x64, 't','e','s','t',
                                      0xFF, 0xFF};
// [ _ h'test' ]
const uint8_t kDefArrIndefBytes[]   = {0x81, 0x5F, 0x44, 't','e','s','t', 0xFF};
const uint8_t kIndefArrIndefBytes[] = {0x9F, 0x5F, 0x44, 't','e','s','t',
                                       0xFF, 0xFF};
// [ "test" ]
const uint8_t kDefArrDefText[]   = {0x81, 0x64, 't','e','s','t'};
const uint8_t kIndefArrDefText[] = {0x9F, 0x64, 't','e','s','t', 0xFF};
// [ h'test' ]
const uint8_t kDefArrDefBytes[]   = {0x81, 0x44, 't','e','s','t'};
const uint8_t kIndefArrDefBytes[] = {0x9F, 0x44, 't','e','s','t', 0xFF};
// [ _ "test", _ "test" ]
const uint8_t kDefArr2[]   = {0x82, 0x7F, 0x64, 't','e','s','t', 0xFF,
                              0x7F, 0x64, 't','e','s','t', 0xFF};
const uint8_t kIndefArr2[] = {0x9F, 0x7F, 0x64, 't','e','s','t', 0xFF,
                              0x7F, 0x64, 't','e','s','t', 0xFF, 0xFF};

struct shape {
    const char* name;
    const uint8_t* data;
    size_t size;
    bool is_bytes;
    bool all_strings;
    uint32_t parse_bytes;  // pool bytes one decode of the element allocates
};

struct read_result {
    bool threw = false;
    int code = 0;
    bool read_ok = false;
    cbor_type type = cbor_type::none;
    std::string text;
    std::string bytes;
    bool early_done = false;
    size_t consumed_before_next = 0;
    size_t consumed_after_read = 0;
    uint32_t used_first_done = 0;
    uint32_t used_after_queries = 0;
    uint32_t used_after_next = 0;
    uint32_t used_after_type = 0;
    uint32_t used_after_read = 0;
    uint32_t used_after_scope = UINT32_MAX;
    int error_state_after_read = -1;
    bool done_after_read = false;
    size_t size_after = 0;
    bool size_known_after = false;
    int finish_code = -1;
};

read_result read_single(const shape& s, size_t pool_size,
                        int done_calls, int type_calls) {
    read_result r;
    uint8_t pool[128] = {};
    decoder dec(const_byte_span{s.data, s.size});
    dec.set_mem_pool(byte_span{pool, pool_size}, s.all_strings);

    try {
        {
            auto a = dec.array();
            for (int i = 0; i < done_calls; ++i) {
                const bool d = a.done();
                if (d) r.early_done = true;
                if (i == 0) r.used_first_done = pool_used(pool);
            }
            r.used_after_queries = pool_used(pool);
            r.consumed_before_next = a.consumed();

            auto p = a.next();
            r.used_after_next = pool_used(pool);
            for (int i = 0; i < type_calls; ++i) {
                r.type = p.type();
                if (i == 0) r.used_after_type = pool_used(pool);
            }
            if (s.is_bytes) {
                const auto b = p.as_bytes();
                r.bytes.assign(reinterpret_cast<const char*>(b.data()), b.size());
            } else {
                const std::string_view sv = p.as_string();
                r.text.assign(sv.data(), sv.size());
            }
            r.read_ok = true;
            r.used_after_read = pool_used(pool);
            r.consumed_after_read = a.consumed();
            r.error_state_after_read = static_cast<int>(dec.error_state().value());
            r.done_after_read = a.done();
            r.size_after = a.size();
            r.size_known_after = a.size_known();
        }
        r.used_after_scope = pool_used(pool);
    } catch (const error& e) {
        r.threw = true;
        r.code = static_cast<int>(e.code());
        r.used_after_scope = pool_used(pool);
    }
    r.finish_code = static_cast<int>(dec.finish().value());
    return r;
}

void check_read_result(const shape& s, int done_calls, const read_result& r) {
    INFO("shape=" << s.name << " done_calls=" << done_calls
         << " threw=" << r.threw << " code=" << r.code
         << " finish=" << r.finish_code
         << " used_queries=" << r.used_after_queries
         << " used_next=" << r.used_after_next
         << " used_read=" << r.used_after_read
         << " used_scope=" << r.used_after_scope);

    CHECK_FALSE(r.threw);
    CHECK(r.read_ok);
    if (s.is_bytes) {
        CHECK(r.type == cbor_type::byte_string);
        CHECK(r.bytes == "test");
    } else {
        CHECK(r.type == cbor_type::text_string);
        CHECK(r.text == "test");
    }
    CHECK_FALSE(r.early_done);
    CHECK(r.consumed_before_next == 0);
    CHECK(r.consumed_after_read == 1);
    CHECK(r.error_state_after_read == 0);
    CHECK(r.done_after_read);
    CHECK(r.size_after == 1);
    CHECK(r.size_known_after);

    // Repeated queries reuse the first read-ahead decode.
    if (done_calls > 0) {
        CHECK(r.used_first_done <= s.parse_bytes);
        CHECK(r.used_after_queries == r.used_first_done);
    }
    CHECK(r.used_after_queries <= s.parse_bytes);
    CHECK(r.used_after_type == r.used_after_next);
    // Queries + next() + extraction parse the element at most once.
    CHECK(r.used_after_read <= s.parse_bytes);
    // The array exit re-scan parses the element at most once more.
    CHECK(r.used_after_scope <= 2 * s.parse_bytes);
    CHECK(r.finish_code == 0);
}

} // namespace

TEST_CASE("R14: repeated done()/type() before reading an indefinite text element",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"def-arr indef-text", kDefArrIndefText,
         sizeof(kDefArrIndefText), false, false, kPayload},
        {"indef-arr indef-text", kIndefArrIndefText,
         sizeof(kIndefArrIndefText), false, false, kPayload},
    };
    for (const auto& s : shapes)
        for (int done_calls : {0, 1, 2, 5}) {
            const auto r = read_single(s, 20, done_calls, 3);
            check_read_result(s, done_calls, r);
        }
}

TEST_CASE("R14: byte strings and all_strings=true follow the same read-ahead contract",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"def-arr indef-bytes", kDefArrIndefBytes,
         sizeof(kDefArrIndefBytes), true, false, kPayload},
        {"indef-arr indef-bytes", kIndefArrIndefBytes,
         sizeof(kIndefArrIndefBytes), true, false, kPayload},
        {"def-arr def-text all_strings", kDefArrDefText,
         sizeof(kDefArrDefText), false, true, kPayload},
        {"indef-arr def-text all_strings", kIndefArrDefText,
         sizeof(kIndefArrDefText), false, true, kPayload},
        {"def-arr def-bytes all_strings", kDefArrDefBytes,
         sizeof(kDefArrDefBytes), true, true, kPayload},
        {"indef-arr def-bytes all_strings", kIndefArrDefBytes,
         sizeof(kIndefArrDefBytes), true, true, kPayload},
    };
    for (const auto& s : shapes)
        for (int done_calls : {0, 1, 2, 5}) {
            const auto r = read_single(s, 20, done_calls, 3);
            check_read_result(s, done_calls, r);
        }
}

TEST_CASE("R14: a 16-byte pool holds one parse plus the exit re-scan",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"def-arr indef-text", kDefArrIndefText,
         sizeof(kDefArrIndefText), false, false, kPayload},
        {"indef-arr indef-text", kIndefArrIndefText,
         sizeof(kIndefArrIndefText), false, false, kPayload},
        {"def-arr indef-bytes", kDefArrIndefBytes,
         sizeof(kDefArrIndefBytes), true, false, kPayload},
        {"indef-arr indef-bytes", kIndefArrIndefBytes,
         sizeof(kIndefArrIndefBytes), true, false, kPayload},
        {"def-arr def-text all_strings", kDefArrDefText,
         sizeof(kDefArrDefText), false, true, kPayload},
        {"indef-arr def-text all_strings", kIndefArrDefText,
         sizeof(kIndefArrDefText), false, true, kPayload},
        {"def-arr def-bytes all_strings", kDefArrDefBytes,
         sizeof(kDefArrDefBytes), true, true, kPayload},
        {"indef-arr def-bytes all_strings", kIndefArrDefBytes,
         sizeof(kIndefArrDefBytes), true, true, kPayload},
    };
    for (const auto& s : shapes)
        for (int done_calls : {0, 1, 2}) {
            const auto r = read_single(s, 16, done_calls, 2);
            check_read_result(s, done_calls, r);
        }
}

TEST_CASE("R14: each element of a multi-element array parses once per read and once for exit",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"2-elem def-arr", kDefArr2, sizeof(kDefArr2), false, false, kPayload},
        {"2-elem indef-arr", kIndefArr2, sizeof(kIndefArr2), false, false, kPayload},
    };
    for (const auto& s : shapes) {
        uint8_t pool[128] = {};
        decoder dec(const_byte_span{s.data, s.size});
        dec.set_mem_pool(byte_span{pool, 24}, s.all_strings);

        bool threw = false;
        int code = 0;
        bool early_done = false;
        std::string values[2];
        cbor_type types[2] = {cbor_type::none, cbor_type::none};
        uint32_t used_after_reads = UINT32_MAX;
        uint32_t used_after_scope = UINT32_MAX;
        bool done_end = false;
        size_t consumed_end = 0;
        size_t size_end = 0;

        try {
            {
                auto a = dec.array();
                for (int i = 0; i < 2; ++i) {
                    for (int k = 0; k < 2; ++k)
                        if (a.done()) early_done = true;
                    auto p = a.next();
                    for (int k = 0; k < 2; ++k)
                        types[i] = p.type();
                    const std::string_view sv = p.as_string();
                    values[i].assign(sv.data(), sv.size());
                }
                used_after_reads = pool_used(pool);
                done_end = a.done();
                consumed_end = a.consumed();
                size_end = a.size();
            }
            used_after_scope = pool_used(pool);
        } catch (const error& e) {
            threw = true;
            code = static_cast<int>(e.code());
            used_after_scope = pool_used(pool);
        }
        const int finish_code = static_cast<int>(dec.finish().value());

        INFO("shape=" << s.name << " threw=" << threw << " code=" << code
             << " finish=" << finish_code
             << " used_reads=" << used_after_reads
             << " used_scope=" << used_after_scope);
        CHECK_FALSE(threw);
        CHECK_FALSE(early_done);
        CHECK(values[0] == "test");
        CHECK(values[1] == "test");
        CHECK(types[0] == cbor_type::text_string);
        CHECK(types[1] == cbor_type::text_string);
        CHECK(done_end);
        CHECK(consumed_end == 2);
        CHECK(size_end == 2);
        CHECK(used_after_reads <= 2 * kPayload);
        CHECK(used_after_scope <= 4 * kPayload);
        CHECK(finish_code == 0);
    }
}

TEST_CASE("R14: definite strings with all_strings=false never allocate from the pool",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"def-arr def-text", kDefArrDefText, sizeof(kDefArrDefText),
         false, false, 0},
        {"indef-arr def-text", kIndefArrDefText, sizeof(kIndefArrDefText),
         false, false, 0},
        {"def-arr def-bytes", kDefArrDefBytes, sizeof(kDefArrDefBytes),
         true, false, 0},
        {"indef-arr def-bytes", kIndefArrDefBytes, sizeof(kIndefArrDefBytes),
         true, false, 0},
    };
    for (const auto& s : shapes)
        for (int done_calls : {0, 2}) {
            // An 8-byte pool is just the QCBOR pool header: no allocation fits.
            const auto r = read_single(s, 8, done_calls, 2);
            CHECK(r.used_after_scope == 0);
            check_read_result(s, done_calls, r);
        }
}

TEST_CASE("R14: a 12-byte pool cannot hold the container exit re-scan",
          "[array_readahead][R14]") {
    const shape shapes[] = {
        {"def-arr indef-text", kDefArrIndefText,
         sizeof(kDefArrIndefText), false, false, kPayload},
        {"indef-arr indef-text", kIndefArrIndefText,
         sizeof(kIndefArrIndefText), false, false, kPayload},
    };
    for (const auto& s : shapes)
        for (int done_calls : {0, 1, 2}) {
            const auto r = read_single(s, 12, done_calls, 2);
            INFO("shape=" << s.name << " done_calls=" << done_calls
                 << " threw=" << r.threw << " code=" << r.code
                 << " finish=" << r.finish_code);
            const bool allocate_error =
                r.threw ? (r.code == 46) : (r.finish_code == 46);
            CHECK(allocate_error);
            if (!r.threw && r.read_ok)
                CHECK(r.text == "test");
        }
}
