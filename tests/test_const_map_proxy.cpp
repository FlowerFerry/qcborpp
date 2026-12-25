/*
 * tests/test_const_map_proxy.cpp
 *
 * R18 regression tests: const map queries, long text-key proxy ownership,
 * proxy move semantics, and allocation-failure propagation.
 *
 * Covered:
 *   - const map_scope::get_or()/try_get()/operator[] work for text and
 *     integer keys in both lazy and prefetch modes
 *   - long text keys are owned by the proxy after the source string is
 *     mutated or destroyed
 *   - item_proxy move construction and move assignment preserve the label
 *   - std::bad_alloc from key/allocation failure propagates from const map
 *     lookup paths instead of terminating, and the map remains usable
 *   - scope/proxy destructors remain noexcept
 *
 * Tag: [const_map][R18]
 */
#include <catch2/catch_test_macros.hpp>
#include <qcborpp/qcborpp.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace qcborpp;

// ══════════════════════════════════════════════════════════════════════════
// Controlled allocation failure: global operator new/delete delegate to
// malloc/free and fail while g_fail_alloc is armed.
// ══════════════════════════════════════════════════════════════════════════

namespace {

bool g_fail_alloc = false;

struct alloc_header {
    void* raw;
};
constexpr std::size_t kAllocHeader =
    sizeof(alloc_header) < 16 ? 16 : sizeof(alloc_header);

void* proxy_alloc(std::size_t n, std::size_t align, bool nothrow) {
    if (g_fail_alloc) {
        if (nothrow)
            return nullptr;
        throw std::bad_alloc();
    }
    if (align < kAllocHeader)
        align = kAllocHeader;
    void* raw = std::malloc(n + align + kAllocHeader);
    if (raw == nullptr) {
        if (nothrow)
            return nullptr;
        throw std::bad_alloc();
    }
    const auto start = reinterpret_cast<std::uintptr_t>(raw) + kAllocHeader;
    const auto aligned = (start + align - 1) & ~(align - 1);
    auto* p = reinterpret_cast<void*>(aligned);
    auto* h = reinterpret_cast<alloc_header*>(
        static_cast<unsigned char*>(p) - kAllocHeader);
    h->raw = raw;
    return p;
}

void proxy_free(void* p) noexcept {
    if (p == nullptr)
        return;
    auto* h = reinterpret_cast<alloc_header*>(
        static_cast<unsigned char*>(p) - kAllocHeader);
    std::free(h->raw);
}

struct fail_alloc_guard {
    bool previous = g_fail_alloc;
    fail_alloc_guard() noexcept { g_fail_alloc = true; }
    ~fail_alloc_guard() { g_fail_alloc = previous; }
};

} // namespace

