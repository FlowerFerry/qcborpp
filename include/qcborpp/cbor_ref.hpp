/*
 * qcborpp/cbor_ref.hpp -- Lightweight value wrapper for initializer-list encoding
 *
 * cbor_ref is a tagged-union type that represents a single CBOR value
 * (scalar, array, map) as a compile-time initializer-list element.
 * At runtime, it is consumed by encoder constructors to directly write
 * CBOR data -- no intermediate json tree is built.
 *
 * Ownership model for nested lists:
 *   A cbor_ref constructed from std::initializer_list deep-copies the
 *   elements into a std::shared_ptr<const std::vector<cbor_ref>>.
 *   This ensures the data outlives the initializer_list's temporary
 *   backing array. The shared_ptr is shared among copies/moves of the
 *   cbor_ref, making factory returns (arr/map/imap) safe.
 *
 * Copyright (c) 2024
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef QCBORPP_CBOR_REF_HPP
#define QCBORPP_CBOR_REF_HPP

#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <vector>

#include "qcborpp/types.hpp"
#include "qcborpp/error.hpp"
#include "qcborpp/uuid.hpp"

namespace qcborpp {

template<typename Enc> class basic_map_builder;
class cbor_ref;

namespace detail {

// ── Shared scalar conversions and semantic tag numbers ────────────────

inline int64_t date_epoch_seconds(
    std::chrono::system_clock::time_point tp) noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
        tp.time_since_epoch()).count();
}

template<typename Rep, typename Period>
inline int64_t duration_to_days(
    std::chrono::duration<Rep, Period> dur) noexcept {
    return static_cast<int64_t>(
        std::chrono::duration_cast<
            std::chrono::duration<int64_t, std::ratio<86400>>>(dur).count());
}

inline constexpr uint64_t kTagDateString   = 0;
inline constexpr uint64_t kTagDateEpoch    = 1;
inline constexpr uint64_t kTagPosBignum    = 2;
inline constexpr uint64_t kTagNegBignum    = 3;
inline constexpr uint64_t kTagDecimal      = 4;
inline constexpr uint64_t kTagBigfloat     = 5;
inline constexpr uint64_t kTagUri          = 32;
inline constexpr uint64_t kTagB64Url       = 33;
inline constexpr uint64_t kTagB64          = 34;
inline constexpr uint64_t kTagRegex        = 35;
inline constexpr uint64_t kTagMime         = 36;
inline constexpr uint64_t kTagUuid         = 37;
inline constexpr uint64_t kTagDaysEpoch    = 100;
inline constexpr uint64_t kTagDaysString   = 1004;

// ── Shared semantic-value writers ─────────────────────────────────────
// Writer must provide:
//   add_tag(uint64_t), add_int64(int64_t), add_text(std::string_view),
//   add_bytes(const_byte_span), open_array(), close_array().
// Static/dynamic encoders keep their own storage; only the serialization
// rules (tag numbers, ordering, conversions) live here.

template<typename Writer>
inline void write_tagged_text(Writer& w, uint64_t tag,
                              std::string_view text, bool as_tag) {
    if (as_tag) w.add_tag(tag);
    w.add_text(text);
}

template<typename Writer>
inline void write_tagged_bytes(Writer& w, uint64_t tag,
                               const_byte_span bytes, bool as_tag) {
    if (as_tag) w.add_tag(tag);
    w.add_bytes(bytes);
}

template<typename Writer>
inline void write_date_epoch(Writer& w, int64_t sec, bool as_tag) {
    if (as_tag) w.add_tag(kTagDateEpoch);
    w.add_int64(sec);
}

template<typename Writer>
inline void write_date(Writer& w,
                       std::chrono::system_clock::time_point tp,
                       bool as_tag) {
    write_date_epoch(w, date_epoch_seconds(tp), as_tag);
}

template<typename Writer>
inline void write_days_epoch(Writer& w, int64_t days, bool as_tag) {
    if (as_tag) w.add_tag(kTagDaysEpoch);
    w.add_int64(days);
}

template<typename Writer, typename Rep, typename Period>
inline void write_days(Writer& w, std::chrono::duration<Rep, Period> dur,
                       bool as_tag) {
    write_days_epoch(w, duration_to_days(dur), as_tag);
}

template<typename Writer>
inline void write_date_string(Writer& w, std::string_view date, bool as_tag) {
    write_tagged_text(w, kTagDateString, date, as_tag);
}

template<typename Writer>
inline void write_days_string(Writer& w, std::string_view date, bool as_tag) {
    write_tagged_text(w, kTagDaysString, date, as_tag);
}

template<typename Writer>
inline void write_bignum_positive(Writer& w, const_byte_span bytes,
                                  bool as_tag) {
    write_tagged_bytes(w, kTagPosBignum, bytes, as_tag);
}

template<typename Writer>
inline void write_bignum_negative(Writer& w, const_byte_span bytes,
                                  bool as_tag) {
    write_tagged_bytes(w, kTagNegBignum, bytes, as_tag);
}

template<typename Writer>
inline void write_decimal_fraction(Writer& w, int64_t mantissa,
                                   int64_t exp10, bool as_tag) {
    if (as_tag) w.add_tag(kTagDecimal);
    w.open_array();
    w.add_int64(exp10);
    w.add_int64(mantissa);
    w.close_array();
}

template<typename Writer>
inline void write_decimal_fraction_bignum(Writer& w, const_byte_span mantissa,
                                          bool is_neg, int64_t exp10,
                                          bool as_tag) {
    if (as_tag) w.add_tag(kTagDecimal);
    w.open_array();
    w.add_int64(exp10);
    w.add_tag(is_neg ? kTagNegBignum : kTagPosBignum);
    w.add_bytes(mantissa);
    w.close_array();
}

template<typename Writer>
inline void write_bigfloat(Writer& w, int64_t mantissa,
                           int64_t exp2, bool as_tag) {
    if (as_tag) w.add_tag(kTagBigfloat);
    w.open_array();
    w.add_int64(exp2);
    w.add_int64(mantissa);
    w.close_array();
}

template<typename Writer>
inline void write_bigfloat_bignum(Writer& w, const_byte_span mantissa,
                                  bool is_neg, int64_t exp2, bool as_tag) {
    if (as_tag) w.add_tag(kTagBigfloat);
    w.open_array();
    w.add_int64(exp2);
    w.add_tag(is_neg ? kTagNegBignum : kTagPosBignum);
    w.add_bytes(mantissa);
    w.close_array();
}

template<typename Writer>
inline void write_uri(Writer& w, std::string_view uri, bool as_tag) {
    write_tagged_text(w, kTagUri, uri, as_tag);
}

template<typename Writer>
inline void write_b64_text(Writer& w, std::string_view b64, bool as_tag) {
    write_tagged_text(w, kTagB64, b64, as_tag);
}

template<typename Writer>
inline void write_b64url_text(Writer& w, std::string_view b64url, bool as_tag) {
    write_tagged_text(w, kTagB64Url, b64url, as_tag);
}

template<typename Writer>
inline void write_regex(Writer& w, std::string_view regex, bool as_tag) {
    write_tagged_text(w, kTagRegex, regex, as_tag);
}

template<typename Writer>
inline void write_mime_data(Writer& w, std::string_view data, bool as_tag) {
    write_tagged_text(w, kTagMime, data, as_tag);
}

template<typename Writer>
inline void write_binary_uuid(Writer& w, const_byte_span uuid, bool as_tag) {
    if (uuid.size() != 16)
        throw error(errc::unexpected_type);
    write_tagged_bytes(w, kTagUuid, uuid, as_tag);
}

template<typename Writer>
inline void write_text_uuid(Writer& w, std::string_view text, bool as_tag) {
    uint8_t bytes[16];
    if (!parse_uuid_text(text, bytes))
        throw error(errc::unexpected_type);
    write_tagged_bytes(w, kTagUuid, const_byte_span{bytes, sizeof(bytes)},
                       as_tag);
}

// ── Shared cbor_ref traversal ─────────────────────────────────────────

inline bool is_map_list(const cbor_ref* items, size_t count) noexcept;

template<typename Writer>
void write_cbor_ref(Writer& writer, const cbor_ref& ref);

} // namespace detail

// ............................................................................
// cbor_ref -- lightweight value wrapper for initializer-list encoding
// ............................................................................

class cbor_ref {
    // encoder constructors need to inspect kind_ and list internals
    friend class encoder;
    friend class dynamic_encoder;
    template<typename Enc> friend class basic_map_builder;
    friend bool detail::is_map_list(const cbor_ref*, size_t) noexcept;
    template<typename Writer>
    friend void detail::write_cbor_ref(Writer&, const cbor_ref&);

    // factory functions need to write kind_
    friend cbor_ref arr(std::initializer_list<cbor_ref>);
    friend cbor_ref map(std::initializer_list<cbor_ref>);
    friend cbor_ref imap(std::initializer_list<cbor_ref>);

public:
    // ── kind enum ──────────────────────────────────────────────────────

    enum class kind : uint8_t {
        null_v,         // CBOR null
        bool_v,         // boolean
        int64_v,        // signed integer
        uint64_v,       // unsigned integer
        double_v,       // floating-point
        string_v,       // UTF-8 text (borrows data, not owning)
        bytes_v,        // byte string (borrows data, not owning)
        time_point_v,   // system_clock::time_point (epoch seconds)
        days_v,         // duration counted in days (epoch days)

        list_v,         // initializer_list -- inference at write time
        array_v,        // forced array (arr() factory)
        map_v,          // forced map with string keys (map() factory)
        imap_v,         // forced map with int keys   (imap() factory)
    };

    // ── constructors: scalars ──────────────────────────────────────────

    cbor_ref() noexcept                       : kind_(kind::null_v) {}
    cbor_ref(std::nullptr_t) noexcept         : kind_(kind::null_v) {}
    cbor_ref(bool v) noexcept                 : kind_(kind::bool_v),    b_(v) {}
    cbor_ref(int v) noexcept                  : kind_(kind::int64_v),   i64_(v) {}
    cbor_ref(unsigned v) noexcept             : kind_(kind::uint64_v),  u64_(v) {}
    cbor_ref(int64_t v) noexcept              : kind_(kind::int64_v),   i64_(v) {}
    cbor_ref(uint64_t v) noexcept             : kind_(kind::uint64_v),  u64_(v) {}
    cbor_ref(double v) noexcept               : kind_(kind::double_v),  d_(v) {}
    cbor_ref(float v) noexcept                : kind_(kind::double_v),  d_(v) {}
    cbor_ref(const char* s) noexcept          : kind_(kind::string_v)
        { str_ptr_ = s; str_len_ = std::strlen(s); }
    cbor_ref(std::string_view s) noexcept     : kind_(kind::string_v)
        { str_ptr_ = s.data(); str_len_ = s.size(); }
    cbor_ref(const_byte_span b) noexcept      : kind_(kind::bytes_v)
        { bytes_ptr_ = b.data(); bytes_len_ = b.size(); }

    cbor_ref(std::chrono::system_clock::time_point tp) noexcept
        : kind_(kind::time_point_v)
    {
        i64_ = detail::date_epoch_seconds(tp);
    }

    template<typename Rep, typename Period>
    cbor_ref(std::chrono::duration<Rep, Period> dur) noexcept
        : kind_(kind::days_v)
    {
        i64_ = detail::duration_to_days(dur);
    }

    // ── constructor: deferred inference (deep-copies the list) ──────────

    cbor_ref(std::initializer_list<cbor_ref> il)
        : kind_(kind::list_v)
        , list_elements_(std::make_shared<const std::vector<cbor_ref>>(il.begin(), il.end()))
    {}

    // ── accessors ─────────────────────────────────────────────────────

    kind get_kind() const noexcept { return kind_; }

    // ── list helpers (for encoder friend) ──────────────────────────────

    /** Number of child elements (valid for list/array/map/imap kinds). */
    size_t list_count() const noexcept { return list_elements_ ? list_elements_->size() : 0; }

    /** Reference to the child vector (valid for list/array/map/imap kinds). */
    const std::vector<cbor_ref>& list_items() const noexcept {
        static const std::vector<cbor_ref> empty;
        return list_elements_ ? *list_elements_ : empty;
    }

    /** Const pointer to children, for iterator-style access. */
    const cbor_ref* list_data() const noexcept {
        return list_elements_ ? list_elements_->data() : nullptr;
    }

