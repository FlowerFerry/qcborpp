# qcborpp

**Header-only C++17 wrapper for [QCBOR](https://github.com/laurencelundblade/QCBOR) — a CBOR (RFC 8949) encoder/decoder.**

qcborpp provides modern C++ idioms — RAII, `operator[]`, method chaining, exceptions — on top of QCBOR's battle-tested C implementation.

## Features

- **Header-only** — `#include <qcborpp/qcborpp.hpp>`
- **Two encoders** — static `encoder` (zero-copy, fast) and `dynamic_encoder` (auto-sizing, flexible)
- **Template builders** — `basic_map_builder<Enc>`, `basic_array_builder<Enc>`, `basic_key_proxy<Enc>` work with both encoders
- **Initializer-list encoding** — `encoder(buf, {{"key", 42}, ...})` for declarative one-shot construction
- **RAII** — maps/arrays auto-close; `finish()` invalidates stale builders
- **`operator[]`** — `m["key"] = value` for encoding; `auto v = m["key"]` for decoding
- **Method chaining** — `m["config"]["host"] = "localhost"`
- **`operator<<`** — `arr << 1 << 2 << "text"`
- **Exceptions** — encoding/decoding errors throw `qcborpp::error`
- **`std::error_code`** — `decoder::finish()` returns error_code
- **Prefetch cache** — `m.prefetch()` traverses the map once, then `m["key"]` is O(1)
- **Batch decode** — `m.get_items()` and `dec.get_items_in_map()` use QCBOR's native single-pass lookup
- **All QCBOR types** — int, uint, text, bytes, double, float, bool, null, undef, tags, bignum, decimal fraction, bigfloat, URI, base64, regex, MIME, UUID, epoch dates
- **Low-level access** — direct QCBOR C API available when needed

## Scope & Lifetime

`item_proxy` lifetime depends on three separate things:

  1. whether the proxy was cached (prefetch, scalar array item, explicit `resolve()`);
  2. whether the operation is a scalar read or a container enter (`as_map()` / `as_array()`);
  3. whether the decoder, input buffer and optional memory pool are still alive.

### Cached scalar proxies (prefetch mode)

With `force_prefetch=true` (default), `map_scope::operator[]` returns a proxy with
a cached scalar value. Cached scalar getters remain usable after the parent
`map_scope` is destroyed, as long as the decoder and input data are alive:

```cpp
decoder dec(data);
item_proxy p([&]() {
    auto m = dec.map();       // prefetches entire map
    return m["key"];           // cached scalar
}());                          // map_scope destroyed

int64_t v = p.get_or(-1);      // OK: cached -> 42
p.as_int64();                  // OK: cached scalar
```

A cached container does **not** become enterable after its scope is gone:

```cpp
item_proxy p([&]() {
    auto m = dec.map();
    return m["outer"];         // cached map item
}());

p.is_resolved();               // true
p.as_map();                    // throws map_not_entered: needs a live map scope
```

`as_map()` / `as_array()` are not cache reads; they must enter the container in
the decoder, so the parent map scope must still be alive.

### Lazy proxies (force_prefetch=false)

`operator[]` returns a label-only proxy. After the parent `map_scope` is
destroyed, any lookup that needs QCBOR context throws `errc::map_not_entered`:

```cpp
decoder dec(data);
dec.set_force_prefetch(false);
item_proxy p([&]() {
    auto m = dec.map();
    return m["key"];
}());                          // map_scope destroyed

p.is_resolved();               // false
p.get_or(-1);                  // throws map_not_entered (not the default)
p.as_map();                    // throws map_not_entered
```

`get_or()` is **not** noexcept. It catches `label_not_found` and
`unexpected_type` and returns the default for those cases, but other errors
such as `map_not_entered` propagate. It cannot be used to hide a dead scope.

Scope identity is checked, not merely nesting depth. The decoder remembers
which map/array scope is currently active, so a proxy from another scope is
rejected with `map_not_entered` even when an outer map is still entered or a
different chained lookup keeps the decoder inside its levels. A lookup never
falls back to whichever map happens to be on the cursor.

### Explicit resolve

`resolve()` inside the map scope caches a scalar label:

```cpp
item_proxy p([&]() {
    auto m = dec.map();
    auto q = m["key"];
    q.resolve();               // cache while the map is entered
    return q;
}());

p.get_or(-1);                  // OK: scalar cached -> 42
```

`resolve()` does not create a map context for containers. A resolved `map` or
`array` proxy still needs a live parent scope for `as_map()` / `as_array()`.

### Array scope

`array_scope::next()` treats scalars and containers differently:

  - scalar: decoded immediately and cached; the proxy is safe after the
    `array_scope` is destroyed;
  - map/array: returns a bare, uncached proxy (`is_resolved() == false`).
    Call `as_map()` / `as_array()` while the `array_scope` is still alive.

```cpp
// [{"x":1}, 42]
decoder dec_scalar(data);
item_proxy scalar([&]() {
    auto a = dec_scalar.array();
    { auto inner = a.next().as_map(); (void)inner; } // consume the map
    return a.next();           // cached scalar 42
}());
scalar.get_or(-1);             // OK -> 42

// A decoder enters its top-level container only once: a second dec.array()
// throws close_mismatch (5). Use a fresh decoder for another traversal.
decoder dec_container(data);
item_proxy container([&]() {
    auto a = dec_container.array();
    return a.next();           // bare map proxy
}());
container.is_resolved();       // false
container.as_map();            // throws map_not_entered: array_scope is gone
```

### Decoder, input buffer and memory pool

- `decoder` borrows the input bytes; it does not copy them. The input buffer
  must outlive the decoder and every proxy/`decoded_item` that holds a text or
  byte `string_view`.
- `item_proxy` stores a `decoder*`; the decoder must outlive all proxies.
  `decoder`'s destructor calls `finish()`, so do not use proxies after that.
- `set_mem_pool()` allocations are referenced by decoded strings and labels.
  The pool must outlive the decoder and all proxies/`decoded_item` values that
  use those allocations. `data_allocated` / `label_allocated` only indicate
  allocator ownership; they do not extend any lifetime.
- Pool sizing with arrays: `array_scope::done()`/`next()` reuse the QCBOR
  nesting state so each element is decoded at most once while reading.
  Exiting an array scope still makes QCBOR re-scan its elements to locate the
  array end (it has no cached end offset for an entered array), so every
  indefinite-length or `all_strings=true` string in an array is parsed a
  second time on scope exit. Size the pool to hold the decoded strings plus
  room for that exit re-scan (roughly twice the string payload); a pool that
  only fits one pass fails with `errc::string_allocate` (46) at exit.

### Summary

| Scenario | After parent scope destroyed | Notes |
|----------|------------------------------|-------|
| `array_scope::next()`, scalar | ✓ safe | Decoded and cached |
| `array_scope::next()`, map/array | ✗ throws | Bare proxy; enter before scope exit |
| `map_scope::operator[]`, prefetch, scalar getter | ✓ safe | Cached; decoder/input must live |
| `map_scope::operator[]`, prefetch, `as_map()`/`as_array()` | ✗ throws `map_not_entered` | Needs live map context |
| `map_scope::operator[]`, non-prefetch, scalar getter | ✗ throws `map_not_entered` | Lazy, no cache |
| `map_scope::operator[]` + `resolve()`, scalar | ✓ safe | Scalar cache only |
| `map_scope::operator[]` + `resolve()`, container | ✗ throws | `resolve()` does not enter later |
| `map_scope::find()` | same as `operator[]` | Depends on prefetch mode |
| `decoder::get_items_in_map()` | ✓ safe | Returns `decoded_item`, not proxy |

## Dependencies

You must provide QCBOR yourself. qcborpp does not fetch, build, or vendor QCBOR.

Requirements:
- C++17 compiler (GCC 8+, Clang 7+, MSVC 2017+)
- [QCBOR](https://github.com/laurencelundblade/QCBOR) (v1.1+) installed or built in your project

### Providing QCBOR

**Option 1: CMake find_package**
```cmake
find_package(QCBOR REQUIRED)
target_link_libraries(my_app PRIVATE qcborpp QCBOR::qcbor)
```

**Option 2: CMake FetchContent**
```cmake
include(FetchContent)
FetchContent_Declare(qcbor
    GIT_REPOSITORY https://github.com/laurencelundblade/QCBOR.git
    GIT_TAG v1.2
)
FetchContent_MakeAvailable(qcbor)
target_link_libraries(my_app PRIVATE qcborpp qcbor)
```

**Option 3: Manual paths**
```cmake
set(QCBOR_INCLUDE_DIR /path/to/qcbor/inc)
set(QCBOR_LIBRARY /path/to/libqcbor.a)
add_subdirectory(path/to/qcborpp)
target_link_libraries(my_app PRIVATE qcborpp)
```

## Quick Start

### Encoding

```cpp
#include <qcborpp/qcborpp.hpp>
using namespace qcborpp;

// static encoder: pre-allocated buffer, zero-copy
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)});

{
    auto m = enc.map();
    m["name"]    = "example";
    m["count"]   = 42;
    m["active"]  = true;
    m["version"] = 1.5;
    m["comment"] = nullptr;       // CBOR null

    // Nested array
    {
        auto arr = m["tags"].array();
        arr << "cbor" << "c++" << "header-only";
    }

    // Nested map (chained)
    m["meta"]["author"] = "qcborpp team";
}

auto data = enc.finish();  // const_byte_span
```

### Encoding (dynamic)
```cpp
// dynamic_encoder: auto-sizing buffer, deferred encoding
dynamic_encoder enc;

{
    auto m = enc.map();
    m["key"] = "value";
    m["num"] = 100;
}

auto data = enc.finish();
```

### Decoding

```cpp
decoder dec(data);

if (dec.is_map()) {
    auto m = dec.map();

    auto name    = std::string_view{m["name"]};
    auto count   = int64_t{m["count"]};
    auto active  = bool{m["active"]};
    auto version = double{m["version"]};

    // Nested array
    {
        auto tags = m["tags"].as_array();
        while (!tags.done()) {
            std::string_view tag = tags.next();
            // ...
        }
    }

    // Chained nested map
    auto author = std::string_view{m["meta"]["author"]};
}

auto ec = dec.finish();
if (ec) { /* handle error */ }
```

`m["meta"]["author"]` enters the nested map and keeps it open until the
temporary proxy is destroyed. Sibling lookups after the statement are safe,
and `finish()` is clean once the proxy and its map scope are gone. Do not let
a chained proxy outlive its decoder. Integer subkeys chain the same way:
`m["meta"][1]`.

Text labels are matched by length, so `m[""]` and labels containing embedded
NUL bytes work for scalar getters in both prefetch modes. QCBOR v1.2 cannot
enter a nested map/array by a length-based text label, so `as_map()` /
`as_array()` on an empty or NUL-containing text label throws
`errc::unexpected_type` instead of silently reading the wrong entry.

## Performance Guide

`force_prefetch` (default `true`) controls whether `dec.map()` and `as_map()` automatically traverse the map on entry. When `true`, all entries are cached immediately — subsequent `operator[]` calls are O(1) cache hits. Set to `false` for maps where you only need 1-2 lookups or want explicit control via `prefetch()`.

```cpp
decoder dec(data);
dec.set_force_prefetch(false);   // opt out of auto-prefetch
auto m = dec.map();              // does NOT prefetch — lazy mode
auto v = m["key1"].get_or(0);   // Spiffy lookup, no cache build
```

Decoding a map with many key lookups has three strategies. Note that
`force_prefetch` defaults to `true`, so plain `dec.map()` + `m[key]` is already
a prefetched cache hit; the slow lazy `operator[]` scan is the
`force_prefetch(false)` mode, not the default:

| Strategy | 50-key lookup | When to use |
|----------|---------------|-------------|
| `auto m = dec.map()` (default auto-prefetch) + `operator[]` | fastest (~16 us) | Many lookups, unknown key set |
| `m.get_items(specs, out)` | fast (~40 us) | Known key list, one-shot extract |
| `dec.set_force_prefetch(false)` + `operator[]` | slow (~185 us) | 1-2 lookups only |

```cpp
auto m = dec.map();          // prefetch already ran (force_prefetch defaults true)
// m.prefetch();             // only needed when force_prefetch(false)
auto v1 = int64_t{m["key1"]};
auto v2 = int64_t{m["key2"]};
// ... as many as needed

// Option B: batch — pass all keys at once
std::vector<decoder::item_spec> specs;
specs.push_back(decoder::item_spec{0, "key1", cbor_type::int64, false});
specs.push_back(decoder::item_spec{0, "key2", cbor_type::text_string, false});
std::vector<decoded_item> out;
m.get_items(specs, out);
```

Encoder choice:

| Encoder | Buffer | Speed | When to use |
|---------|--------|-------|-------------|
| `encoder(buf)` | caller-provided | fastest (~1x QCBOR C) | Known size, performance-critical |
| `dynamic_encoder` | auto heap buffer | ~2-4x slower (large byte-string copies cost more) | Unknown size, one-off encoding |

---

## Cookbook

### Dates and Times

```cpp
// ── encode ──
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)});
{
    auto m = enc.map();
    using namespace std::chrono;

    // epoch seconds (CBOR tag 1)
    m["created"] = system_clock::time_point{seconds(1710000000)};
    m["updated"] = system_clock::now();

    // epoch days (CBOR tag 100)
    m["expires"] = duration<unsigned, std::ratio<86400>>(30);

    // date string (CBOR tag 0) / days string (CBOR tag 1004)
    m["date_str"].tag(0) = std::string_view{"2024-03-09"};
    m["days_str"].tag(1004) = std::string_view{"2024-03-09"};
}
auto data = enc.finish();

// ── decode ──
decoder dec(data);
auto m = dec.map();
auto created = m["created"].as_time_point();          // → time_point
auto expires = m["expires"].as_days_duration();       // → duration<int64_t,ratio<86400>>
int64_t raw_sec  = m["created"].as_date_epoch();      // → 1710000000
int64_t raw_days = m["expires"].as_days_epoch();      // → 30
auto date_str = m["date_str"].as_date_string();
auto days_str = m["days_str"].as_days_string();
```

For a single top-level value, the low-level equivalents are
`enc.add_date_epoch(...)`, `enc.add_date(...)`, `enc.add_days_epoch(...)`,
`enc.add_days(...)`, `enc.add_date_string(...)`, and `enc.add_days_string(...)`.

### Semantic Tags — URI, base64, UUID, regex, MIME

```cpp
uint8_t buf[512];
uint8_t uuid_bytes[16] = {};
encoder enc(byte_span{buf, sizeof(buf)});
{
    auto m = enc.map();

    // keyed values with the required tags
    m["homepage"].tag(32) = std::string_view{"https://example.com"}; // URI
    m["payload"].tag(34)  = std::string_view{"SGVsbG8="};            // base64
    m["id"].tag(37)       = const_byte_span{uuid_bytes, 16};         // UUID
    m["pattern"].tag(35)  = std::string_view{"^[a-z]+@[a-z]+\\.com$"};
    m["mime"].tag(36)     = std::string_view{"{\"key\": 1}"};
}
auto data = enc.finish();

// decode
decoder dec(data);
auto m = dec.map();
std::string_view uri = m["homepage"].as_uri();    // requires tag 32
std::string_view b64 = m["payload"].as_b64_text();
const_byte_span uuid  = m["id"].as_uuid();        // requires tag 37, 16 bytes
auto regex  = m["pattern"].as_regex();
auto mime   = m["mime"].as_mime_data();
```

The low-level `enc.add_uri`, `enc.add_b64_text`, `enc.add_b64url_text`,
`enc.add_regex`, `enc.add_mime_data`, `enc.add_binary_uuid`, and
`enc.add_text_uuid` helpers emit the same tagged values for top-level use.

### Bignums, Decimal Fractions, Bigfloats

```cpp
uint8_t buf[512];
uint8_t big[] = {0x01, 0x00, 0x00, 0x00};   // 16777216 in big-endian
encoder enc(byte_span{buf, sizeof(buf)});
{
    auto m = enc.map();
    m["big"].tag(2) = const_byte_span{big, sizeof(big)}; // positive bignum
    m["neg"].tag(3) = const_byte_span{big, sizeof(big)}; // negative bignum

    {
        auto df = m["val"].tag(4).array();               // decimal fraction
        df << -5 << 314159;                              // 3.14159
    }
    {
        auto bf = m["bf"].tag(5).array();                // bigfloat
        bf << -13 << 13107;                              // 1.6
    }
}
auto data = enc.finish();

// decode
decoder dec(data);
auto m = dec.map();
auto bn = m["big"].as_bignum();     // const_byte_span magnitude; sign via type()
auto df = m["val"].as_decimal_fraction();  // exp_and_mantissa
auto bf = m["bf"].as_bigfloat();           // exp_and_mantissa
// df.is_bignum() → false: df.as_integer() → std::optional<int64_t>
// df.is_bignum() → true: df.as_big_num() → std::optional<const_byte_span>
```

`as_bignum()` returns the magnitude bytes (`const_byte_span`); the sign is
available from `type()` (`pos_bignum` / `neg_bignum`). The low-level
`enc.add_bignum_positive`, `enc.add_bignum_negative`,
`enc.add_decimal_fraction`, and `enc.add_bigfloat` helpers emit the same
tagged values for top-level use.

`as_decimal_fraction()` / `as_bigfloat()` keep the mantissa representation of
the encoded value: integer mantissas come back via `as_integer()`, bignum
mantissas come back as the raw magnitude bytes via `as_big_num()` (no
conversion to int64_t and no overflow error). Prefetch, array, and lazy access
use the same rules; untagged two-element arrays are rejected for decimal
fraction / bigfloat even with `optional_tag` or `must_not_be_tag`.

### Integer-Keyed Maps

```cpp
// encode
uint8_t buf[256];
encoder enc(byte_span{buf, sizeof(buf)});
{
    auto m = enc.map();
    m[1] = "first";
    m[2] = true;
    m[3] = 3.14;
}
auto data = enc.finish();

// decode
decoder dec(data);
auto m = dec.map();
auto v1 = std::string_view{m[1]};
auto v2 = m[2].as_bool();
auto v3 = double{m[3]};
```

### Complex Nesting — map → array → map

```cpp
// encode
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)});
{
    auto m = enc.map();
    {
        auto arr = m["items"].array();
        {
            auto item = arr.add_map();
            item["id"] = 1;
            item["name"] = "alpha";
        }
        {
            auto item = arr.add_map();
            item["id"] = 2;
            item["name"] = "beta";
        }
    }
}
auto data = enc.finish();

// decode
decoder dec(data);
auto m = dec.map();
auto items = m["items"].as_array();
while (!items.done()) {
    auto item = items.next().as_map();
    auto id   = int64_t{item["id"]};
    auto name = std::string_view{item["name"]};
}
```

### Initializer-List Encoding (C++17)

Encode complete CBOR structures in a single expression — no builders, no `finish()` calls for
nested containers. Use `encoder(buf, {...})` for static buffers or `dynamic_encoder({...})` for
auto-sizing output.

**Flat map with mixed types:**

```cpp
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)}, {
    {"pi",      3.141},
    {"happy",   true},
    {"name",    "Niels"},
    {"nothing", nullptr},
});
auto data = enc.finish();
// → {"pi": 3.141, "happy": true, "name": "Niels", "nothing": null}
```

**Nested structures:**

```cpp
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)}, {
    {"answer", {{"everything", 42}}},             // nested map
    {"list",   {1, 0, 2}},                         // array (auto-detected)
    {"object", {{"currency", "USD"}, {"value", 42.99}}},
});
```

**Inference rules:**

- `{1, 0, 2}` — all integers → inferred as CBOR array
- `{{"key", val}, {"key2", val2}}` — all string-keyed pairs → inferred as CBOR map
- `{{1, "a"}, {2, "b"}}` — integer-keyed pairs → inferred as **array of arrays** (not map)
- `{"a", "b", "c"}` — string list → inferred as CBOR array

**Override inference with factories:**

```cpp
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)}, {
    {"tags",     arr({"a", "b", "c"})},            // force array
    {"metadata", map({{"ver", 1}, {"lang", "en"}})}, // force map (any key type)
    {"dict",     imap({{1, "first"}, {2, "second"}})},// force int-keyed map
});
```

`map()` accepts any CBOR key type, including mixed string/integer keys.
`imap()` is the integer-key convenience form and rejects non-integer keys.

**Arrays of objects:**

```cpp
uint8_t buf[1024];
encoder enc(byte_span{buf, sizeof(buf)}, {
    {"rows", arr({
        map({{"id", 1}, {"name", "alpha"}}),
        map({{"id", 2}, {"name", "beta"}}),
        map({{"id", 3}, {"name", "gamma"}}),
    })},
});
```

**Dynamic encoder (auto-sizing):**

```cpp
dynamic_encoder enc({
    {"key", "value"},
    {"nested", {{"inner", 99}}},
    {"items", arr({1, 2, 3})},
});
auto data = enc.finish();
```

**Chrono support:**

```cpp
uint8_t buf[512];
using namespace std::chrono;
encoder enc(byte_span{buf, sizeof(buf)}, {
    {"created", system_clock::now()},
    {"expires", duration<int, std::ratio<86400>>(30)},
});
```

**Decoding init-list output:**

The produced CBOR is standard — decode normally:
```cpp
decoder dec(data);
auto m = dec.map();
auto v = int64_t{m["answer"]["everything"]};  // 42
```

> **Scope safety:** When decoding arrays of maps, wrap each `.as_map()` in its own `{}` block
> so the inner map scope is destroyed before the next `next()` call:
> ```cpp
> auto arr = m["rows"].as_array();
> {
>     auto r1 = arr.next().as_map();
>     // ... use r1 ...
> }
> {
>     auto r2 = arr.next().as_map();
>     // ... use r2 ...
> }
> ```

### map_builder::merge — append pairs to an existing map

After `enc.map()`, use `merge()` to add entries without `m[key]=value` assignment.

**Single key-value merge (chaining returns *this):**

```cpp
auto m = enc.map();
m["base"] = "static_value";
m.merge("count", 42)
 .merge("name", std::string_view{"Niels"})
 .merge("active", true);        // map stays open after merge
```

**Initializer-list merge:**

```cpp
auto m = enc.map();
m.merge({{"a", 1}, {"b", "hello"}, {"c", 3.14}});
```

Each entry must be exactly a 2-element `{key, value}` pair. Keys may be any
CBOR type; values use the same complete writer as the initializer-list
constructor, including `uint64_t`, byte strings, chrono values, nested maps
and arrays. The whole batch is validated before anything is written:
malformed entries throw `errc::unexpected_type` instead of being skipped and
leave the map unchanged. Like `operator[]`, initializer-list `merge()` also
rejects an unclosed chained `key_proxy` with `errc::close_mismatch`.

**Works with dynamic_encoder too:**

```cpp
dynamic_encoder enc;
auto m = enc.map();
m.merge("version", 1.5);
m.merge("flag", nullptr);
```

**Additional types (uint64_t, byte span, chrono):**

```cpp
uint8_t raw_data[] = {0xDE, 0xAD, 0xBE, 0xEF};
size_t len = sizeof(raw_data);
auto m = enc.map();
m.merge("max_val", uint64_t(18446744073709551615ULL));
m.merge("blob", const_byte_span{raw_data, len});
m.merge("timestamp", std::chrono::system_clock::now());
m.merge("expiry", std::chrono::duration<int, std::ratio<86400>>(30));
```

### Decode Performance — pick your strategy

Each strategy needs its own decoder: `dec.map()` auto-prefetches by default
(`force_prefetch` defaults to `true`), so the lazy strategy must switch it off
before entering the map.

```cpp
std::vector<std::string_view> keys = {"key1", "key2"};

// Strategy A: default auto-prefetch — best for many lookups
{
    decoder dec(data);
    auto m = dec.map();                    // prefetches the whole map on entry
    for (auto& key : keys) {               // 50 keys → ~16 us
        auto v = int64_t{m[key]};          // O(1) cache hit
    }
}

// Strategy B: batch — best for a known key list
{
    decoder dec(data);
    auto m = dec.map();
    std::vector<decoder::item_spec> specs = {
        {0, "key1", cbor_type::int64, false},
        {0, "key2", cbor_type::text_string, false},
    };
    std::vector<decoded_item> out;
    m.get_items(specs, out);               // single pass for all keys
}

// Strategy C: lazy — best for 1-2 lookups
{
    decoder dec(data);
    dec.set_force_prefetch(false);         // opt out of auto-prefetch
    auto m = dec.map();                    // no cache build
    auto v = int64_t{m["key1"]};           // QCBOR Spiffy single-key scan
}
```

### Safe Decode: get_or, contains, size, for_each

Convenience methods that reduce try/catch boilerplate for the common missing-key
and type-mismatch cases. Hard decode errors still throw.

> **Auto-prefetch behavior:** When `force_prefetch` is `true` (the default), `dec.map()` and `as_map()`
> implicitly call `prefetch()` on entry, caching all map entries for O(1) subsequent lookups.
> When `false`, no auto-prefetch occurs — use explicit `prefetch()` or let convenience methods
> (`contains()`, `size()`, `for_each()`) trigger on-demand prefetch. `get_or()` and `try_get()`
> on `item_proxy` never trigger prefetch; they use QCBOR Spiffy single-key lookup.
>
> **Error semantics:** `get_or()` returns the default and `try_get()` returns `std::nullopt`
> only for a missing key or a type mismatch. Any other decode error (truncated input, bad break,
> unrecoverable tag content, ...) propagates as `qcborpp::error`. These functions are not `noexcept`.
> Non-CBOR exceptions such as `std::bad_alloc` are not converted to defaults; they propagate.
>
> **Duplicate keys:** prefetch records duplicate text/integer keys and continues scanning;
> accessing a duplicate key throws `duplicate_label` (62), while other keys remain usable.
> `contains(duplicate_key)`, `size()`, and `for_each()` also throw 62, and `finish()` reports
> the duplicate. INT64 and UINT64 labels are kept distinct.
>
> **Integer-key cache:** integer labels are indexed by a type-preserving hash of
> `(label type, bits)`, so prefetch construction and duplicate detection are O(n) overall,
> lookups are O(1), and `for_each_int()` / `for_each_integer()` still visit entries in
> encoded order. INT64 and UINT64 labels with the same bits never alias.

**get_or — safe access with default fallback:**

```cpp
auto m = dec.map();
int64_t port = m["port"].get_or(8080);           // missing key → default
auto name    = m["name"].get_or(std::string_view{"anonymous"});
bool debug   = m["debug"].get_or(false);
double ratio = m["ratio"].get_or(0.5);
// Also works for uint64_t, and has an int overload for literals:
int64_t count = m["count"].get_or(0);            // 0 deduces to int → int64_t
```

**get_or — key+default on the map itself:**

```cpp
auto m = dec.map();
int64_t port  = m.get_or("port", 8080);        // one call, no operator[]
auto name     = m.get_or("name", std::string_view{"anonymous"});
bool debug    = m.get_or("debug", false);
// Also supports int64_t key:
int64_t val   = m.get_or(42, -1);
```

**try_get — std::optional access (C++17):**

```cpp
auto m = dec.map();

// Clean separation: nullopt means "absent", 0 means "explicitly zero"
auto count = m["count"].try_get<int64_t>();  // std::optional<int64_t>
if (count) { use_count(*count); }

auto opt = m["optional_key"].try_get<std::string_view>();
if (opt) { /* key exists and is a string */ }

// Works with any supported type and returns nullopt on type mismatch
auto bad = m["name"].try_get<int64_t>();     // "Niels" is string → nullopt

// Also works directly on map_scope for one less bracket:
auto count = m.try_get<int64_t>("count");     // same as m["count"].try_get<int64_t>()
auto ghost = m.try_get<std::string_view>("ghost"); // nullopt
```

**contains — key existence check without consuming the cursor:**

```cpp
auto m = dec.map();
if (m.contains("optional_field")) {
    auto val = m["optional_field"];               // safe to access after check
}
// contains() auto-prefetches; subsequent operator[] is O(1) from cache

// Integer-keyed maps also supported:
decoder dec2(data);
auto m2 = dec2.map();
if (m2.contains(42)) {
    auto val = std::string_view{m2[42]};           // safe access by integer key
}
```

**size — map entry count:**

```cpp
auto m = dec.map();
size_t n = m.size();                               // key-value pair count from CBOR header
// array_scope::size() also available for arrays
```

**empty — check if map has no entries:**

```cpp
auto m = dec.map();
if (m.empty()) { /* nothing to do */ }
```

**for_each — iterate all entries in one pass:**

```cpp
auto m = dec.map();
m.for_each([](std::string_view key, decoded_item val) {
    if (key == "name") {
        std::string_view name = val.value.text;
        // ...
    }
});
// for_each auto-prefetches and returns *this for chaining
```

**for_each_int — iterate integer-keyed entries:**

```cpp
auto m = dec.map();
m.for_each_int([](int64_t key, decoded_item val) {
    // key is the CBOR integer label
    int64_t v = val.value.int64_val;
    // ...
});
// for_each_int auto-prefetches and returns *this for chaining
// A UINT64 key above INT64_MAX throws errc::int_overflow instead of
// fabricating a negative signed key; use for_each_integer() for those maps.
```

**for_each_integer — iterate integer-keyed entries with full key types:**

```cpp
auto m = dec.map();
m.for_each_integer([](std::variant<int64_t, uint64_t> key, decoded_item val) {
    if (std::holds_alternative<uint64_t>(key)) {
        uint64_t ukey = std::get<uint64_t>(key);  // CBOR UINT64 label > INT64_MAX
        // ...
    } else {
        int64_t skey = std::get<int64_t>(key);    // CBOR INT64 label
        // ...
    }
});
// for_each_integer auto-prefetches and returns *this for chaining
```

**Combined pattern:**

```cpp
auto m = dec.map();
if (m.contains("items") && m.size() > 0) {
    auto items = m["items"].as_array();
    // ...
}
int64_t count = m["count"].get_or(0);
```

### Error Handling

```cpp
// encoder — exceptions
try {
    auto data = enc.finish();
} catch (const qcborpp::error& e) {
    // e.code() → errc, e.what() → message
    if (e.code() == errc::buffer_too_small) { /* ... */ }
}

// decoder — error_code
auto ec = dec.finish();
if (ec) {
    std::cerr << ec.message() << "\\n";
}

// chain guard (built-in)
auto kp = m["outer"];
kp["inner"] = 100;
m["other"]  = 42;  // THROWS error(errc::close_mismatch) — depth guard
```

### Low-Level API

```cpp
// Direct QCBOR calls — no builders, no RAII
uint8_t buf[512];
encoder enc(byte_span{buf, sizeof(buf)});
enc.open_map();
    enc.add_text("key");
    enc.add_int64(42);
enc.close_map();
auto data = enc.finish();

// Works with both encoder types
dynamic_encoder dyn;
dyn.open_array();
    dyn.add_int64(1); dyn.add_int64(2); dyn.add_int64(3);
dyn.close_array();
auto result = dyn.finish();
```

---

## API Reference

### Encoder Types

#### `encoder` (static buffer)
```cpp
#include <qcborpp/qcborpp.hpp>

uint8_t buf[1024];
encoder enc(byte_span{buf, sizeof(buf)});

// ── init-list constructor ──
encoder(byte_span buf, std::initializer_list<cbor_ref> init);
```
| Param | Description |
|-------|-------------|
| `buf` | Pre-allocated output buffer |
| `init` | CBOR data as nested initializer lists (see [Cookbook](#initializer-list-encoding-c17)) |

```cpp
// ── top-level ──
basic_map_builder<encoder>   enc.map();       // start encoding as CBOR map
basic_array_builder<encoder> enc.array();     // start encoding as CBOR array
bool enc.is_map()   const noexcept;
bool enc.is_array() const noexcept;
const_byte_span enc.finish();                 // complete encoding, return slice of buffer

// ── low-level direct-add ──
encoder& enc.add_int64(int64_t v);
encoder& enc.add_uint64(uint64_t v);
encoder& enc.add_text(std::string_view v);
encoder& enc.add_text(const char* v);
encoder& enc.add_bytes(const_byte_span v);
encoder& enc.add_double(double v);
encoder& enc.add_float(float v);
encoder& enc.add_double_no_preferred(double v);
encoder& enc.add_float_no_preferred(float v);
encoder& enc.add_bool(bool v);
encoder& enc.add_null();
encoder& enc.add_undef();
encoder& enc.add_simple(uint64_t v);
encoder& enc.add_tag(uint64_t tag);
encoder& enc.add_encoded(const_byte_span encoded_cbor);
encoder& enc.open_map();
encoder& enc.close_map();
encoder& enc.open_array();
encoder& enc.close_array();

// ── tagged semantic types ──
encoder& enc.add_date_epoch(int64_t sec, bool as_tag = true);
encoder& enc.add_date(std::chrono::system_clock::time_point tp, bool as_tag = true);
encoder& enc.add_days_epoch(int64_t days, bool as_tag = true);
template<typename Rep, typename Period>
encoder& enc.add_days(std::chrono::duration<Rep, Period> dur, bool as_tag = true);
encoder& enc.add_date_string(std::string_view date, bool as_tag = true);
encoder& enc.add_days_string(std::string_view date, bool as_tag = true);
encoder& enc.add_bignum_positive(const_byte_span bytes, bool as_tag = true);
encoder& enc.add_bignum_negative(const_byte_span bytes, bool as_tag = true);
encoder& enc.add_decimal_fraction(int64_t mantissa, int64_t exp10, bool as_tag = true);
encoder& enc.add_decimal_fraction_bignum(const_byte_span mantissa, bool is_neg, int64_t exp10, bool as_tag = true);
encoder& enc.add_bigfloat(int64_t mantissa, int64_t exp2, bool as_tag = true);
encoder& enc.add_bigfloat_bignum(const_byte_span mantissa, bool is_neg, int64_t exp2, bool as_tag = true);
encoder& enc.add_uri(std::string_view uri, bool as_tag = true);
encoder& enc.add_b64_text(std::string_view b64, bool as_tag = true);
encoder& enc.add_b64url_text(std::string_view b64url, bool as_tag = true);
encoder& enc.add_regex(std::string_view regex, bool as_tag = true);
encoder& enc.add_mime_data(std::string_view data, bool as_tag = true);
encoder& enc.add_binary_uuid(const_byte_span uuid, bool as_tag = true);  // exactly 16 bytes
encoder& enc.add_text_uuid(std::string_view text, bool as_tag = true);   // 32 hex or 8-4-4-4-12
```

`dynamic_encoder` records text/byte lengths as 32-bit values, so strings and
`add_encoded` blobs beyond 65535 bytes are supported up to QCBOR's limit.
Inputs larger than `UINT32_MAX` throw `input_too_large`.

Scope builders (`enc.map()`, `enc.array()`, nested key proxies) close in their
destructors without throwing. If a write failed with `buffer_too_small`, the
error stays in the encoder and is reported by `finish()` instead of calling
`std::terminate`.

#### `dynamic_encoder` (auto-sizing)
```cpp
dynamic_encoder enc;
dynamic_encoder enc(size_t reserve_hint);     // pre-allocate recording buffer
dynamic_encoder enc(std::initializer_list<cbor_ref> init);  // init-list constructor

void enc.reserve(size_t n);                   // pre-allocate internal buffers
size_t enc.capacity() const noexcept;          // current reserved capacity

// ── top-level (same as encoder) ──
basic_map_builder<dynamic_encoder>   enc.map();
basic_array_builder<dynamic_encoder> enc.array();
bool enc.is_map()   const noexcept;
bool enc.is_array() const noexcept;
const_byte_span enc.finish();
const_byte_span enc.data()   const noexcept;

// ── zero-copy reference APIs (caller ensures data outlives finish()) ──
enc.add_text_ref(std::string_view);     // store (ptr, len) only — no copy
enc.add_bytes_ref(const_byte_span);     // store (ptr, len) only — no copy

// ── low-level (same API surface as encoder) ──
// All add_*, open_map/array, close_map/array, tagged types
// — identical to encoder above.
```

> **Performance note** — `dynamic_encoder` tracks the encoded size while recording and skips the sizing pass (Phase 1) when no `float` / `double` preferred operations are used. The fast path sizes its output buffer from the running estimate plus the recorded operation bytes (which absorb container header overhead) and replays once. There is no automatic fallback pass: if the replay still reports a QCBOR encode error (for example `buffer_too_small`), `finish()` throws it.

### Encoding Builders (template, work with both encoders)

#### `basic_map_builder<Enc>`
```cpp
// Type aliases (for backward compatibility):
using map_builder = basic_map_builder<encoder>;
using dynamic_map_builder = basic_map_builder<dynamic_encoder>;
```
| Method | Description |
|--------|-------------|
| `operator[](std::string_view)` | Set key, returns `basic_key_proxy<Enc>` |
| `operator[](int64_t)` | Set integer key |
| `operator[](const char*)` | Set C-string key |

#### `basic_key_proxy<Enc>`
| Method | Description |
|--------|-------------|
| `operator=(int64_t)` | Assign integer value |
| `operator=(uint64_t)` | Assign unsigned integer |
| `operator=(std::string_view)` | Assign text value |
| `operator=(const char*)` | Assign C-string value |
| `operator=(double)` | Assign double value |
| `operator=(bool)` | Assign boolean value |
| `operator=(std::nullptr_t)` | Assign CBOR null |
| `operator=(const_byte_span)` | Assign byte string |
| `operator=(float)` | Assign float (promoted to double) |
| `operator=(std::chrono::system_clock::time_point)` | Assign as epoch date (tag 1) |
| `operator=(std::chrono::duration<Rep,Period>)` | Assign as epoch days (tag 100) |
| `map()` | Open nested map; returns `basic_map_builder<Enc>` |
| `array()` | Open nested array; returns `basic_array_builder<Enc>` |
| `operator[](std::string_view)` | Implicit nested map key access (chaining) |
| `operator[](int64_t)` | Nested map integer key access |
| `operator[](const char*)` | Nested map C-string key access |

> **Chaining rules** — When `operator[]` opens an implicit nested map for chaining (e.g. `m["a"]["b"] = 42`), it increments an internal `proxy_map_depth_` counter on the encoder. Ownership of the opened map layers is carried by a shared chain: the last `key_proxy`, tagged proxy or builder holding it closes the layers innermost first. A stored `map()` / `array()` / `tag(...).map()` builder therefore keeps parent layers open until the builder closes its own child first.
>
> If a `key_proxy` with an unclosed implicit map (`depth > base_proxy_depth_`) is still alive when `basic_map_builder::operator[]` or any `merge()` overload is called, the builder **throws `error(errc::close_mismatch)` immediately** — preventing silent CBOR corruption. Normal one-shot chaining (`m["a"]["b"] = 42`) is unaffected because the temporary `key_proxy` objects are destroyed at the semicolon. Only holding a `key_proxy` across multiple builder operations triggers the guard.
>
> **Example — chained builder (OK):**
> ```cpp
> auto m = enc.map();
> {
>     auto sub = m["a"]["b"].map();  // owns parents a (and child b)
>     sub["v"] = 1;
> }                                  // closes b, then a
> m["k"] = 1;                        // legal after the builder is gone
> ```
>
> **Example — BAD (throws):**
> ```cpp
> auto kp = m["outer"];      // depth = 0
> kp["inner"] = 100;          // depth = 1 — kp opened implicit map
> m["other"] = 42;            // THROWS! — builder sees depth > base depth
> ```
>
> **Example — OK:**
> ```cpp
> m["outer"]["inner"] = 100;  // temporary kp, destroyed at ;
> m["other"] = 42;            // depth = 0, no error
> ```

#### `basic_array_builder<Enc>`
```cpp
// Type aliases:
using array_builder = basic_array_builder<encoder>;
using dynamic_array_builder = basic_array_builder<dynamic_encoder>;
```
| Method | Description |
|--------|-------------|
| `add(T v)` | Add element of type T (int64_t, uint64_t, string_view, double, float, bool, nullptr, const_byte_span) |
| `operator<<(T v)` | Stream-style add (same types as add) |
| `add_map()` | Add nested map element, returns `basic_map_builder<Enc>` |
| `add_array()` | Add nested array element, returns `basic_array_builder<Enc>` |

---

### Decoding

#### `decoder`
```cpp
decoder dec(const_byte_span data);
```
| Method | Description |
|--------|-------------|
| `is_map()` / `is_array()` | Check top-level type |
| `map()` | Enter top-level map; returns `map_scope` |
| `array()` | Enter top-level array; returns `array_scope` |
| `finish()` | Complete decode; returns `std::error_code` |
| `set_force_prefetch(bool)` | Enable/disable auto-prefetch on `map()` and `as_map()` (default: true) |
| `force_prefetch()` | Query current force-prefetch setting |
| `set_mem_pool(byte_span, bool)` | Set memory pool for indefinite-length strings |
| `rewind()` | Reset decode cursor to start |
| `v_get_next()` | Get next item (V-variant, throws on error), returns `decoded_item` |
| `v_peek_next()` | Peek at next item without consuming, returns `decoded_item` |
| `get_next()` | Get next item (throws on error), returns `decoded_item` |
| `item_spec` | Struct: `{int64_t label_int; const char* label_str; cbor_type type; bool is_int_label;}` |
| `get_items_in_map(specs, out)` | Batch-decode from top-level map; returns `std::error_code` |

#### `map_scope` — returned by `dec.map()`
| Method | Description |
|--------|-------------|
| `prefetch()` | **One-pass cache**: decode all items into internal hash map. Subsequent `operator[]` calls are O(1) cache hits. Called automatically when `force_prefetch` is true. |
| `operator[](std::string_view)` | Look up by string label. If prefetched, O(1); otherwise uses QCBOR Spiffy single-key scan. |
| `operator[](int64_t)` | Look up by integer label. If prefetched, O(1) via the type-preserving hash index. |
| `operator[](const char*)` | Look up by C-string label |
| `get_items(specs, out)` | Batch-decode using QCBOR native `GetItemsInMap`. Single traversal for all keys. |
| `contains(std::string_view)` | Auto-prefetches; check if a string-key exists |
| `contains(int64_t)` | Auto-prefetches; check if an int-key exists |
| `size()` | Entry count (auto-prefetches) |
| `empty()` | True if size == 0 (auto-prefetches) |
| `for_each(f)` | Iterate (key, decoded_item) pairs — string keys only (auto-prefetches) |
| `for_each_int(f)` | Iterate (int64_t key, decoded_item val) — int keys only (auto-prefetches); throws `int_overflow` on a UINT64 key above INT64_MAX |
| `for_each_integer(f)` | Iterate (std::variant<int64_t, uint64_t> key, decoded_item val) — int keys only, preserves INT64 vs UINT64 label type (auto-prefetches) |
| `get_or(key, def)` | Lookup with fallback; returns decoded value |
| `try_get<T>(key)` | Lookup returning `std::optional<T>` |

#### `item_proxy` — returned by `m["key"]`
| Method | Description |
|--------|-------------|
| **Implicit conversions** | `int64_t`, `uint64_t`, `std::string_view`, `double`, `bool`, `const_byte_span` — loose cross-numeric convert |
| `get_int64()` / `get_uint64()` | Loose integer getter (accepts int64/uint64/double/float; saturating conversion, NaN→0) |
| `get_double()` | Loose double getter (accepts double/float/int64/uint64; precision loss allowed) |
| `as_int64()` / `as_uint64()` | Strict integer getter (exact decoded type only; 61 on mismatch) |
| `as_double()` | Strict double getter |
| `as_string()` | Explicit UTF-8 text getter |
| `as_bytes()` | Explicit byte string getter |
| `as_bool()` | Explicit bool getter |
| `get_or(T default_val)` | Return value or default on missing key / type mismatch (uses loose convert for numeric T) |
| `try_get<T>()` | Return `std::optional<T>` (uses loose convert for numeric T) |
| `as_map()` / `as_array()` | Enter nested map/array |
| `as_date_string()` / `as_days_string()` | Tagged string getters |
| `as_date_epoch()` / `as_days_epoch()` | Tagged epoch getters (int64_t) |
| `as_time_point()` | Extract as `std::chrono::system_clock::time_point` (tag 1) |
| `as_days_duration()` | Extract as `std::chrono::duration<int64_t, std::ratio<86400>>` (tag 100) |
| `as_uri()` / `as_b64_text()` / `as_b64url()` | Tagged tag getters |
| `as_regex()` / `as_mime_data()` / `as_uuid()` | Tagged tag getters (`as_uuid()` requires tag 37 and exactly 16 bytes; `as_mime_data()` reports `is_binary` for tag 257) |
| `as_bignum()` | Bignum getter |
| `as_decimal_fraction()` / `as_bigfloat()` | Arithmetic type getters |
| `type()` | Query CBOR type without consuming |
| `is_int64()` / `is_uint64()` / `is_double()` / `is_float()` | Type queries |
| `is_string()` / `is_bytes()` / `is_bool()` | Type queries |
| `is_bool_true()` / `is_bool_false()` / `is_null()` / `is_undef()` | Literal queries |
| `is_map()` / `is_array()` / `is_tag()` | Container queries |
| `tag_number()` | Outermost tag number (257 for binary MIME; `nullopt` when untagged) |
| `operator[](std::string_view)` | Chain into nested map by key |
| `operator[](int64_t)` | Chain into nested map by integer key |

Float-to-integer conversion in `get_int64()` / `get_uint64()` uses a saturating rule: finite in-range values are rounded half away from zero; `NaN` becomes 0; `+/-Inf` and out-of-range values saturate to the target type's bounds. `get_uint64()` wraps negative values that fit in `int64_t` and maps values below `INT64_MIN` to 0.

Tagged `as_*()` getters enforce the same type/tag rules in the prefetch cache, the array path, and the lazy path. The default is `tag_requirement::must_be_tag`; pass `optional_tag` or `must_not_be_tag` to accept the untagged content type, and add `allow_additional` to permit extra outer tags. Exception: `as_decimal_fraction()` / `as_bigfloat()` only accept the tagged structured types — an untagged two-element array is not valid content for them (all tag requirements reject it). `as_uuid()` requires tag 37 and exactly 16 bytes. `as_mime_data()` reports `is_binary = true` for tag 257 and `false` for tag 36.

#### `array_scope` — returned by `dec.array()`
| Method | Description |
|--------|-------------|
| `done()` | Check if all items consumed; throws `hit_end` on truncated input |
| `next()` | Read next item; returns `item_proxy` |
| `size()` | Total item count; 0 while an indefinite array is not fully traversed |
| `size_known()` | Whether `size()` is a reliable total |
| `is_indefinite()` | Whether this is an indefinite-length array |
| `consumed()` | Items consumed so far |

---

### Type System

#### `cbor_type` enum
```cpp
enum class cbor_type : uint8_t {
    none, any,
    int64, uint64, array, map, byte_string, text_string,
    pos_bignum, neg_bignum,
    date_string, date_epoch,
    unknown_simple, decimal_fraction, decimal_fraction_pos_bignum,
    decimal_fraction_neg_bignum, bigfloat, bigfloat_pos_bignum,
    bigfloat_neg_bignum,
    false_v, true_v, null_v, undef_v,
    float_v, double_v, map_as_array, wrapped_cbor,
    uri, base64url, base64, regex, mime, uuid,
    wrapped_cbor_sequence, binary_mime, days_string, days_epoch,
};
```

#### `decoded_item` struct
```cpp
struct decoded_item {
    cbor_type type;
    cbor_type label_type;
    union { int64_t int64_val; uint64_t uint64_val; double double_val;
            float float_val; bool bool_val; const_byte_span bytes;
            std::string_view text; exp_and_mantissa exp_mantissa;
            epoch_date epoch_date_val; int64_t epoch_days; uint8_t simple_val; } value;
    union { std::string_view text_label; int64_t int64_label; uint64_t uint64_label; } label;
    uint8_t nesting_level, next_nesting_level;
    bool data_allocated, label_allocated;
};
```

`label.text_label` / `label.int64_label` / `label.uint64_label` is populated
according to `label_type`. Unknown simple values use `value.simple_val`;
`date_epoch` values fill `value.epoch_date_val` with both whole seconds and the
fractional part.

#### Spans
```cpp
struct byte_span       { uint8_t* ptr;       size_t len; };  // mutable
struct const_byte_span { const uint8_t* ptr; size_t len; };  // immutable
```

---

## Error Handling

Encoding errors throw `qcborpp::error` (derived from `std::runtime_error`):
```cpp
try {
    auto data = enc.finish();
} catch (const qcborpp::error& e) {
    // e.code() returns errc
    // e.what() returns description
}
```

Decoding `finish()` returns `std::error_code`:
```cpp
auto ec = dec.finish();
if (ec) {
    // ec.message() returns description
}
```

---

## Building Tests

Tests use Catch2 and auto-fetch QCBOR via CMake FetchContent:

```bash
cmake -S . -B build -DQCBORPP_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

`QCBORPP_BUILD_TESTS` defaults to `ON` for a standalone top-level build and
`OFF` when qcborpp is added with `add_subdirectory()`. Tests honor the parent's
`QCBOR_OPT_DISABLE_FLOAT_HW_USE` and `BUILD_QCBOR_TEST` settings instead of
overwriting them; because the suite uses floating-point date conversions, a
hardware-float-disabled QCBOR (`QCBOR_OPT_DISABLE_FLOAT_HW_USE=ON`) makes the
tests configure fail with an explicit error. A C compiler is required when tests
are enabled (QCBOR is compiled as C). Network access to GitHub is required for
the initial build.

Benchmarks are opt-in and are not registered with CTest. Build the
`qcborpp_bench` target and run the binary directly with the `[bench]` tag
(multi-config generators place it under the configuration subdirectory):

```bash
cmake --build build --target qcborpp_bench
./build/tests/qcborpp_bench "[bench]"
```

---

## License

BSD 3-Clause. See [LICENSE](LICENSE).