void* operator new(std::size_t n) {
    return proxy_alloc(n, kAllocHeader, false);
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    return proxy_alloc(n, kAllocHeader, true);
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    return ::operator new(n, std::nothrow);
}
void* operator new(std::size_t n, std::align_val_t al) {
    return proxy_alloc(n, static_cast<std::size_t>(al), false);
}
void* operator new(std::size_t n, std::align_val_t al,
                   const std::nothrow_t&) noexcept {
    return proxy_alloc(n, static_cast<std::size_t>(al), true);
}
void* operator new[](std::size_t n, std::align_val_t al) {
    return ::operator new(n, al);
}
void* operator new[](std::size_t n, std::align_val_t al,
                     const std::nothrow_t&) noexcept {
    return proxy_alloc(n, static_cast<std::size_t>(al), true);
}
void operator delete(void* p) noexcept { proxy_free(p); }
void operator delete(void* p, std::size_t) noexcept { proxy_free(p); }
void operator delete[](void* p) noexcept { proxy_free(p); }
void operator delete[](void* p, std::size_t) noexcept { proxy_free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { proxy_free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { proxy_free(p); }
void operator delete(void* p, std::align_val_t) noexcept { proxy_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { proxy_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { proxy_free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { proxy_free(p); }

namespace {

const_byte_span encode_proxy_map(dynamic_encoder& enc,
                                 const std::string& long_a,
                                 const std::string& long_b) {
    enc.open_map();
    enc.add_text("name");
    enc.add_text("Niels");
    enc.add_text(long_a);
    enc.add_int64(101);
    enc.add_text(long_b);
    enc.add_int64(202);
    enc.add_int64(7);
    enc.add_text("seven");
    enc.close_map();
    return enc.finish();
}

} // namespace

TEST_CASE("R18: const map_scope queries work in both prefetch modes",
          "[const_map][R18]") {
    const std::string long_a(1024, 'a');
    const std::string long_b(1024, 'b');

    dynamic_encoder enc;
    const auto data = encode_proxy_map(enc, long_a, long_b);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            const auto m = dec.map();

            CHECK(m.get_or("name", std::string_view{"?"}) ==
                  std::string_view{"Niels"});
            CHECK(m.get_or("missing", std::string_view{"fallback"}) ==
                  std::string_view{"fallback"});
            CHECK(m.get_or(long_a, int64_t{-1}) == 101);
            CHECK(m.get_or(std::string_view{long_b}, int64_t{-1}) == 202);
            CHECK(m.get_or(int64_t{7}, std::string_view{"none"}) ==
                  std::string_view{"seven"});
            CHECK(m.get_or(999, -1) == -1);

            auto name = m.try_get<std::string_view>("name");
            REQUIRE(name.has_value());
            CHECK(*name == std::string_view{"Niels"});

            auto a = m.try_get<int64_t>(long_a);
            REQUIRE(a.has_value());
            CHECK(*a == 101);

            auto b = m.try_get<int64_t>(std::string_view{long_b});
            REQUIRE(b.has_value());
            CHECK(*b == 202);

            auto seven = m.try_get<std::string_view>(int64_t{7});
            REQUIRE(seven.has_value());
            CHECK(*seven == std::string_view{"seven"});

            CHECK_FALSE(m.try_get<int64_t>("missing").has_value());
            CHECK_FALSE(m.try_get<int64_t>(int64_t{999}).has_value());

            // Alternating long keys ensures there is no shared label buffer.
            CHECK(m.get_or(long_a, int64_t{0}) == 101);
            CHECK(m.get_or(long_b, int64_t{0}) == 202);
            CHECK(m.get_or(long_a, int64_t{0}) == 101);

            const map_scope& cm = m;
            CHECK(cm[std::string_view{long_a}].as_int64() == 101);
            CHECK(cm[long_b].as_int64() == 202);
            CHECK(cm[std::string_view{"name"}].as_string() == "Niels");
            CHECK(cm[7].as_string() == "seven");

            // Missing long key on a const map must fall back cleanly.
            const std::string missing(1024, 'z');
            CHECK(cm.get_or(std::string_view{missing}, int64_t{-1}) == -1);
            CHECK_FALSE(cm.try_get<std::string_view>(missing).has_value());
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R18: long text-key proxies own their label",
          "[const_map][R18]") {
    const std::string long_a(1024, 'a');
    const std::string long_b(1024, 'b');

    dynamic_encoder enc;
    const auto data = encode_proxy_map(enc, long_a, long_b);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            // Create the proxy from a local string, then mutate and destroy
            // the source before touching the proxy.
            auto p = [&]() {
                std::string source(1024, 'a');
                auto proxy = m[std::string_view{source}];
                source.assign(1024, 'x');
                return proxy;
            }();
            CHECK(p.as_int64() == 101);

            // Same for an lvalue source string that is cleared afterwards.
            std::string source(long_b);
            auto p2 = m[std::string_view{source}];
            source.clear();
            CHECK(p2.as_int64() == 202);
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R18: item_proxy move preserves label and value",
          "[const_map][R18]") {
    STATIC_REQUIRE(std::is_move_constructible_v<item_proxy>);
    STATIC_REQUIRE(std::is_move_assignable_v<item_proxy>);
    STATIC_REQUIRE(std::is_nothrow_destructible_v<item_proxy>);
    STATIC_REQUIRE(std::is_nothrow_destructible_v<map_scope>);

    const std::string long_a(1024, 'a');
    const std::string long_b(1024, 'b');

    dynamic_encoder enc;
    const auto data = encode_proxy_map(enc, long_a, long_b);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            auto m = dec.map();

            auto p1 = m[std::string_view{long_a}];
            auto moved_ctor = std::move(p1);
            CHECK(moved_ctor.as_int64() == 101);

            auto p2 = m[std::string_view{long_b}];
            p2 = std::move(moved_ctor);
            CHECK(p2.as_int64() == 101);

            auto p3 = std::move(p2);
            CHECK(p3.as_int64() == 101);

            auto pi = m[int64_t{7}];
            auto moved_int = std::move(pi);
            CHECK(moved_int.as_string() == "seven");
        }
        CHECK_FALSE(dec.finish());
    }
}

TEST_CASE("R18: allocation failure propagates from const map queries",
          "[const_map][R18]") {
    const std::string long_a(1024, 'a');
    const std::string long_b(1024, 'b');

    dynamic_encoder enc;
    const auto data = encode_proxy_map(enc, long_a, long_b);

    for (bool prefetch : {true, false}) {
        INFO("force_prefetch=" << prefetch);
        decoder dec(data);
        dec.set_force_prefetch(prefetch);
        {
            const auto m = dec.map();
            CHECK(m.get_or(long_a, int64_t{-1}) == 101);

            bool caught = false;
            {
                fail_alloc_guard guard;
                try {
                    auto p = m[std::string_view{long_a}];
                    (void)p;
                } catch (const std::bad_alloc&) {
                    caught = true;
                }
            }
            CHECK(caught);

            caught = false;
            {
                fail_alloc_guard guard;
                try {
                    (void)m.get_or(long_a, int64_t{-1});
                } catch (const std::bad_alloc&) {
                    caught = true;
                }
            }
            CHECK(caught);

            caught = false;
            {
                fail_alloc_guard guard;
                try {
                    (void)m.try_get<int64_t>(std::string_view{long_b});
                } catch (const std::bad_alloc&) {
                    caught = true;
                }
            }
            CHECK(caught);

            // Allocation failures must not corrupt the map or decoder state.
            CHECK(m.get_or(long_a, int64_t{-1}) == 101);
            CHECK(m.get_or(long_b, int64_t{-1}) == 202);
        }
        CHECK_FALSE(dec.finish());
    }
}