private:
    // ── scalar storage (flat struct; union avoided for shared_ptr dtor) ──

    kind        kind_ = kind::null_v;

    // Scalars
    bool        b_      = false;
    int64_t     i64_    = 0;
    uint64_t    u64_    = 0;
    double      d_      = 0.0;

    // Non-owning string / bytes references
    const char*     str_ptr_   = nullptr;
    size_t          str_len_   = 0;
    const uint8_t*  bytes_ptr_ = nullptr;
    size_t          bytes_len_ = 0;

    // Owning nested-list storage (shared across copies)
    std::shared_ptr<const std::vector<cbor_ref>> list_elements_;
};

// ............................................................................
// Factory functions -- override inference
// ............................................................................

namespace detail {

/** True when p is a valid pair for a forced map. */
inline bool valid_forced_map_pair(const cbor_ref& p, bool int_keys) noexcept {
    if (p.get_kind() != cbor_ref::kind::list_v || p.list_count() != 2)
        return false;
    const cbor_ref* items = p.list_data();
    const auto key_kind = items[0].get_kind();
    if (int_keys)
        return key_kind == cbor_ref::kind::int64_v ||
               key_kind == cbor_ref::kind::uint64_v;
    return true; // general map(): any key type is legal CBOR
}

inline void validate_forced_map(std::initializer_list<cbor_ref> il,
                                bool int_keys) {
    for (const auto& p : il) {
        if (!valid_forced_map_pair(p, int_keys))
            throw error(errc::unexpected_type,
                        int_keys
                            ? "imap() requires 2-element {integer, value} pairs"
                            : "map() requires 2-element {key, value} pairs");
    }
}

inline void validate_forced_map(const cbor_ref& ref, bool int_keys) {
    for (size_t i = 0; i < ref.list_count(); ++i) {
        if (!valid_forced_map_pair(ref.list_data()[i], int_keys))
            throw error(errc::unexpected_type,
                        int_keys
                            ? "imap() requires 2-element {integer, value} pairs"
                            : "map() requires 2-element {key, value} pairs");
    }
}

/** Validate every top-level initializer-list element is a 2-element pair. */
inline void validate_init_list_top_level(std::initializer_list<cbor_ref> init,
                                         const char* error_message) {
    for (const auto& elem : init) {
        if (!valid_forced_map_pair(elem, false))
            throw error(errc::close_mismatch,
                        error_message != nullptr
                            ? error_message
                            : "initializer_list: top-level elements must be "
                              "{key, value} pairs");
    }
}

/** Determine whether a list of cbor_ref elements forms a map
 *  (all are 2-element [string, value] pairs).
 *  @return false for empty lists (empty state is handled by the caller). */
inline bool is_map_list(const cbor_ref* items, size_t count) noexcept {
    if (count == 0) return false;
    for (size_t i = 0; i < count; ++i) {
        if (items[i].kind_ != cbor_ref::kind::list_v
            || items[i].list_count() != 2
            || items[i].list_data()[0].kind_ != cbor_ref::kind::string_v)
            return false;
    }
    return true;
}

/** Write any cbor_ref tree through the encoder's public add/open/close API. */
template<typename Writer>
inline void write_cbor_ref(Writer& writer, const cbor_ref& ref) {
    switch (ref.kind_) {
    case cbor_ref::kind::null_v:       writer.add_null(); break;
    case cbor_ref::kind::bool_v:       writer.add_bool(ref.b_); break;
    case cbor_ref::kind::int64_v:      writer.add_int64(ref.i64_); break;
    case cbor_ref::kind::uint64_v:     writer.add_uint64(ref.u64_); break;
    case cbor_ref::kind::double_v:     writer.add_double(ref.d_); break;
    case cbor_ref::kind::string_v:
        writer.add_text(std::string_view(ref.str_ptr_, ref.str_len_));
        break;
    case cbor_ref::kind::bytes_v:
        writer.add_bytes(const_byte_span{ref.bytes_ptr_, ref.bytes_len_});
        break;
    case cbor_ref::kind::time_point_v:
        write_date_epoch(writer, ref.i64_, true);
        break;
    case cbor_ref::kind::days_v:
        write_days_epoch(writer, ref.i64_, true);
        break;

    // ── deferred inference: list_v ──
    case cbor_ref::kind::list_v: {
        auto* items = ref.list_data();
        auto  count = ref.list_count();
        if (is_map_list(items, count)) {
            writer.open_map();
            for (size_t i = 0; i < count; ++i) {
                auto& pair = items[i];
                write_cbor_ref(writer, pair.list_data()[0]);
                write_cbor_ref(writer, pair.list_data()[1]);
            }
            writer.close_map();
        } else {
            writer.open_array();
            for (size_t i = 0; i < count; ++i)
                write_cbor_ref(writer, items[i]);
            writer.close_array();
        }
        break;
    }

    // ── forced collection types ──
    case cbor_ref::kind::array_v: {
        auto* items = ref.list_data();
        auto  count = ref.list_count();
        writer.open_array();
        for (size_t i = 0; i < count; ++i)
            write_cbor_ref(writer, items[i]);
        writer.close_array();
        break;
    }
    case cbor_ref::kind::map_v: {
        auto* items = ref.list_data();
        auto  count = ref.list_count();
        validate_forced_map(ref, false);
        writer.open_map();
        for (size_t i = 0; i < count; ++i) {
            auto& pair = items[i];
            write_cbor_ref(writer, pair.list_data()[0]);
            write_cbor_ref(writer, pair.list_data()[1]);
        }
        writer.close_map();
        break;
    }
    case cbor_ref::kind::imap_v: {
        auto* items = ref.list_data();
        auto  count = ref.list_count();
        validate_forced_map(ref, true);
        writer.open_map();
        for (size_t i = 0; i < count; ++i) {
            auto& pair = items[i];
            write_cbor_ref(writer, pair.list_data()[0]);
            write_cbor_ref(writer, pair.list_data()[1]);
        }
        writer.close_map();
        break;
    }
    }
}

} // namespace detail

/** Force an initializer_list to encode as a CBOR array. */
inline cbor_ref arr(std::initializer_list<cbor_ref> il) {
    cbor_ref r(il);
    r.kind_ = cbor_ref::kind::array_v;
    return r;
}

/** Force an initializer_list to encode as a CBOR map (any key type). */
inline cbor_ref map(std::initializer_list<cbor_ref> il) {
    detail::validate_forced_map(il, false);
    cbor_ref r(il);
    r.kind_ = cbor_ref::kind::map_v;
    return r;
}

/** Force an initializer_list to encode as a CBOR map (integer keys). */
inline cbor_ref imap(std::initializer_list<cbor_ref> il) {
    detail::validate_forced_map(il, true);
    cbor_ref r(il);
    r.kind_ = cbor_ref::kind::imap_v;
    return r;
}

} // namespace qcborpp

#endif // QCBORPP_CBOR_REF_HPP
