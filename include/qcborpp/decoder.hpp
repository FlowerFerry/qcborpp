/*
 * qcborpp/decoder.hpp -- C++ decoder wrapping QCBOR C decode API
 *
 * Copyright (c) 2024
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef QCBORPP_DECODER_HPP
#define QCBORPP_DECODER_HPP

#include "qcborpp/error.hpp"
#include "qcborpp/types.hpp"
#include "qcbor/qcbor_decode.h"
#include "qcbor/qcbor_spiffy_decode.h"
#include <cstring>
#include <functional>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <optional>
#include <variant>
#include <cmath>
#include <limits>
#include <initializer_list>
#include <memory>

namespace qcborpp {

static_assert(QCBOR_MAX_TAGS_PER_ITEM <= 4,
              "decoded_item::uTags is sized for QCBOR's maximum tag nesting");

// Forward declarations
class decoder;
class map_scope;
class array_scope;
class item_proxy;

// ============================================================================
// decoder
// ============================================================================

class decoder {
    friend class map_scope;
    friend class array_scope;
    friend class item_proxy;

    QCBORDecodeContext ctx_{};
    bool               top_set_   = false;
    bool               top_map_   = false;
    int                map_depth_  = 0;
    int                array_depth_ = 0;
    int64_t            array_count_ = 0;
    bool               array_indefinite_ = false;
    bool               finished_  = false;
    bool               force_prefetch_ = true;
    bool               map_auto_rewind_ = true;
    bool               duplicate_keys_seen_ = false;
    uint8_t            first_byte_ = 0;

    // Each entered map/array level receives a unique scope id. Proxies record
    // the id of the scope that created them; operations that need the QCBOR
    // cursor are rejected unless that id is the innermost active level.
    using scope_id = uint64_t;
    static constexpr scope_id invalid_scope_id = 0;
    scope_id              next_scope_id_ = 0;
    std::vector<scope_id> scope_stack_;

    scope_id push_scope() {
        const scope_id id = ++next_scope_id_;
        scope_stack_.push_back(id);
        return id;
    }
    void pop_scope() noexcept {
        if (!scope_stack_.empty()) {
            array_states_.erase(scope_stack_.back());
            scope_stack_.pop_back();
        }
    }
    scope_id current_scope_id() const noexcept {
        return scope_stack_.empty() ? invalid_scope_id : scope_stack_.back();
    }
    bool is_current_scope(scope_id id) const noexcept {
        return id != invalid_scope_id && current_scope_id() == id;
    }
    void require_current_scope(scope_id id) const {
        if (!is_current_scope(id))
            throw error(errc::map_not_entered,
                        "scope is no longer the active decode scope");
    }

    // One entered map level. It exits the map in its destructor, so a chain of
    // item_proxy temporaries unwinds in reverse order.
    struct entered_map_token {
        decoder* dec = nullptr;
        scope_id id  = invalid_scope_id;
        bool     exited = false;

        entered_map_token(decoder& d, scope_id sid) noexcept
            : dec(&d), id(sid) {}
        ~entered_map_token();
    };

    // A chained proxy owns the levels it entered through this linked segment
    // chain. The token is declared after parent so it is destroyed first:
    // child level exits, then the parent segment is released.
    struct chain_segment {
        std::shared_ptr<chain_segment>    parent;
        std::shared_ptr<entered_map_token> token;

        chain_segment(std::shared_ptr<chain_segment> p, decoder& d, scope_id sid)
            : parent(std::move(p)), token(std::make_shared<entered_map_token>(d, sid)) {}
    };

    // State shared between an array_scope and the bare container proxy that
    // array_scope::next() hands out. The container header stays pending in
    // the decode stream (not consumed by next()); the proxy records the kind
    // and cursor offset of that header and may enter it exactly once.
    struct container_proxy_state {
        cbor_type type     = cbor_type::none;  ///< Container kind peeked by next().
        size_t    offset   = 0;                ///< Cursor offset of the header.
        bool      pending  = true;             ///< Not yet entered.
        bool      consumed = false;            ///< Entered successfully.
    };

    // Traversal state of a live array_scope. Shared with the decoder's scope
    // registry so an in-scope rewind() can restart the innermost array's
    // counting without reaching into the array_scope object (which may move).
    struct array_traversal_state {
        bool     indefinite = false;  ///< Indefinite-length array.
        bool     size_known = false;  ///< True when count is a reliable total.
        size_t   declared   = 0;      ///< Definite-length header count.
        size_t   count      = 0;      ///< Value exposed by array_scope::size().
        size_t   consumed   = 0;      ///< Items handed out by next().
        size_t   nesting_index = 0;   ///< QCBOR nesting level of this array.
        std::shared_ptr<container_proxy_state> pending;  ///< Last container proxy.
    };

    std::unordered_map<scope_id, std::shared_ptr<array_traversal_state>>
        array_states_;

    // Create and register the traversal state for a freshly entered array
    // scope. Called by the array_scope constructor while array_count_ /
    // array_indefinite_ still describe that array.
    std::shared_ptr<array_traversal_state> register_array_state(scope_id sid) {
        auto st = std::make_shared<array_traversal_state>();
        st->indefinite = array_indefinite_;
        st->size_known = !array_indefinite_;
        st->declared   = array_indefinite_ ? 0 : static_cast<size_t>(array_count_);
        st->count      = st->declared;
        const auto& nesting = ctx_.nesting;
        if (nesting.pCurrent != nullptr)
            st->nesting_index =
                static_cast<size_t>(nesting.pCurrent - nesting.pLevels);
        array_states_.emplace(sid, st);
        return st;
    }

    // QCBOR rewind inside a bounded array positions the cursor right after the
    // array header and resets its count cursor. Mirror that in the wrapper:
    // restart consumed/size accounting and invalidate any container proxy
    // that still pointed into the pre-rewind pass.
    static void reset_array_state(array_traversal_state& st) noexcept {
        if (st.pending) {
            st.pending->pending = false;
            st.pending->consumed = true;
            st.pending.reset();
        }
        st.consumed = 0;
        st.size_known = !st.indefinite;
        st.count = st.indefinite ? 0 : st.declared;
    }

    void check_err() {
        auto e = QCBORDecode_GetError(&ctx_);
        if (e != QCBOR_SUCCESS)
            throw error(static_cast<errc>(e));
    }

    void clear_error() noexcept { ctx_.uLastError = QCBOR_SUCCESS; }

    [[noreturn]] void raise_type_error() {
        if (ctx_.uLastError != QCBOR_SUCCESS)
            check_err();
        throw error(errc::unexpected_type);
    }

    [[noreturn]] void raise_label_not_found() {
        if (ctx_.uLastError != QCBOR_SUCCESS)
            check_err();
        throw error(errc::label_not_found);
    }

    // Rewind the bounded map cursor after a Spiffy lookup, then check errors.
    // Recoverable lookup errors (missing key / type mismatch) are rewound so
    // the next lookup works; hard decode errors are left in uLastError so
    // finish() and error_state() still report them.
    //
    // Shared classification for every lookup/entry/batch path. Applies the
    // recovery policy to the current QCBOR error state and returns the code
    // (QCBOR_SUCCESS when the state is clean):
    //  - SUCCESS: rewind the bounded map (when auto-rewind is enabled).
    //  - LABEL_NOT_FOUND / UNEXPECTED_TYPE: recoverable; rewind when enabled,
    //    which also clears uLastError.
    //  - DUPLICATE_LABEL: record duplicate_keys_seen_ so error_state()/finish()
    //    keep reporting it, then recover like the other lookup errors.
    //  - anything else: hard error, left in uLastError (sticky).
    uint8_t classify_lookup_error() {
        const uint8_t err = ctx_.uLastError;
        if (err == QCBOR_SUCCESS) {
            if (map_auto_rewind_ && map_depth_ > 0)
                QCBORDecode_Rewind(&ctx_);
            return QCBOR_SUCCESS;
        }
        if (err == QCBOR_ERR_DUPLICATE_LABEL)
            duplicate_keys_seen_ = true;
        const bool recoverable =
            err == QCBOR_ERR_LABEL_NOT_FOUND ||
            err == QCBOR_ERR_UNEXPECTED_TYPE ||
            err == QCBOR_ERR_DUPLICATE_LABEL;
        if (recoverable && map_auto_rewind_ && map_depth_ > 0)
            QCBORDecode_Rewind(&ctx_);   // also clears uLastError
        return err;
    }

    // Classify with classify_lookup_error() and throw the resulting code, or
    // return normally after a successful rewind.
    void auto_rewind_check() {
        const uint8_t err = classify_lookup_error();
        if (err != QCBOR_SUCCESS)
            throw error(static_cast<errc>(err));
    }

    scope_id enter_map() {
        QCBORDecode_EnterMap(&ctx_, nullptr);
        check_err();
        ++map_depth_;
        return push_scope();
    }
    void exit_container(void (*exit_fn)(QCBORDecodeContext*)) {
        // VGetNext may have set uLastError to NO_MORE_ITEMS.
        // Clear it so the bounded exit can proceed.
        if (ctx_.uLastError == QCBOR_ERR_NO_MORE_ITEMS || ctx_.uLastError == QCBOR_ERR_HIT_END)
            ctx_.uLastError = QCBOR_SUCCESS;

        // QCBOR 1.2 consumes an indefinite parent's break on child exit
        // without marking the parent complete. Cache the child's end using
        // the same empty search that ExitMap/ExitArray would otherwise run.
        // Only a byte consumed *past* that end is the parent's break.
        uint16_t* parent_cursor = nullptr;
        if (array_depth_ > 0 && scope_stack_.size() > 1) {
            auto parent = array_states_.find(scope_stack_[scope_stack_.size() - 2]);
            if (parent != array_states_.end() && parent->second->indefinite) {
                auto& level = ctx_.nesting.pLevels[parent->second->nesting_index];
                parent_cursor = &level.u.ma.uCountCursor;
                if (ctx_.uMapEndOffsetCache == QCBOR_MAP_OFFSET_CACHE_INVALID) {
                    QCBORItem sentinel{};
                    QCBORDecode_GetItemsInMap(&ctx_, &sentinel);
                    check_err();
                }
            }
        }
        const auto child_end = ctx_.uMapEndOffsetCache;
        exit_fn(&ctx_);
        check_err();
        if (parent_cursor && UsefulInputBuf_Tell(&ctx_.InBuf) == child_end + 1)
            *parent_cursor = 0;
        pop_scope();
    }
    void exit_map() {
        exit_container(QCBORDecode_ExitMap);
        --map_depth_;
    }
    scope_id enter_array() {
        QCBORItem item;
        QCBORDecode_EnterArray(&ctx_, &item);
        check_err();
        ++array_depth_;
        array_count_ = item.val.uCount;
        array_indefinite_ = (array_count_ == UINT16_MAX);
        return push_scope();
    }
    void exit_array() {
        exit_container(QCBORDecode_ExitArray);
        --array_depth_;
    }

public:
    /**
     * @brief  Construct a decoder from CBOR bytes.
     *
     * @param data  The encoded CBOR byte span.
     * @param mode  Decoding mode (normal, map_strings_only, or map_as_array).
     */
    explicit decoder(const_byte_span data, decode_mode mode = decode_mode::normal) {
        QCBORDecode_Init(&ctx_,
                         UsefulBufC{const_cast<uint8_t*>(data.data()), data.size()},
                         static_cast<QCBORDecodeMode>(mode));
        if (!data.empty()) first_byte_ = data[0];
    }

    decoder(const decoder&) = delete;
    decoder& operator=(const decoder&) = delete;

    ~decoder() {
        if (!finished_)
            finish();
    }

    /**
     * @brief  Enter the top-level CBOR map for label-based access.
     * @return A map_scope for keyed lookup.
     * @throws error if the top-level structure is not a map.
     */
    map_scope map();

    /**
     * @brief  Enter the top-level CBOR array for sequential access.
     * @return An array_scope for item iteration.
     * @throws error if the top-level structure is not an array.
     */
    array_scope array();

    /**
     * @brief  Check whether the top-level item is a map.
     *
     * Inspects the CBOR initial byte (without consuming it) when not yet
     * entered; after map() or array() is called, returns the actual type.
     *
     * @return true if the top-level structure is a CBOR map.
     */
    bool is_map()   const noexcept {
        if (top_set_) return top_map_;
        return first_byte_ != 0 && ((first_byte_ >> 5) & 0x07) == 5;
    }

    /**
     * @brief  Check whether the top-level item is an array.
     * @return true if the top-level structure is a CBOR array.
     */
    bool is_array() const noexcept {
        if (top_set_) return !top_map_;
        return first_byte_ != 0 && ((first_byte_ >> 5) & 0x07) == 4;
    }

    /**
     * @brief  Set whether map() and as_map() should force a full prefetch.
     *
     * When true (default), every map scope automatically prefetches all
     * entries — optimal for multi-key lookups. When false, prefetch is
     * on-demand: operator[] uses lazy single-key resolution, and only
     * contains/size/for_each trigger prefetch.
     *
     * @return *this for chaining.
     */
    decoder& set_force_prefetch(bool enable) noexcept {
        force_prefetch_ = enable;
        return *this;
    }

    /** @brief Returns current force_prefetch setting. */
    bool force_prefetch() const noexcept { return force_prefetch_; }

    /**
     * @brief  Enable or disable automatic map rewind after each label lookup.
     *
     * When true (default), every m["key"] or m[42] access automatically
     * rewinds the bounded-map cursor so subsequent lookups start from the
     * beginning — safe "random access" semantics even without prefetch.
     * When false, lookups consume the map cursor sequentially, which is
     * faster for known-ordered access patterns but fragile for random access.
     *
     * Has no effect when force_prefetch is true (cached lookups never touch
     * the Spiffy cursor).
     *
     * @return *this for chaining.
     */
    decoder& set_map_auto_rewind(bool enable) noexcept {
        map_auto_rewind_ = enable;
        return *this;
    }

    /** @brief Returns current map_auto_rewind setting. */
    bool map_auto_rewind() const noexcept { return map_auto_rewind_; }

    /**
     * @brief  Complete decoding and return the final status.
     *
     * After this call, the decoder is marked finished and cannot be used
     * further.
     *
     * @return A zero error_code on success, or a decode error.
     */
    std::error_code finish() {
        finished_ = true;
        QCBORError e = QCBORDecode_Finish(&ctx_);
        if (e != QCBOR_SUCCESS)
            return make_error_code(static_cast<errc>(e));
        if (duplicate_keys_seen_)
            return make_error_code(errc::duplicate_label);
        return {};
    }

    /**
     * @brief  Finish decoding and throw on error.
     *
     * Calls QCBORDecode_Finish. On success returns silently; on error
     * throws error with the corresponding errc.
     *
     * Equivalent to:
     * @code
     *   if (auto ec = dec.finish(); ec)
     *       throw error(static_cast<errc>(ec.value()));
     * @endcode
     *
     * After this call, the decoder is marked finished.
     *
     * @throws error  If the decoder has unconsumed data or is in an error
     *                state (extra bytes, unterminated container, etc.).
     */
    void finish_or_throw() {
        finished_ = true;
        QCBORError e = QCBORDecode_Finish(&ctx_);
        if (e != QCBOR_SUCCESS)
            throw error(static_cast<errc>(e));
        if (duplicate_keys_seen_)
            throw error(errc::duplicate_label);
    }

    /**
     * @brief  Return the current decoder error state without consuming data.
     * @return A zero error_code if no error has occurred.
     */
    std::error_code error_state() const noexcept {
        QCBORError e = QCBORDecode_GetError(
            const_cast<QCBORDecodeContext*>(&ctx_));
        if (e != QCBOR_SUCCESS)
            return make_error_code(static_cast<errc>(e));
        if (duplicate_keys_seen_)
            return make_error_code(errc::duplicate_label);
        return {};
    }

    /**
     * @brief  Rewind the decode cursor to the beginning.
     *
     * When scopes are still open, only the innermost bounded container is
     * rewound (like QCBORDecode_Rewind) and its traversal counters restart;
     * lazy label proxies taken before the rewind stay usable. A pending
     * container proxy from array_scope::next() is invalidated.
     *
     * After every scope has exited, the cursor returns to the start of the
     * input and the top-level entry state is restored so map()/array() can
     * enter the document again; proxies from the exited scopes stay invalid.
     */
    void rewind() {
        QCBORDecode_Rewind(&ctx_);
        check_err();
        if (scope_stack_.empty()) {
            top_set_ = false;
            top_map_ = false;
            array_count_ = 0;
            array_indefinite_ = false;
            return;
        }
        auto it = array_states_.find(current_scope_id());
        if (it != array_states_.end())
            reset_array_state(*it->second);
    }

    /**
     * @brief  Configure a memory pool for indefinite-length string allocation.
     *
     * Required when decoding indefinite-length text or byte strings.
     *
     * @param pool         Pre-allocated memory pool.
     * @param all_strings  If true, use pool for all strings (not just
     *                     indefinite-length ones).
     * @return A zero error_code on success.
     */
    std::error_code set_mem_pool(byte_span pool, bool all_strings = false) {
        QCBORError e = QCBORDecode_SetMemPool(
            &ctx_, UsefulBuf{pool.data(), pool.size()}, all_strings);
        return e == QCBOR_SUCCESS ? std::error_code{}
                                  : make_error_code(static_cast<errc>(e));
    }

    /**
     * @brief  Low-level: decode the next item (V version, error-tracked).
     *
     * The V variant uses QCBOR's internal error tracking (uLastError).
     * Use with check_err().
     *
     * @return The decoded item.
     */
    decoded_item v_get_next();

    /**
     * @brief  Low-level: peek at the next item without consuming it (V version).
     * @return The next item, without advancing the cursor.
     */
    decoded_item v_peek_next();

    /**
     * @brief  Low-level: decode the next item (raw, returns error explicitly).
     *
     * Unlike the V variant, returns the error via the QCBOR return value.
     * Throws on failure.
     *
     * @return The decoded item.
     * @throws error if decoding fails.
     */
    decoded_item get_next();

    /**
     * @brief  Specification for a single item to extract from a map.
     *
     * Used with get_items_in_map() to batch-decode multiple labeled items
     * in a single map traversal.
     */
    struct item_spec {
        int64_t     label_int    = 0;
        const char* label_str    = nullptr;
        cbor_type   type         = cbor_type::any;
        bool        is_int_label = false;
    };

    /**
     * @brief  Decode multiple labeled items from the current map in one pass.
     *
     * More efficient than individual operator[] lookups when many items are
     * needed from the same map.
     *
     * @param specs  List of items to look up (label + expected type).
     * @param out    Output vector populated in the same order as specs.
     * @return A zero error_code on success.
     */
    std::error_code get_items_in_map(const std::vector<item_spec>& specs,
                                      std::vector<decoded_item>& out);

    /**
     * @brief  Access the underlying QCBOR decode context (mutable).
     * @return Pointer to the raw QCBORDecodeContext.
     */
    QCBORDecodeContext*       raw_ctx()       noexcept { return &ctx_; }

    /**
     * @brief  Access the underlying QCBOR decode context (const).
     * @return Const pointer to the raw QCBORDecodeContext.
     */
    const QCBORDecodeContext* raw_ctx() const noexcept { return &ctx_; }

    /**
     * @brief  Check if the decoder is currently inside a map.
     * @return true if map_depth_ > 0.
     */
    bool in_map_state()   const noexcept { return map_depth_ > 0; }

    /**
     * @brief  Check if the decoder is currently inside an array.
     * @return true if array_depth_ > 0.
     */
    bool in_array_state() const noexcept { return array_depth_ > 0; }

    /**
     * @brief  Check if finish() has been called.
     * @return true once decoding is complete.
     */
    bool is_finished()    const noexcept { return finished_; }

private:
    static decoded_item convert_item(const QCBORItem& item);

    // Length-aware text-label lookup. QCBOR's InMapSZ APIs stop at NUL and
    // treat an empty label as no label; GetItemsInMap compares ptr+len.
    decoded_item lookup_text_item(std::string_view key);

    /** Implementation for get_items_in_map using native QCBORDecode_GetItemsInMap. */
    std::error_code impl_get_items_in_map(const std::vector<item_spec>& specs,
                                           std::vector<decoded_item>& out);

    /** Batch-decode labeled items from an already-entered map, querying in
     *  chunks of at most 64 specs so QCBOR v1.2's 64-bit found-item bitmap
     *  never sees an out-of-range shift. Errors are classified with
     *  classify_lookup_error() before returning. */
    std::error_code get_items_in_map_chunked(
            const std::vector<item_spec>& specs,
            std::vector<decoded_item>& out);

    /** Validate every batch spec: a spec must carry either an integer label
     *  or a non-null text label (an empty text string is valid). A label-less
     *  spec would leave QCBORItem::uLabelType at QCBOR_TYPE_NONE, which is
     *  QCBOR's end-of-list sentinel: MapSearch stops scanning there and
     *  returns every later spec untouched (success with fabricated zero
     *  values). Returns errc::unexpected_type for an invalid spec. */
    static std::error_code validate_item_specs(
            const std::vector<item_spec>& specs);

    /** Convert one validated item_spec into a zero-initialized QCBOR search
     *  entry (uDataType set to the requested type, label fields filled). */
    static void fill_spec_item(const item_spec& spec, QCBORItem& out);
};

inline decoder::entered_map_token::~entered_map_token() {
    if (!dec || exited || dec->finished_ || dec->map_depth_ <= 0)
        return;
    if (dec->current_scope_id() != id)
        return;
    exited = true;
    try { dec->exit_map(); } catch (...) {}
}

// ============================================================================
// map_scope -- returned by dec.map() and item_proxy::as_map()
// ============================================================================
//
// Auto-closing scope for label-based map access. Closes the map in the
// decoder on destruction unless moved from or manually exited.

class map_scope {
    friend class decoder;
    friend class item_proxy;

    /** Type-preserving integer label key: (QCBOR label type, raw bits). */
    struct int_label_key {
        uint8_t  type;
        uint64_t bits;
        bool operator==(const int_label_key& other) const noexcept {
            return type == other.type && bits == other.bits;
        }
    };

    struct int_label_key_hash {
        std::size_t operator()(const int_label_key& k) const noexcept {
            uint64_t x = k.bits ^
                (static_cast<uint64_t>(k.type) * 0x9e3779b97f4a7c15ULL);
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return static_cast<std::size_t>(x);
        }
    };

    decoder* dec_;
    decoder::scope_id scope_id_ = decoder::invalid_scope_id;
    bool     exited_ = false;
    /** Prefetch cache: label -> decoded_item, populated by prefetch(). */
    std::unordered_map<std::string, decoded_item> cache_;
    /** Prefetch cache: integer label -> decoded_item, populated by prefetch(). */
    std::vector<std::pair<int64_t, decoded_item>> int_cache_;
    /** Label type (INT64 or UINT64) for each int_cache_ entry. */
    std::vector<uint8_t> int_label_types_;
    /** Hash index (label type, raw bits) -> int_cache_ position. */
    std::unordered_map<int_label_key, size_t, int_label_key_hash> int_index_;
    /** Prefetch cache: byte-string label -> decoded_item (binary-safe). */
    std::unordered_map<std::string, decoded_item> byte_cache_;
    /** Text labels seen more than once during prefetch. */
    std::unordered_set<std::string> duplicate_text_keys_;
    /** Byte-string labels seen more than once during prefetch. */
    std::unordered_set<std::string> duplicate_byte_keys_;
    /** (label type, bits) seen more than once during prefetch. */
    std::unordered_set<int_label_key, int_label_key_hash> duplicate_int_keys_;
    bool prefetched_ = false;
    /** First hard QCBOR error seen during prefetch (0 = none). */
    uint8_t prefetch_error_ = QCBOR_SUCCESS;
    /** Entered parent levels owned by a chained item_proxy. */
    std::shared_ptr<decoder::chain_segment> parent_chain_;

    void rethrow_prefetch_error() const {
        if (prefetch_error_ != QCBOR_SUCCESS)
            throw error(static_cast<errc>(prefetch_error_));
    }

    bool has_duplicate_keys() const {
        return !duplicate_text_keys_.empty() || !duplicate_int_keys_.empty() ||
               !duplicate_byte_keys_.empty();
    }

    bool is_duplicate_text(const std::string& key) const {
        return duplicate_text_keys_.find(key) != duplicate_text_keys_.end();
    }

    bool is_duplicate_text(std::string_view key) const {
        return duplicate_text_keys_.find(std::string(key)) !=
               duplicate_text_keys_.end();
    }

    bool is_duplicate_int(int64_t key) const {
        return duplicate_int_keys_.find(
                   int_label_key{QCBOR_TYPE_INT64,
                                 static_cast<uint64_t>(key)}) !=
               duplicate_int_keys_.end();
    }

    const decoded_item* find_cached_int(int64_t key) const noexcept {
        auto it = int_index_.find(
            int_label_key{QCBOR_TYPE_INT64, static_cast<uint64_t>(key)});
        if (it == int_index_.end())
            return nullptr;
        return &int_cache_[it->second].second;
    }

    map_scope(decoder& d, decoder::scope_id sid) noexcept
        : dec_(&d), scope_id_(sid) {}

    map_scope(decoder& d, decoder::scope_id sid,
              std::shared_ptr<decoder::chain_segment> parent_chain) noexcept
        : dec_(&d), scope_id_(sid), parent_chain_(std::move(parent_chain)) {}

public:
    ~map_scope();
    map_scope(map_scope&& o) noexcept;
    map_scope& operator=(map_scope&& o) noexcept;

    map_scope(const map_scope&) = delete;
    map_scope& operator=(const map_scope&) = delete;

    /**
     * @brief  One-pass prefetch: decode every item in this map into a cache.
     *
     * After this call, operator[] hits are O(1) from cache.
     * Best for maps with many lookups (50+ items). For single-item lookups,
     * skip this and use operator[] directly.
     */
    void prefetch();

    /** Static callback for QCBORDecode_GetItemsInMapWithCallback. */
    static QCBORError prefetch_cb(void* ctx, const QCBORItem* item);

    /**
     * @brief  Look up an item by text label.
     *
     * If prefetch() was called, hits the O(1) cache. Otherwise, creates a
     * lazy item_proxy that resolves on first access.
     *
     * @param key  The text label (string_view).
     * @return An item_proxy bound to this label.
     */
    item_proxy operator[](std::string_view key) const;

    /**
     * @brief  Look up an item by integer label.
     * @param key  The integer label.
     * @return An item_proxy bound to this label.
     */
    item_proxy operator[](int64_t key) const;

    /**
     * @brief  Look up an item by int label.
     *
     * Delegates to the int64_t overload.
     *
     * @param key  Integer label (promoted to int64_t).
     * @return An item_proxy bound to this label.
     */
    item_proxy operator[](int key) const;

    /**
     * @brief  Look up key and return its value, or a default if not found.
     *
     * Syntax sugar: m.get_or("port", 8080) instead of m["port"].get_or(8080).
     * For string keys, auto-prefetches if needed, then returns the cached
     * value if the key exists, otherwise returns the provided default.
     *
     * @tparam T  Default value type (must match one of the get_or overloads).
     * @param  key    The string key to look up.
     * @param  def    Default value returned when key is absent.
     * @return The value associated with key, or def.  The type follows the
     *         item_proxy::get_or overload selected for def (int64_t for an
     *         int default, std::string_view for a const char* or
     *         std::string_view default).
     */
    /** @copydoc get_or(std::string_view,T) const */
    template<typename T>
    auto get_or(std::string_view key, T def) const;

    /** @copydoc get_or(std::string_view,T) const */
    template<typename T>
    auto get_or(int64_t key, T def) const;

    /** @copydoc try_get(std::string_view) const */
    template<typename T>
    std::optional<T> try_get(std::string_view key) const;

    /** @copydoc try_get(std::string_view) const */
    template<typename T>
    std::optional<T> try_get(int64_t key) const;

    /**
     * @brief  Check whether a key exists in this map.
     *
     * Auto-prefetches if not already prefetched, then checks the cache.
     * Does not advance the decoder cursor — safe to call between other
     * map operations.
     *
     * @param key  The text label to look up.
     * @return true if the key exists.
     */
    bool contains(std::string_view key);

    /**
     * @brief  Check whether an integer key exists in this map.
     *
     * Auto-prefetches if not already prefetched.
     *
     * @param key  The integer label to look up.
     * @return true if the key exists.
     */
    bool contains(int64_t key);

    /**
     * @brief  Find an item by text label, without type conversion.
     *
     * Returns an item_proxy if the key exists, or std::nullopt if it does
     * not.  Unlike operator[], find() never throws on missing keys and
     * separates "key not found" from "type mismatch" — the caller
     * decides how to handle the returned item_proxy.
     *
     * Auto-prefetches if not already prefetched, then checks the cache.
     * The returned item_proxy shares the map_scope's lifetime.
     *
     * @param key  The text label to look up.
     * @return std::optional<item_proxy> — present iff the key exists.
     */
    std::optional<item_proxy> find(std::string_view key);

    /**
     * @brief  Find an item by integer label.
     *
     * Same semantics as find(std::string_view), but for integer-keyed maps.
     *
     * @param key  The integer label to look up.
     * @return std::optional<item_proxy> — present iff the key exists.
     */
    std::optional<item_proxy> find(int64_t key);

    /**
     * @brief  Return the number of key-value pairs in this map.
     *
     * Auto-prefetches if not already prefetched, then returns cache size.
     * This is the count from the CBOR map header.
     *
     * @return The number of entries.
     */
    size_t size();

    /** @brief Returns true if the map has no entries. */
    bool empty() { return size() == 0; }

    /**
     * @brief  Iterate all key-value pairs in this map via a callback.
     *
     * Auto-prefetches if not already prefetched. The visitor receives
     * a std::string_view key and a decoded_item value for every entry.
     * Integer-keyed entries are skipped (use for_each_int for those).
     *
     * @param visitor  Callable invoked for each (key, value) pair.
     * @return *this for chaining.
     */
    template<typename F>
    map_scope& for_each(F&& visitor);

    /**
     * @brief  Iterate all integer-keyed entries in this map via a callback.
     *
     * Auto-prefetches if not already prefetched. The visitor receives
     * an int64_t key and a decoded_item value. String-keyed entries are
     * skipped. A UINT64 key above INT64_MAX cannot be represented as
     * int64_t and throws errc::int_overflow (use for_each_integer() to
     * traverse the full CBOR integer-key space).
     *
     * @param visitor  Callable invoked for each (key, value) pair.
     * @return *this for chaining.
     */
    template<typename F>
    map_scope& for_each_int(F&& visitor);

    /**
     * @brief  Iterate all integer-keyed entries with type-preserving keys.
     *
     * Auto-prefetches if not already prefetched. The visitor receives a
     * std::variant<int64_t, uint64_t> key that keeps the CBOR label type:
     * signed labels (QCBOR_TYPE_INT64) use the int64_t alternative, unsigned
     * labels above INT64_MAX (QCBOR_TYPE_UINT64) use uint64_t. String-keyed
     * entries are skipped.
     *
     * @param visitor  Callable invoked as visitor(std::variant<int64_t, uint64_t>,
     *                 decoded_item) for each integer-keyed pair.
     * @return *this for chaining.
     */
    template<typename F>
    map_scope& for_each_integer(F&& visitor);

    /**
     * @brief  Look up an item by null-terminated string label.
     * @param key  Pointer to a null-terminated label string.
     * @return An item_proxy bound to this label.
     */
    item_proxy operator[](const char* key) const;

    /**
     * @brief  Batch-decode items from this map in one pass.
     *
     * Uses QCBORDecode_GetItemsInMap - single traversal, O(n).
     * Much faster than individual operator[] calls for many keys.
     *
     * @param specs  List of (label, type) items to look up.
     * @param out    Populated in the same order as specs.
     * @return Zero error_code on success.
     */
    std::error_code get_items(
            const std::vector<decoder::item_spec>& specs,
            std::vector<decoded_item>& out);

};

// ============================================================================
// item_proxy -- returned by scope[key]
// ============================================================================

class item_proxy {
    friend class map_scope;
    friend class array_scope;
    decoder*     dec_;
    // Scope this proxy was looked up from. Operations that use the QCBOR
    // cursor require this to be the innermost active scope.
    decoder::scope_id scope_id_ = decoder::invalid_scope_id;
    bool         is_int_label_ = false;
    bool         has_text_label_ = false;
    bool         has_cached_   = false;
    int64_t      int_label_    = 0;
    std::string  str_label_;
    decoded_item cached_{};
    // Entered map levels owned by this chained proxy. Shared with descendants
    // so intermediate temporaries cannot exit a level still in use.
    std::shared_ptr<decoder::chain_segment> chain_;
    // Pending container proxy state (non-null only for bare container proxies
    // produced by array_scope::next()).
    std::shared_ptr<decoder::container_proxy_state> container_state_;

    // Bare container proxy from array_scope::next(): the container header is
    // still pending in the stream and may be entered exactly once.
    item_proxy(decoder& d, decoder::scope_id sid,
               std::shared_ptr<decoder::container_proxy_state> st) noexcept
        : dec_(&d), scope_id_(sid), container_state_(std::move(st)) {}

    item_proxy(decoder& d, const decoded_item& di, decoder::scope_id sid) noexcept
        : dec_(&d), scope_id_(sid), cached_(di), has_cached_(true) {}

    // Cache hit with a string label: preserves label for as_map()/as_array() lookups.
    item_proxy(decoder& d, const decoded_item& di, std::string str_label,
               decoder::scope_id sid)
        : dec_(&d), scope_id_(sid), has_text_label_(true)
        , str_label_(std::move(str_label)), cached_(di), has_cached_(true) {}

    // Cache hit with an int label.
    item_proxy(decoder& d, const decoded_item& di, int64_t int_label,
               decoder::scope_id sid) noexcept
        : dec_(&d), scope_id_(sid), is_int_label_(true)
        , int_label_(int_label), cached_(di), has_cached_(true) {}

    item_proxy(decoder& d, std::string label, bool is_int,
               int64_t ilabel, decoder::scope_id sid)
        : dec_(&d), scope_id_(sid), is_int_label_(is_int), has_text_label_(!is_int)
        , int_label_(ilabel), str_label_(std::move(label)) {}

    // Throw if cached_ type does not match expected, otherwise no-op.
    // Called from as_*() cached paths so get_or/try_get catch type mismatches.
    void check_cache_type(cbor_type expected) const {
        if (!has_cached_ || cached_.type == expected) return;
        // Sentry: has_cached_+type=none means the key was confirmed
        // absent in a prefetched map rather than a genuine type error.
        if (cached_.type == cbor_type::none) {
            dec_->raise_label_not_found();
        }
        // bool special case: both true_v and false_v are valid
        if (expected == cbor_type::true_v && cached_.type == cbor_type::false_v) return;
        if (expected == cbor_type::false_v && cached_.type == cbor_type::true_v) return;
        dec_->raise_type_error();
    }

    // Tagged getters bypass check_cache_type, so handle the missing-key
    // sentinel explicitly before tag/type checks.
    void check_cached_present() const {
        if (has_cached_ && cached_.type == cbor_type::none)
            dec_->raise_label_not_found();
    }

    // ── shared saturating conversions ──
    // The prefetch cache and the lazy path both funnel through these, so the
    // two decode modes cannot drift apart.
    static int64_t  float_to_i64(double x);
    static uint64_t float_to_u64(double x);
    static int64_t  loose_i64(const decoded_item& di, decoder& dec);
    static uint64_t loose_u64(const decoded_item& di, decoder& dec);
    static double   loose_f64(const decoded_item& di, decoder& dec);
    static bool     is_known_tagged_type(cbor_type t) noexcept;

    struct tag_status {
        bool has_tag = false;
        std::optional<uint64_t> number;
    };
    static tag_status tag_status_of(const decoded_item& di,
                                    QCBORDecodeContext* ctx);
    tag_status current_tag_status() const;

    // Cached tagged getters use the same tag/type rules as QCBOR's Spiffy
    // decode functions (CheckTagRequirement).
    static bool tag_requirement_ok(const decoded_item& di,
                                   std::initializer_list<cbor_type> tagged,
                                   std::initializer_list<cbor_type> content,
                                   tag_requirement req);

    // Shared rule for decimal fraction (tag 4) and bigfloat (tag 5): only the
    // tagged structured types decoded by convert_item are accepted (untagged
    // content arrays are rejected for every tag_requirement), extra tags are
    // handled by tag_requirement_ok(), and the stored exp_and_mantissa is
    // returned unchanged — integer or raw bignum magnitude.
    static bool decimal_or_bigfloat_ok(const decoded_item& di,
                                       bool is_decimal,
                                       tag_requirement req);
    static int64_t cached_epoch_value(const decoded_item& di, decoder& dec);
    static int64_t epoch_from_double(double d, decoder& dec);

    // Fetch the item behind a label-only proxy (lazy path) and convert it.
    decoded_item fetch_item() const;

    // Validate a bare container proxy from array_scope::next(): it must be
    // still pending, of the expected container kind, and the cursor must
    // still sit at the recorded container header. Throws
    // errc::unexpected_type without touching the decoder's error state.
    void check_pending_container(cbor_type expected = cbor_type::any) const;

    // Mark the pending container proxy consumed after a successful Enter*.
    void mark_container_consumed() noexcept;

    // Enter this proxy's value as a map and return a child proxy that owns the
    // entered level until the chain is destroyed.
    item_proxy enter_child(bool int_subkey, int64_t ikey, std::string_view skey);

    // True for a text label that is empty or contains an embedded NUL.
    bool is_special_text_key() const noexcept {
        return has_text_label_ &&
               (str_label_.empty() || str_label_.find('\0') != std::string::npos);
    }

public:
    // ── implicit conversions ──

    /**
     * @brief  Implicit conversion to signed 64-bit integer.
     *
     * Equivalent to as_int64(). Throws if the actual CBOR type cannot be
     * converted.
     */
    operator int64_t() const;

    /**
     * @brief  Implicit conversion to unsigned 64-bit integer.
     *
     * Equivalent to as_uint64(). Throws on type mismatch.
     */
    operator uint64_t() const;

    /**
     * @brief  Implicit conversion to UTF-8 string_view.
     *
     * Equivalent to as_string(). Throws on type mismatch.
     */
    operator std::string_view() const;

    /**
     * @brief  Implicit conversion to IEEE 754 double.
     *
     * Equivalent to as_double(). Throws on type mismatch.
     */
    operator double() const;

    /**
     * @brief  Implicit conversion to boolean.
     *
     * Equivalent to as_bool(). Throws on type mismatch.
     */
    operator bool() const;

    /**
     * @brief  Implicit conversion to byte span.
     *
     * Equivalent to as_bytes(). Throws on type mismatch.
     */
    operator const_byte_span() const;

    // ── safe access with default ──

    /**
     * @brief  Extract the item as int64_t, returning a default if the key
     *         is not found or the value is the wrong type.
     *
     * Other decode errors (truncated input, bad break, unrecoverable tag
     * content, ...) propagate as qcborpp::error.
     *
     * @param default_val  Returned when the key is absent or type mismatches.
     * @return The int64_t value or default_val.
     */
    int64_t get_or(int64_t default_val) const;

    /**
     * @brief  Extract the item as uint64_t with default fallback.
     */
    uint64_t get_or(uint64_t default_val) const;

    /**
     * @brief  Extract the item as a string_view with default fallback.
     */
    std::string_view get_or(std::string_view default_val) const;

    /**
     * @brief  Extract the item as a string_view with a null-terminated
     *         C string default fallback.
     */
    std::string_view get_or(const char* default_val) const;

    /**
     * @brief  Extract the item as double with default fallback.
     */
    double get_or(double default_val) const;

    /**
     * @brief  Extract the item as bool with default fallback.
     */
    bool get_or(bool default_val) const;

    /** @brief Convenience overload for int literals — forwards to int64_t. */
    int64_t get_or(int default_val) const { return get_or(static_cast<int64_t>(default_val)); }

    // ── try_get — std::optional access ──

    /**
     * @brief  Try to extract the value as T. Returns std::nullopt if the
     *         key was not found or the type does not match.
     *
     * Other decode errors (truncated input, bad break, unrecoverable tag
     * content, ...) propagate as qcborpp::error. Distinct from get_or()
     * because std::nullopt cleanly separates "no value" from a legitimate
     * default (e.g. zero).
     */
    template<typename T>
    std::optional<T> try_get() const {
        // Sentinel: key absent in prefetched map — return nullopt
        // without touching the decoder.
        if (has_cached_ && cached_.type == cbor_type::none)
            return std::nullopt;
        try {
            T v = static_cast<const item_proxy&>(*this);
            return std::optional<T>(std::move(v));
        } catch (const error& e) {
            if (e.code() == errc::label_not_found ||
                e.code() == errc::unexpected_type) {
                dec_->clear_error();
                return std::nullopt;
            }
            throw;
        }
    }

    // ── explicit getters ──

    /**
     * @brief  Extract the item as a signed 64-bit integer.
     * @return The int64_t value.
     * @throws error if the item is not an int64 or cannot be converted.
     */
    int64_t          as_int64() const;

    /**
     * @brief  Extract the item as an unsigned 64-bit integer.
     * @return The uint64_t value.
     * @throws error if the item is not a uint64 or cannot be converted.
     */
    uint64_t         as_uint64() const;

    /**
     * @brief  Extract the item as a UTF-8 text string.
     * @return A string_view over the decoded text (does not own the data).
     * @throws error if the item is not a text string.
     */
    std::string_view as_string() const;

    /**
     * @brief  Extract the item as a byte string.
     * @return A byte span over the decoded bytes (does not own the data).
     * @throws error if the item is not a byte string.
     */
    const_byte_span  as_bytes() const;

    /**
     * @brief  Extract the item as an IEEE 754 double.
     *
     * Integer items are automatically converted to double when requested.
     *
     * @return The double value.
     * @throws error if the item cannot be represented as double.
     */
    double           as_double() const;

    /**
     * @brief  Extract the item as a boolean.
     * @return The bool value.
     * @throws error if the item is not a CBOR true or false.
     */
    bool             as_bool() const;

    // ── loose numeric getters (cross-type convert) ──

    int64_t  get_int64() const;
    uint64_t get_uint64() const;
    double   get_double() const;

    // ── sub-structures ──

    /**
     * @brief  Enter the item as a nested CBOR map.
     *
     * Consumes the map header. The returned map_scope provides label-based
     * access to the map entries and auto-closes on destruction.
     *
     * @return A map_scope for accessing the nested map.
     * @throws error if the item is not a map.
     */
    map_scope   as_map();

    /**
     * @brief  Enter the item as a nested CBOR array.
     *
     * Consumes the array header. The returned array_scope provides
     * sequential access and auto-closes on destruction.
     *
     * @return An array_scope for iterating the nested array.
     * @throws error if the item is not an array.
     */
    array_scope as_array();

    // ── type queries ──

    /**
     * @brief  Return the CBOR data type of the referenced item.
     *
     * This is a non-consuming query — the decode cursor is not advanced.
     * It works for items from all three internal states:
     *  - cached scalar from array_scope::next()
     *  - label-based lookup from map_scope::operator[]
     *  - bare proxy for containers (peeked via QCBORDecode_PeekNext)
     *
     * @return The matching cbor_type enumerator.
     *
     * @throws error if the underlying QCBOR peek operation fails.
     */
    cbor_type type() const;

    /**
     * @brief  Check if the item is a signed integer (CBOR major type 0/1, value fits int64).
     * @return true if type() == cbor_type::int64.
     */
    bool is_int64()  const;

    /**
     * @brief  Check if the item is an unsigned integer exceeding int64 range.
     * @return true if type() == cbor_type::uint64.
     */
    bool is_uint64() const;

    /**
     * @brief  Check if the item is an IEEE 754 double-precision float (CBOR major type 7, 64-bit).
     * @return true if type() == cbor_type::double_v.
     */
    bool is_double() const;

    /**
     * @brief  Check if the item is an IEEE 754 single-precision float (CBOR major type 7, 32-bit).
     * @return true if type() == cbor_type::float_v.
     */
    bool is_float()  const;

    /**
     * @brief  Check if the item is a UTF-8 text string (CBOR major type 3).
     * @return true if type() == cbor_type::text_string.
     */
    bool is_string() const;

    /**
     * @brief  Check if the item is a byte string (CBOR major type 2).
     * @return true if type() == cbor_type::byte_string.
     */
    bool is_bytes()  const;

    /**
     * @brief  Check if the item is a CBOR boolean value.
     * @return true if type() is cbor_type::true_v or cbor_type::false_v.
     */
    bool is_bool()   const;

    /**
     * @brief  Check if the item is the CBOR literal true.
     * @return true if type() == cbor_type::true_v.
     */
    bool is_bool_true()  const;

    /**
     * @brief  Check if the item is the CBOR literal false.
     * @return true if type() == cbor_type::false_v.
     */
    bool is_bool_false() const;

    /**
     * @brief  Check if the item is the CBOR literal null (simple value 22).
     * @return true if type() == cbor_type::null_v.
     */
    bool is_null()   const;

    /**
     * @brief  Check if the item is the CBOR literal undefined (simple value 23).
     * @return true if type() == cbor_type::undef_v.
     */
    bool is_undef()  const;

    /**
     * @brief  Check if the item is a CBOR map (major type 5).
     * @return true if type() == cbor_type::map.
     */
    bool is_map()    const;

    /**
     * @brief  Check if the item is a CBOR array (major type 4).
     * @return true if type() == cbor_type::array.
     */
    bool is_array()  const;

    /**
     * @brief  Check if the item is an unrecognized CBOR simple value (0–19).
     *
     * CBOR major type 7 encodes simple values 0–23.  Values 20–23 are
     * reserved for false / true / null / undefined; values 0–19 are
     * unassigned.  QCBOR reports those as QCBOR_TYPE_UKNOWN_SIMPLE.
     *
     * @return true if type() == cbor_type::unknown_simple.
     */
    bool is_simple() const;

    /**
     * @brief  Check if the item is a CBOR container type.
     * @return true if type() is cbor_type::map or cbor_type::array.
     */
    bool is_container() const;

    /**
     * @brief  Check if the item carries a CBOR tag (major type 6).
     *
     * Returns true when type() is one of the semantic tagged types —
     * e.g. cbor_type::uri, cbor_type::base64, cbor_type::date_epoch, etc.
     *
     * @return true if the item is tagged.
     */
    bool is_tag() const;

    // ── lifecycle observability ──

    /**
     * @brief  Check whether the item has already been decoded and cached.
     *
     * Returns true if this proxy holds a cached copy of the CBOR item
     * (via prefetch or explicit resolve()). When true, the proxy is
     * safe to use even after its parent scope has been destroyed.
     *
     * When false, the proxy has a lazy label (from operator[]) or is
     * a bare container proxy (from array_scope::next()). Access methods
     * will attempt on-demand decode, which may fail if the parent
     * decoder scope has been exited.
     */
    bool is_resolved() const noexcept;

    /**
     * @brief  Force immediate decoding of a lazy proxy.
     *
     * If is_resolved() is already true, this is a no-op.
     *
     * For lazy proxies (created with force_prefetch=false), this
     * decodes the item via the decoder and populates the cache.
     * After resolve() returns successfully, is_resolved() == true
     * and the proxy is independent of its parent scope.
     *
     * @throws error if the decoder is not in the expected map/array
     *         context or the item cannot be decoded.
     */
    void resolve();

    /**
     * @brief  Return the tag number if this item is tagged.
     *
     * Returns the outermost CBOR tag number (e.g. tag 1 for epoch dates,
     * tag 32 for URIs). For untagged items, returns std::nullopt.
     *
     * When this proxy is lazy (is_resolved() == false), resolve() is
     * called first to populate the cache. If resolution fails (e.g.
     * parent scope was already destroyed), the error propagates.
     *
     * @return The tag number, or std::nullopt if untagged.
     * @throws error if lazy resolution fails.
     */
    std::optional<uint64_t> tag_number();

    // ── tagged getters ──

    /**
     * @brief  Extract as an RFC 3339 date string (tag 0).
     *
     * @param tag_req  Tag requirement: 0 = must be tagged, 1 = must NOT be
     *                 tagged, 2 = optional.
     * @return The date string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_date_string(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a days-count string (tag 1004).
     * @param tag_req  Tag requirement.
     * @return The days string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_days_string(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    // ── epoch date getters ──

    /**
     * @brief  Extract as epoch seconds (tag 1).
     * @param tag_req  Tag requirement.
     * @return Seconds since epoch as int64_t.
     * @throws error on type/tag mismatch.
     */
    int64_t as_date_epoch(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a std::chrono::system_clock::time_point (tag 1).
     *
     * @param tag_req  Tag requirement.
     * @return time_point constructed from epoch seconds.
     * @throws error on type/tag mismatch.
     */
    std::chrono::system_clock::time_point as_time_point(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as epoch days (tag 100).
     * @param tag_req  Tag requirement.
     * @return Days since epoch as int64_t.
     * @throws error on type/tag mismatch.
     */
    int64_t as_days_epoch(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a std::chrono::days-equivalent duration (tag 100).
     *
     * Returns std::chrono::duration<int64_t, std::ratio<86400>> —
     * equivalent to std::chrono::days on C++20 compilers, compatible with C++17.
     *
     * @param tag_req  Tag requirement.
     * @return Duration representing days since epoch.
     * @throws error on type/tag mismatch.
     */
    std::chrono::duration<int64_t, std::ratio<86400>> as_days_duration(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a URI (tag 32).
     * @param tag_req  Tag requirement.
     * @return The URI string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_uri(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a base64-encoded string (tag 34).
     * @param tag_req  Tag requirement.
     * @return The base64 string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_b64_text(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a base64url-encoded string (tag 33).
     * @param tag_req  Tag requirement.
     * @return The base64url string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_b64url(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a regular expression pattern (tag 35).
     * @param tag_req  Tag requirement.
     * @return The regex string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_regex(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as MIME-encoded content (tag 36 or 257).
     *
     * @param[out] is_binary  If non-null, set to true when the item carries
     *                        binary MIME tag 257 instead of text MIME tag 36.
     * @param tag_req  Tag requirement.
     * @return The MIME content string.
     * @throws error on type/tag mismatch.
     */
    std::string_view as_mime_data(bool* is_binary = nullptr, tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract as a binary UUID (tag 37).
     *
     * The returned byte span is always 16 bytes.
     *
     * @param tag_req  Tag requirement.
     * @return The 16-byte UUID.
     * @throws error on type/tag mismatch.
     */
    const_byte_span  as_uuid(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    // ── bignum / decimal fraction / bigfloat ──

    /**
     * @brief  Extract bignum bytes (tag 2 or 3).
     *
     * Returns the raw big-endian unsigned magnitude. The sign is determined
     * by type(): pos_bignum or neg_bignum.
     *
     * @return Raw bignum bytes (zero-copy, points into encoded data).
     * @throws error on type mismatch.
     */
    const_byte_span as_bignum() const;

    /**
     * @brief  Extract a decimal fraction (tag 4).
     *
     * The mantissa is returned as stored by the decoder: an int64_t for
     * integer mantissas, or the raw big-endian magnitude bytes for bignum
     * mantissas (check is_bignum() / as_big_num()). Prefetch, array and lazy
     * access all return the same representation and apply the same tag rules;
     * untagged two-element arrays are not accepted as decimal fractions.
     *
     * @param tag_req  Tag requirement.
     * @return exp_and_mantissa with exponent (base-10) and integer or bignum
     *         mantissa.
     * @throws error on type/tag mismatch.
     */
    exp_and_mantissa as_decimal_fraction(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    /**
     * @brief  Extract a bigfloat (tag 5).
     *
     * Same mantissa representation and tag rules as as_decimal_fraction():
     * integer mantissa or raw bignum magnitude bytes, exponent is base-2.
     *
     * @param tag_req  Tag requirement.
     * @return exp_and_mantissa with exponent (base-2) and integer or bignum
     *         mantissa.
     * @throws error on type/tag mismatch.
     */
    exp_and_mantissa as_bigfloat(tag_requirement tag_req = tag_requirement::must_be_tag) const;

    // ── nested key access ──

    /**
     * @brief  Chain into a nested map by text label.
     *
     * Enters the current item as a map (consuming it), then looks up the
     * given sub-key.
     *
     * @param key  Text label in the nested map.
     * @return An item_proxy for assigning or reading the nested value.
     */
    item_proxy operator[](std::string_view key);

    /**
     * @brief  Chain into a nested map by integer label.
     * @param key  Integer label in the nested map.
     * @return An item_proxy for the nested value.
     */
    item_proxy operator[](int64_t key);

    /**
     * @brief  Chain into a nested map by int label.
     *
     * Delegates to the int64_t overload.
     *
     * @param key  Integer label (promoted to int64_t).
     * @return An item_proxy for the nested value.
     */
    item_proxy operator[](int key) { return (*this)[static_cast<int64_t>(key)]; }

    /**
     * @brief  Chain into a nested map by null-terminated string label.
     * @param key  Pointer to a null-terminated label string.
     * @return An item_proxy for the nested value.
     */
    item_proxy operator[](const char* key);
};

// ============================================================================
// array_scope -- returned by dec.array() and item_proxy::as_array()
// ============================================================================
//
// Auto-closing scope for sequential array access. Closes the array in the
// decoder on destruction unless moved from or manually exited.

class array_scope {
    friend class decoder;
    friend class item_proxy;
    decoder* dec_;
    decoder::scope_id scope_id_ = decoder::invalid_scope_id;
    bool     exited_ = false;
    /** Traversal counters shared with the decoder's rewind bookkeeping. */
    std::shared_ptr<decoder::array_traversal_state> state_;
    /** Entered parent levels owned by a chained item_proxy. */
    std::shared_ptr<decoder::chain_segment> parent_chain_;

    array_scope(decoder& d, decoder::scope_id sid)
        : dec_(&d), scope_id_(sid), state_(d.register_array_state(sid)) {}

    array_scope(decoder& d, decoder::scope_id sid,
                std::shared_ptr<decoder::chain_segment> parent_chain)
        : dec_(&d), scope_id_(sid), state_(d.register_array_state(sid))
        , parent_chain_(std::move(parent_chain)) {}

public:
    ~array_scope();
    array_scope(array_scope&& o) noexcept;
    array_scope& operator=(array_scope&& o) noexcept;

    array_scope(const array_scope&) = delete;
    array_scope& operator=(const array_scope&) = delete;

    /**
     * @brief  Check whether all items in the array have been consumed.
     *
     * Distinguishes a normal end (QCBOR_ERR_NO_MORE_ITEMS) from input
     * truncation (QCBOR_ERR_HIT_END).  A truncated array throws
     * errc::hit_end instead of being reported as done.
     *
     * @return true when iteration is complete.
     * @throws error on HIT_END or other decode errors.
     */
    bool done() const;

    /**
     * @brief  Read the next item from the array.
     *
     * For scalar items, the item is decoded and cached in the returned
     * item_proxy. For container items (maps/arrays), a bare proxy is
     * returned — call as_map() or as_array() to enter.
     *
     * @return An item_proxy for the next item.
     * @throws error if the array has been fully consumed or is truncated.
     */
    item_proxy next();

    /**
     * @brief  Return the total number of items in the array.
     *
     * For definite-length arrays this is the count from the CBOR header and
     * is available immediately.  For indefinite-length arrays this is 0
     * until the array has been traversed to its normal end; after that it is
     * the actual item count.  Use size_known() to distinguish "0 because
     * empty" from "0 because unknown".
     *
     * @return The item count, or 0 when an indefinite array is not complete.
     */
    size_t size() const noexcept { return state_->size_known ? state_->count : 0; }

    /** @brief True for an indefinite-length CBOR array. */
    bool is_indefinite() const noexcept { return state_->indefinite; }

    /** @brief True when size() is a reliable total. */
    bool size_known() const noexcept { return state_->size_known; }

    /** @brief Number of items consumed so far. */
    size_t consumed() const noexcept { return state_->consumed; }

    /**
     * @brief  Access the parent decoder.
     * @return Reference to the decoder this array belongs to.
     */
    decoder& dec() noexcept { return *dec_; }
};

// ============================================================================
// Inline implementations
// ============================================================================

// ── decoder ──

inline map_scope decoder::map() {
    if (top_set_) throw error(errc::close_mismatch);
    if (finished_) throw error(errc::no_more_items);
    const scope_id id = enter_map();
    top_set_ = true;
    top_map_ = true;
    map_scope ms{*this, id};
    if (force_prefetch_)
        ms.prefetch();
    return ms;
}

inline array_scope decoder::array() {
    if (top_set_) throw error(errc::close_mismatch);
    if (finished_) throw error(errc::no_more_items);
    const scope_id id = enter_array();
    top_set_ = true;
    top_map_ = false;
    return array_scope{*this, id};
}

inline decoded_item decoder::v_get_next() {
    QCBORItem item;
    QCBORDecode_VGetNext(&ctx_, &item);
    check_err();
    return convert_item(item);
}

inline decoded_item decoder::v_peek_next() {
    QCBORItem item;
    QCBORDecode_VPeekNext(&ctx_, &item);
    check_err();
    return convert_item(item);
}

inline decoded_item decoder::get_next() {
    QCBORItem item;
    QCBORError e = QCBORDecode_GetNext(&ctx_, &item);
    if (e != QCBOR_SUCCESS)
        throw error(static_cast<errc>(e));
    return convert_item(item);
}

// ── map_scope ──

inline map_scope::~map_scope() {
    if (dec_ && !exited_ && !dec_->finished_ && dec_->map_depth_ > 0 &&
        dec_->current_scope_id() == scope_id_) {
        try { dec_->exit_map(); } catch (...) {}
    }
}

inline map_scope::map_scope(map_scope&& o) noexcept
    : dec_(o.dec_), scope_id_(o.scope_id_), exited_(o.exited_)
    , cache_(std::move(o.cache_)), int_cache_(std::move(o.int_cache_))
    , int_label_types_(std::move(o.int_label_types_))
    , int_index_(std::move(o.int_index_))
    , byte_cache_(std::move(o.byte_cache_))
    , duplicate_text_keys_(std::move(o.duplicate_text_keys_))
    , duplicate_byte_keys_(std::move(o.duplicate_byte_keys_))
    , duplicate_int_keys_(std::move(o.duplicate_int_keys_))
    , prefetched_(o.prefetched_), prefetch_error_(o.prefetch_error_)
    , parent_chain_(std::move(o.parent_chain_))
    { o.dec_ = nullptr; o.scope_id_ = decoder::invalid_scope_id; }

inline map_scope& map_scope::operator=(map_scope&& o) noexcept {
    if (this != &o) {
        if (dec_ && !exited_ && !dec_->finished_ && dec_->map_depth_ > 0 &&
            dec_->current_scope_id() == scope_id_) {
            try { dec_->exit_map(); } catch (...) {}
        }
        dec_ = o.dec_; scope_id_ = o.scope_id_; exited_ = o.exited_;
        cache_           = std::move(o.cache_);
        int_cache_       = std::move(o.int_cache_);
        int_label_types_ = std::move(o.int_label_types_);
        int_index_       = std::move(o.int_index_);
        byte_cache_      = std::move(o.byte_cache_);
        duplicate_text_keys_ = std::move(o.duplicate_text_keys_);
        duplicate_byte_keys_ = std::move(o.duplicate_byte_keys_);
        duplicate_int_keys_  = std::move(o.duplicate_int_keys_);
        prefetched_      = o.prefetched_;
        prefetch_error_  = o.prefetch_error_;
        parent_chain_    = std::move(o.parent_chain_);
        o.dec_ = nullptr;
        o.scope_id_ = decoder::invalid_scope_id;
    }
    return *this;
}

// ── map_scope::prefetch_cb + prefetch + operator[] ──

inline QCBORError map_scope::prefetch_cb(void* ctx, const QCBORItem* item) {
    auto* self = static_cast<map_scope*>(ctx);
    if (item->uLabelType == QCBOR_TYPE_TEXT_STRING) {
        std::string label(static_cast<const char*>(item->label.string.ptr),
                          item->label.string.len);
        auto [it, inserted] = self->cache_.emplace(
            label, decoder::convert_item(*item));
        (void)it;
        if (!inserted)
            self->duplicate_text_keys_.insert(std::move(label));
    } else if (item->uLabelType == QCBOR_TYPE_BYTE_STRING) {
        // Byte-string keys are binary-safe and distinct from text keys with
        // the same bytes; keep them in a separate cache so they are counted
        // and duplicate-checked without affecting text lookups.
        std::string label(static_cast<const char*>(item->label.string.ptr),
                          item->label.string.len);
        auto [it, inserted] = self->byte_cache_.emplace(
            label, decoder::convert_item(*item));
        (void)it;
        if (!inserted)
            self->duplicate_byte_keys_.insert(std::move(label));
    } else if (item->uLabelType == QCBOR_TYPE_INT64 ||
               item->uLabelType == QCBOR_TYPE_UINT64) {
        const uint8_t label_type = static_cast<uint8_t>(item->uLabelType);
        const int64_t bits = item->label.int64;
        const int_label_key key{label_type, static_cast<uint64_t>(bits)};
        auto [it, inserted] =
            self->int_index_.emplace(key, self->int_cache_.size());
        (void)it;
        if (!inserted) {
            self->duplicate_int_keys_.insert(key);
        } else {
            self->int_cache_.emplace_back(bits, decoder::convert_item(*item));
            self->int_label_types_.push_back(label_type);
        }
    }
    // Never abort the traversal; duplicates are reported after the full scan.
    return QCBOR_SUCCESS;
}

inline void map_scope::prefetch() {
    if (prefetched_) return;
    dec_->require_current_scope(scope_id_);
    prefetched_ = true;

    // Use GetItemsInMapWithCallback with an empty item list so the
    // callback fires for every top-level entry.  MapSearch internally
    // saves/rewinds/restores the cursor — the decode context is left
    // exactly as it was before the call, so all Spiffy lookups
    // (EnterMapFromMapSZ, GetInt64ConvertInMapSZ, …) continue to work.
    QCBORItem sentinel{};
    QCBORDecode_GetItemsInMapWithCallback(
        dec_->raw_ctx(), &sentinel, this, prefetch_cb);
    const QCBORError e = QCBORDecode_GetError(dec_->raw_ctx());
    if (e != QCBOR_SUCCESS) {
        prefetch_error_ = static_cast<uint8_t>(e);
        dec_->ctx_.uLastError = static_cast<uint8_t>(e);
        throw error(static_cast<errc>(e));
    }
    if (has_duplicate_keys())
        dec_->duplicate_keys_seen_ = true;
}

inline item_proxy map_scope::operator[](std::string_view key) const {
    rethrow_prefetch_error();
    std::string label(key);
    if (is_duplicate_text(label))
        throw error(errc::duplicate_label);
    if (prefetched_) {
        auto it = cache_.find(label);
        if (it != cache_.end())
            return item_proxy{*dec_, it->second, std::move(label), scope_id_};
        // Key confirmed absent in prefetched map: return a sentinel
        // proxy with has_cached_=true, type=none so any attempt to
        // extract a value throws LABEL_NOT_FOUND without touching QCBOR.
        decoded_item di{};
        return item_proxy{*dec_, di, std::move(label), scope_id_};
    }
    if (key.empty() || key.find('\0') != std::string_view::npos) {
        // SZ APIs cannot express an empty or embedded-NUL text label.
        // Resolve eagerly with the length-aware lookup so scalar getters
        // work; as_map()/as_array() reject such labels explicitly.
        dec_->require_current_scope(scope_id_);
        return item_proxy{*dec_, dec_->lookup_text_item(key), std::move(label), scope_id_};
    }
    return item_proxy{*dec_, std::move(label), false, 0, scope_id_};
}

inline item_proxy map_scope::operator[](int64_t key) const {
    rethrow_prefetch_error();
    if (is_duplicate_int(key))
        throw error(errc::duplicate_label);
    if (prefetched_) {
        if (const decoded_item* item = find_cached_int(key))
            return item_proxy{*dec_, *item, key, scope_id_};
        // Key confirmed absent in prefetched map: return a sentinel
        // proxy with has_cached_=true, type=none.
        decoded_item di{};
        return item_proxy{*dec_, di, key, scope_id_};
    }
    return item_proxy{*dec_, {}, true, key, scope_id_};
}

inline item_proxy map_scope::operator[](const char* key) const {
    return (*this)[std::string_view(key)];
}

// Delayed definition: map_scope::operator[](int) needs item_proxy complete
inline item_proxy map_scope::operator[](int key) const {
    return (*this)[static_cast<int64_t>(key)];
}

// ── contains / size / for_each ──

inline size_t map_scope::size() {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (has_duplicate_keys())
        throw error(errc::duplicate_label);
    return cache_.size() + int_cache_.size() + byte_cache_.size();
}

inline bool map_scope::contains(std::string_view key) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (is_duplicate_text(key))
        throw error(errc::duplicate_label);
    return cache_.find(std::string(key)) != cache_.end();
}

inline bool map_scope::contains(int64_t key) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (is_duplicate_int(key))
        throw error(errc::duplicate_label);
    // Only INT64 labels match the int64 lookup API.
    return find_cached_int(key) != nullptr;
}

inline std::optional<item_proxy> map_scope::find(std::string_view key) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (is_duplicate_text(key))
        throw error(errc::duplicate_label);
    auto it = cache_.find(std::string(key));
    if (it == cache_.end()) return std::nullopt;
    return item_proxy{*dec_, it->second, std::string(it->first), scope_id_};
}

inline std::optional<item_proxy> map_scope::find(int64_t key) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (is_duplicate_int(key))
        throw error(errc::duplicate_label);
    if (const decoded_item* item = find_cached_int(key))
        return item_proxy{*dec_, *item, key, scope_id_};
    return std::nullopt;
}

template<typename F>
inline map_scope& map_scope::for_each(F&& visitor) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (has_duplicate_keys())
        throw error(errc::duplicate_label);
    // prefetch() stores all string-keyed entries in cache_.
    // Integer-keyed entries are not in the cache.
    for (auto& [key, val] : cache_)
        visitor(std::string_view(key), val);
    return *this;
}

template<typename F>
inline map_scope& map_scope::for_each_int(F&& visitor) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (has_duplicate_keys())
        throw error(errc::duplicate_label);
    for (size_t i = 0; i < int_cache_.size(); ++i) {
        const int64_t bits = int_cache_[i].first;
        if (int_label_types_[i] == QCBOR_TYPE_UINT64 &&
            static_cast<uint64_t>(bits) >
                static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            // A UINT64 key above INT64_MAX has no int64_t representation;
            // report it explicitly instead of fabricating a negative key.
            throw error(errc::int_overflow);
        }
        visitor(bits, int_cache_[i].second);
    }
    return *this;
}

template<typename F>
inline map_scope& map_scope::for_each_integer(F&& visitor) {
    if (!prefetched_) prefetch();
    rethrow_prefetch_error();
    if (has_duplicate_keys())
        throw error(errc::duplicate_label);
    for (size_t i = 0; i < int_cache_.size(); ++i) {
        if (int_label_types_[i] == QCBOR_TYPE_UINT64) {
            // prefetch_cb stored the label bits via label.int64; reinterpret
            // them back as the original unsigned key.
            const uint64_t ukey = static_cast<uint64_t>(int_cache_[i].first);
            visitor(std::variant<int64_t, uint64_t>(
                        std::in_place_index<1>, ukey),
                    int_cache_[i].second);
        } else {
            visitor(std::variant<int64_t, uint64_t>(
                        std::in_place_index<0>, int_cache_[i].first),
                    int_cache_[i].second);
        }
    }
    return *this;
}

inline std::error_code map_scope::get_items(
        const std::vector<decoder::item_spec>& specs,
        std::vector<decoded_item>& out) {
    out.clear();
    if (specs.empty()) return {};
    dec_->require_current_scope(scope_id_);
    return dec_->get_items_in_map_chunked(specs, out);
}

// ── array_scope ──

inline array_scope::~array_scope() {
    if (dec_ && !exited_ && !dec_->finished_ && dec_->array_depth_ > 0 &&
        dec_->current_scope_id() == scope_id_) {
        try { dec_->exit_array(); } catch (...) {}
    }
}

inline array_scope::array_scope(array_scope&& o) noexcept
    : dec_(o.dec_), scope_id_(o.scope_id_), exited_(o.exited_)
    , state_(std::move(o.state_))
    , parent_chain_(std::move(o.parent_chain_))
    { o.dec_ = nullptr; o.scope_id_ = decoder::invalid_scope_id; }

inline array_scope& array_scope::operator=(array_scope&& o) noexcept {
    if (this != &o) {
        if (dec_ && !exited_ && !dec_->finished_ && dec_->array_depth_ > 0 &&
            dec_->current_scope_id() == scope_id_) {
            try { dec_->exit_array(); } catch (...) {}
        }
        dec_ = o.dec_; scope_id_ = o.scope_id_; exited_ = o.exited_;
        state_ = std::move(o.state_);
        parent_chain_ = std::move(o.parent_chain_);
        o.dec_ = nullptr;
        o.scope_id_ = decoder::invalid_scope_id;
    }
    return *this;
}

inline bool array_scope::done() const {
    // Do not decode the next element to answer done(): QCBOR's PeekNext
    // decodes the item for real and restores the cursor/nesting, but memory
    // pool allocations made while decoding an indefinite string are not
    // rolled back. Use this array's QCBOR nesting level instead:
    // uCountCursor is 0 when a definite array is fully consumed and 0 (or
    // ZERO_LENGTH for an empty bounded indefinite array) once the break of an
    // indefinite array has been consumed.
    if (state_->pending && state_->pending->pending)
        return false;   // a container header is still pending in the stream

    if (!state_->indefinite) {
        // Definite array: the wrapper consumed count is authoritative. This
        // also answers correctly while an inner scope is still alive (the
        // container element counts as consumed when next() returned it).
        if (state_->consumed >= state_->count)
            return true;
        if (UsefulInputBuf_BytesUnconsumed(&dec_->ctx_.InBuf) == 0)
            throw error(errc::hit_end);
        return false;
    }

    // Indefinite array: this scope's QCBOR nesting level has uCountCursor 0
    // (or ZERO_LENGTH for an empty bounded array) once the break was consumed.
    const QCBORDecodeNesting& nesting = dec_->ctx_.nesting;
    const auto& lvl = nesting.pLevels[state_->nesting_index];
    const uint16_t cursor = lvl.u.ma.uCountCursor;
    if (cursor == 0 || cursor == QCBOR_COUNT_INDICATES_ZERO_LENGTH) {
        state_->count = state_->consumed;
        state_->size_known = true;
        return true;
    }
    // Not at the break. With no input left the elements or the missing break
    // are truncated; otherwise more remain.
    if (UsefulInputBuf_BytesUnconsumed(&dec_->ctx_.InBuf) == 0)
        throw error(errc::hit_end);
    return false;
}

// Strategy for next():
//   Peek to decide container vs scalar. Do NOT consume container headers —
//   as_map()/as_array() need to consume them via Enter*.
//   Use PeekNext (returns QCBORError) not VPeekNext (sets uLastError).

inline item_proxy array_scope::next() {
    dec_->require_current_scope(scope_id_);
    // A container proxy from a previous next() keeps its header pending in
    // the stream. Consuming another item now would silently discard the
    // nested container, so reject until the pending proxy is entered.
    if (state_->pending && state_->pending->pending)
        throw error(errc::unexpected_type,
                    "previous container element has not been entered");

    // Fast scalar path: a plain scalar (major type 0-3 or 7) can be decoded
    // once with VGetNext. A separate PeekNext would decode the element a
    // second time and, for indefinite strings, allocate from the memory pool
    // again without rolling the allocation back. Items starting with a tag
    // (major 6) or a container (major 4/5) use the peek path below; a
    // container header itself does not allocate from the string pool.
    const UsefulInputBuf& uib = dec_->ctx_.InBuf;
    const uint8_t* input = static_cast<const uint8_t*>(uib.UB.ptr);
    const bool have_byte = input != nullptr && uib.cursor < uib.UB.len;
    const uint8_t major = have_byte
        ? static_cast<uint8_t>(input[uib.cursor] >> 5) : 0;
    const bool plain_scalar =
        have_byte && major != 4 && major != 5 && major != 6;

    if (!plain_scalar) {
        QCBORItem peek;
        QCBORError e = QCBORDecode_PeekNext(dec_->raw_ctx(), &peek);
        if (e != QCBOR_SUCCESS) {
            // Force error through VGetNext + check_err to get exception
            QCBORItem dummy;
            QCBORDecode_VGetNext(dec_->raw_ctx(), &dummy);
            dec_->check_err();
        }
        if (peek.uDataType == QCBOR_TYPE_MAP || peek.uDataType == QCBOR_TYPE_ARRAY) {
            // Container: bare proxy. as_map()/as_array() call Enter* to consume
            // the header. Record kind and cursor offset so the proxy can be
            // entered exactly once and wrong-kind attempts stay unconsumed.
            auto st = std::make_shared<decoder::container_proxy_state>();
            st->type = static_cast<cbor_type>(peek.uDataType);
            st->offset = UsefulInputBuf_Tell(&dec_->raw_ctx()->InBuf);
            state_->pending = st;
            ++state_->consumed;
            return item_proxy{*dec_, scope_id_, std::move(st)};
        }
    }
    // Scalar: VGetNext consumes + cache for getters (one decode).
    decoded_item di = dec_->v_get_next();
    ++state_->consumed;
    return item_proxy{*dec_, di, scope_id_};
}

// ── item_proxy implicit conversions ──

inline item_proxy::operator int64_t() const { return get_int64(); }
inline item_proxy::operator uint64_t() const { return get_uint64(); }
inline item_proxy::operator std::string_view() const { return as_string(); }
inline item_proxy::operator double() const { return get_double(); }
inline item_proxy::operator bool() const { return as_bool(); }
inline item_proxy::operator const_byte_span() const { return as_bytes(); }

// ── get_or safe access ──

inline int64_t item_proxy::get_or(int64_t default_val) const {
    // Sentinel: key absent in prefetched map — skip throw to keep
    // decoder error state clean for subsequent finish() checks.
    if (has_cached_ && cached_.type == cbor_type::none) return default_val;
    try { return get_int64(); }
    catch (const error& e) {
        if (e.code() == errc::label_not_found ||
            e.code() == errc::unexpected_type) {
            dec_->clear_error();
            return default_val;
        }
        throw;
    }
}

inline uint64_t item_proxy::get_or(uint64_t default_val) const {
    if (has_cached_ && cached_.type == cbor_type::none) return default_val;
    try { return get_uint64(); }
    catch (const error& e) {
        if (e.code() == errc::label_not_found ||
            e.code() == errc::unexpected_type) {
            dec_->clear_error();
            return default_val;
        }
        throw;
    }
}

inline std::string_view item_proxy::get_or(std::string_view default_val) const {
    if (has_cached_ && cached_.type == cbor_type::none) return default_val;
    try { return as_string(); }
    catch (const error& e) {
        if (e.code() == errc::label_not_found ||
            e.code() == errc::unexpected_type) {
            dec_->clear_error();
            return default_val;
        }
        throw;
    }
}

inline std::string_view item_proxy::get_or(const char* default_val) const {
    return get_or(std::string_view(default_val));
}

inline double item_proxy::get_or(double default_val) const {
    if (has_cached_ && cached_.type == cbor_type::none) return default_val;
    try { return get_double(); }
    catch (const error& e) {
        if (e.code() == errc::label_not_found ||
            e.code() == errc::unexpected_type) {
            dec_->clear_error();
            return default_val;
        }
        throw;
    }
}

inline bool item_proxy::get_or(bool default_val) const {
    if (has_cached_ && cached_.type == cbor_type::none) return default_val;
    try { return as_bool(); }
    catch (const error& e) {
        if (e.code() == errc::label_not_found ||
            e.code() == errc::unexpected_type) {
            dec_->clear_error();
            return default_val;
        }
        throw;
    }
}

// ── loose numeric getters (saturating conversions) ──

// Float-to-integer rules: in-range finite values are rounded half away from
// zero; NaN -> 0; +/-Inf and out-of-range values saturate to the target bounds.
// get_uint64 negative values that fit in int64_t wrap; below INT64_MIN -> 0.

inline int64_t item_proxy::float_to_i64(double x) {
    if (std::isnan(x)) return 0;
    if (x >= 9223372036854775808.0)   // 2^63
        return std::numeric_limits<int64_t>::max();
    if (x < -9223372036854775808.0)   // -2^63
        return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(std::llround(x));
}

inline uint64_t item_proxy::float_to_u64(double x) {
    if (std::isnan(x)) return 0;
    if (x >= 18446744073709551616.0)  // 2^64
        return std::numeric_limits<uint64_t>::max();
    if (x < -9223372036854775808.0)   // below INT64_MIN
        return 0;
    if (x < 0.0)
        return static_cast<uint64_t>(static_cast<int64_t>(std::llround(x)));
    return static_cast<uint64_t>(std::round(x));
}

inline int64_t item_proxy::loose_i64(const decoded_item& di, decoder& dec) {
    switch (di.type) {
    case cbor_type::int64:    return di.value.int64_val;
    case cbor_type::uint64:   return static_cast<int64_t>(di.value.uint64_val);
    case cbor_type::double_v: return float_to_i64(di.value.double_val);
    case cbor_type::float_v:  return float_to_i64(static_cast<double>(di.value.float_val));
    case cbor_type::none:
        dec.raise_label_not_found();
        return 0;
    default:
        dec.raise_type_error();
        return 0;
    }
}

inline uint64_t item_proxy::loose_u64(const decoded_item& di, decoder& dec) {
    switch (di.type) {
    case cbor_type::uint64:   return di.value.uint64_val;
    case cbor_type::int64:    return static_cast<uint64_t>(di.value.int64_val);
    case cbor_type::double_v: return float_to_u64(di.value.double_val);
    case cbor_type::float_v:  return float_to_u64(static_cast<double>(di.value.float_val));
    case cbor_type::none:
        dec.raise_label_not_found();
        return 0;
    default:
        dec.raise_type_error();
        return 0;
    }
}

inline double item_proxy::loose_f64(const decoded_item& di, decoder& dec) {
    switch (di.type) {
    case cbor_type::double_v: return di.value.double_val;
    case cbor_type::float_v:  return static_cast<double>(di.value.float_val);
    case cbor_type::int64:    return static_cast<double>(di.value.int64_val);
    case cbor_type::uint64:   return static_cast<double>(di.value.uint64_val);
    case cbor_type::none:
        dec.raise_label_not_found();
        return 0.0;
    default:
        dec.raise_type_error();
        return 0.0;
    }
}

inline decoded_item item_proxy::fetch_item() const {
    dec_->require_current_scope(scope_id_);
    // A context already in error must not consume another item; this mirrors
    // the entry check of the QCBOR Convert* functions this replaced.
    if (dec_->ctx_.uLastError != QCBOR_SUCCESS) {
        dec_->auto_rewind_check();   // throws
        return {};
    }

    QCBORItem item{};
    if (is_int_label_) {
        QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                  QCBOR_TYPE_ANY, &item);
    } else if (has_text_label_) {
        QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                   QCBOR_TYPE_ANY, &item);
    } else {
        // Array scalars are already cached. An uncached, unlabelled proxy
        // is a container whose header must be left for as_map()/as_array().
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    return decoder::convert_item(item);
}

inline int64_t item_proxy::get_int64() const {
    if (has_cached_)
        return loose_i64(cached_, *dec_);
    return loose_i64(fetch_item(), *dec_);
}

inline uint64_t item_proxy::get_uint64() const {
    if (has_cached_)
        return loose_u64(cached_, *dec_);
    return loose_u64(fetch_item(), *dec_);
}

inline double item_proxy::get_double() const {
    if (has_cached_)
        return loose_f64(cached_, *dec_);
    return loose_f64(fetch_item(), *dec_);
}

inline int64_t item_proxy::as_int64() const {
    if (has_cached_) { check_cache_type(cbor_type::int64); return cached_.value.int64_val; }
    const decoded_item di = fetch_item();
    if (di.type != cbor_type::int64) {
        dec_->raise_type_error();
    }
    return di.value.int64_val;
}

inline uint64_t item_proxy::as_uint64() const {
    if (has_cached_) { check_cache_type(cbor_type::uint64); return cached_.value.uint64_val; }
    const decoded_item di = fetch_item();
    if (di.type != cbor_type::uint64) {
        dec_->raise_type_error();
    }
    return di.value.uint64_val;
}

inline std::string_view item_proxy::as_string() const {
    if (has_cached_) { check_cache_type(cbor_type::text_string); return cached_.value.text; }
    dec_->require_current_scope(scope_id_);
    UsefulBufC text{nullptr, 0};
    if (is_int_label_) {
        QCBORDecode_GetTextStringInMapN(dec_->raw_ctx(), int_label_, &text);
    } else if (has_text_label_) {
        QCBORDecode_GetTextStringInMapSZ(dec_->raw_ctx(), str_label_.c_str(), &text);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    return {static_cast<const char*>(text.ptr), text.len};
}

inline const_byte_span item_proxy::as_bytes() const {
    if (has_cached_) { check_cache_type(cbor_type::byte_string); return cached_.value.bytes; }
    dec_->require_current_scope(scope_id_);
    UsefulBufC bytes{nullptr, 0};
    if (is_int_label_) {
        QCBORDecode_GetByteStringInMapN(dec_->raw_ctx(), int_label_, &bytes);
    } else if (has_text_label_) {
        QCBORDecode_GetByteStringInMapSZ(dec_->raw_ctx(), str_label_.c_str(), &bytes);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    return {static_cast<const uint8_t*>(bytes.ptr), bytes.len};
}

inline double item_proxy::as_double() const {
    if (has_cached_) { check_cache_type(cbor_type::double_v); return cached_.value.double_val; }
    const decoded_item di = fetch_item();
    if (di.type != cbor_type::double_v) {
        dec_->raise_type_error();
    }
    return di.value.double_val;
}

inline bool item_proxy::as_bool() const {
    if (has_cached_) { check_cache_type(cbor_type::true_v); return cached_.value.bool_val; }
    dec_->require_current_scope(scope_id_);
    bool v = false;
    if (is_int_label_) {
        QCBORDecode_GetBoolInMapN(dec_->raw_ctx(), int_label_, &v);
    } else if (has_text_label_) {
        QCBORDecode_GetBoolInMapSZ(dec_->raw_ctx(), str_label_.c_str(), &v);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    return v;
}

// ── item_proxy sub-structures ──

inline void item_proxy::check_pending_container(cbor_type expected) const {
    if (!container_state_ || !container_state_->pending ||
        container_state_->consumed) {
        throw error(errc::unexpected_type,
                    "container proxy has already been consumed");
    }
    if (expected != cbor_type::any && container_state_->type != expected) {
        throw error(errc::unexpected_type,
                    "container proxy kind does not match the value");
    }
    // The recorded header offset catches a cursor that moved away from the
    // pending container without entering it.
    if (UsefulInputBuf_Tell(&dec_->raw_ctx()->InBuf) != container_state_->offset) {
        throw error(errc::unexpected_type,
                    "array cursor is no longer at the pending container");
    }
}

inline void item_proxy::mark_container_consumed() noexcept {
    if (container_state_) {
        container_state_->pending = false;
        container_state_->consumed = true;
    }
}

inline map_scope item_proxy::as_map() {
    if (is_special_text_key())
        throw error(errc::unexpected_type,
                    "empty or NUL-containing text key cannot be entered as a container");
    dec_->require_current_scope(scope_id_);
    const bool chained = static_cast<bool>(chain_);

    // Validate the value kind BEFORE any Enter* call. A cached scalar proxy
    // has no label, so an unchecked EnterMap would consume whatever follows
    // it in the stream instead of the scalar itself.
    if (has_cached_) {
        check_cache_type(cbor_type::map);
    } else if (!is_int_label_ && !has_text_label_) {
        check_pending_container(cbor_type::map);
    }

    if (is_int_label_) {
        QCBORItem check{};
        QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                  QCBOR_TYPE_MAP, &check);
        dec_->auto_rewind_check();
        QCBORDecode_EnterMapFromMapN(dec_->raw_ctx(), int_label_);
    } else if (has_text_label_) {
        QCBORItem check{};
        QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                   QCBOR_TYPE_MAP, &check);
        dec_->auto_rewind_check();
        QCBORDecode_EnterMapFromMapSZ(dec_->raw_ctx(), str_label_.c_str());
    } else {
        QCBORDecode_EnterMap(dec_->raw_ctx(), nullptr);
    }
    dec_->auto_rewind_check();
    mark_container_consumed();
    dec_->map_depth_++;
    const decoder::scope_id child_id = dec_->push_scope();
    map_scope ms = chained ? map_scope{*dec_, child_id, chain_}
                           : map_scope{*dec_, child_id};
    if (dec_->force_prefetch_)
        ms.prefetch();
    return ms;
}

inline array_scope item_proxy::as_array() {
    if (is_special_text_key())
        throw error(errc::unexpected_type,
                    "empty or NUL-containing text key cannot be entered as a container");
    dec_->require_current_scope(scope_id_);
    const bool chained = static_cast<bool>(chain_);

    // See as_map(): reject a non-array value before touching the cursor.
    if (has_cached_) {
        check_cache_type(cbor_type::array);
    } else if (!is_int_label_ && !has_text_label_) {
        check_pending_container(cbor_type::array);
    }

    QCBORItem item{};
    if (is_int_label_) {
        QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                  QCBOR_TYPE_ARRAY, &item);
        dec_->auto_rewind_check();
        QCBORDecode_EnterArrayFromMapN(dec_->raw_ctx(), int_label_);
    } else if (has_text_label_) {
        QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                   QCBOR_TYPE_ARRAY, &item);
        dec_->auto_rewind_check();
        QCBORDecode_EnterArrayFromMapSZ(dec_->raw_ctx(), str_label_.c_str());
    } else {
        QCBORDecode_EnterArray(dec_->raw_ctx(), &item);
    }
    dec_->auto_rewind_check();
    mark_container_consumed();
    dec_->array_depth_++;
    dec_->array_count_ = item.val.uCount;
    dec_->array_indefinite_ = (item.val.uCount == UINT16_MAX);
    const decoder::scope_id child_id = dec_->push_scope();
    array_scope as = chained ? array_scope{*dec_, child_id, chain_}
                             : array_scope{*dec_, child_id};
    return as;
}

// ── item_proxy tagged getters ──

// Mirror QCBOR's CheckTagRequirement for cached items: extra tags require
// allow_additional; must_be_tag checks the tagged type; otherwise the
// content type is tried first, must_not_be_tag fails, and optional_tag
// falls back to the tagged type.
inline bool item_proxy::tag_requirement_ok(
        const decoded_item& di,
        std::initializer_list<cbor_type> tagged,
        std::initializer_list<cbor_type> content,
        tag_requirement req) {
    const uint8_t r = static_cast<uint8_t>(req);
    const uint8_t base = r & static_cast<uint8_t>(
        ~static_cast<uint8_t>(tag_requirement::allow_additional));
    const bool allow_extra =
        (r & static_cast<uint8_t>(tag_requirement::allow_additional)) != 0;

    if (!allow_extra && di.tag_count != 0)
        return false;

    auto in = [](cbor_type t, std::initializer_list<cbor_type> list) {
        for (cbor_type v : list) if (v == t) return true;
        return false;
    };

    if (base == static_cast<uint8_t>(tag_requirement::must_be_tag))
        return in(di.type, tagged);

    if (in(di.type, content))
        return true;

    if (base == static_cast<uint8_t>(tag_requirement::must_not_be_tag))
        return false;

    return in(di.type, tagged);
}

// QCBOR's DecodeDateEpoch / DecodeDaysEpoch: UINT64 is always a date
// overflow; DOUBLE/FLOAT are truncated after an overflow check.
inline int64_t item_proxy::epoch_from_double(double d, decoder& dec) {
    const double dDateMax =
        static_cast<double>(std::numeric_limits<int64_t>::max() - 0x7ff);
    const double dDateMin =
        static_cast<double>(std::numeric_limits<int64_t>::min() + 0x7ff);
    if (std::isnan(d) || d > dDateMax || d < dDateMin) {
        dec.ctx_.uLastError = QCBOR_ERR_DATE_OVERFLOW;
        dec.check_err();
        return 0;
    }
    return static_cast<int64_t>(d);
}

inline int64_t item_proxy::cached_epoch_value(
        const decoded_item& di, decoder& dec) {
    switch (di.type) {
    case cbor_type::date_epoch:
        return di.value.epoch_date_val.seconds;
    case cbor_type::days_epoch:
    case cbor_type::int64:
        return di.value.int64_val;
    case cbor_type::uint64:
        dec.ctx_.uLastError = QCBOR_ERR_DATE_OVERFLOW;
        dec.check_err();
        return 0;
    case cbor_type::double_v:
        return epoch_from_double(di.value.double_val, dec);
    case cbor_type::float_v:
        return epoch_from_double(static_cast<double>(di.value.float_val), dec);
    default:
        dec.raise_type_error();
        return 0;
    }
}

#define QCBORPP_TAGGED_SZ_GETTER(fn_name, spiffy_fn, cached_type) \
inline std::string_view item_proxy::fn_name(tag_requirement tag_req) const { \
    if (has_cached_) { \
        check_cached_present(); \
        if (!tag_requirement_ok(cached_, {cached_type}, \
                                {cbor_type::text_string}, tag_req)) { \
            dec_->raise_type_error(); \
            return {}; \
        } \
        return cached_.value.text; \
    } \
    dec_->require_current_scope(scope_id_); \
    UsefulBufC result{nullptr, 0}; \
    if (is_int_label_) { \
        spiffy_fn##InMapN(dec_->raw_ctx(), int_label_, static_cast<uint8_t>(tag_req), &result); \
    } else if (has_text_label_) { \
        spiffy_fn##InMapSZ(dec_->raw_ctx(), str_label_.c_str(), static_cast<uint8_t>(tag_req), &result); \
    } else { \
        dec_->raise_type_error(); \
    } \
    dec_->auto_rewind_check(); \
    return {static_cast<const char*>(result.ptr), result.len}; \
}

QCBORPP_TAGGED_SZ_GETTER(as_date_string, QCBORDecode_GetDateString,
                         cbor_type::date_string)
QCBORPP_TAGGED_SZ_GETTER(as_days_string, QCBORDecode_GetDaysString,
                         cbor_type::days_string)
QCBORPP_TAGGED_SZ_GETTER(as_uri,         QCBORDecode_GetURI,
                         cbor_type::uri)
QCBORPP_TAGGED_SZ_GETTER(as_b64_text,    QCBORDecode_GetB64,
                         cbor_type::base64)
QCBORPP_TAGGED_SZ_GETTER(as_b64url,      QCBORDecode_GetB64URL,
                         cbor_type::base64url)
QCBORPP_TAGGED_SZ_GETTER(as_regex,       QCBORDecode_GetRegex,
                         cbor_type::regex)

#undef QCBORPP_TAGGED_SZ_GETTER

// ── item_proxy tagged int getters ──

#define QCBORPP_TAGGED_INT_GETTER(fn_name, spiffy_fn, cached_type, ...) \
inline int64_t item_proxy::fn_name(tag_requirement tag_req) const { \
    if (has_cached_) { \
        check_cached_present(); \
        if (!tag_requirement_ok(cached_, {cached_type}, \
                                {__VA_ARGS__}, tag_req)) { \
            dec_->raise_type_error(); \
            return 0; \
        } \
        return cached_epoch_value(cached_, *dec_); \
    } \
    dec_->require_current_scope(scope_id_); \
    int64_t result = 0; \
    if (is_int_label_) { \
        spiffy_fn##InMapN(dec_->raw_ctx(), int_label_, static_cast<uint8_t>(tag_req), &result); \
    } else if (has_text_label_) { \
        spiffy_fn##InMapSZ(dec_->raw_ctx(), str_label_.c_str(), static_cast<uint8_t>(tag_req), &result); \
    } else { \
        dec_->raise_type_error(); \
    } \
    dec_->auto_rewind_check(); \
    return result; \
}

QCBORPP_TAGGED_INT_GETTER(as_date_epoch, QCBORDecode_GetEpochDate,
                          cbor_type::date_epoch,
                          cbor_type::int64, cbor_type::uint64,
                          cbor_type::double_v, cbor_type::float_v)
QCBORPP_TAGGED_INT_GETTER(as_days_epoch,  QCBORDecode_GetEpochDays,
                          cbor_type::days_epoch,
                          cbor_type::int64, cbor_type::uint64)

#undef QCBORPP_TAGGED_INT_GETTER

// ── item_proxy chrono getters ──

inline std::chrono::system_clock::time_point
item_proxy::as_time_point(tag_requirement tag_req) const {
    return std::chrono::system_clock::from_time_t(
        static_cast<std::time_t>(as_date_epoch(tag_req)));
}

inline std::chrono::duration<int64_t, std::ratio<86400>>
item_proxy::as_days_duration(tag_requirement tag_req) const {
    return std::chrono::duration<int64_t, std::ratio<86400>>(as_days_epoch(tag_req));
}

inline const_byte_span item_proxy::as_bignum() const {
    // Cache fast path — convert_item now caches bignum bytes.
    // Array path next() consumes via VGetNext and caches; map path
    // via InMapN/InMapSZ falls through to Spiffy.
    if (has_cached_) {
        check_cached_present();
        // as_bignum has no tag_req parameter: it is always must_be_tag with
        // no additional tags allowed, matching QCBORDecode_GetBignum.
        if (cached_.tag_count != 0) {
            dec_->raise_type_error();
            return {};
        }
        if (cached_.type != cbor_type::pos_bignum &&
            cached_.type != cbor_type::neg_bignum) {
            dec_->raise_type_error();
            return {};
        }
        return cached_.value.bytes;
    }
    // Map-path fallback: use QCBOR Spiffy.
    dec_->require_current_scope(scope_id_);
    UsefulBufC result{nullptr, 0};
    bool is_negative = false;
    if (is_int_label_) {
        QCBORDecode_GetBignumInMapN(dec_->raw_ctx(), int_label_,
            static_cast<uint8_t>(tag_requirement::must_be_tag), &result, &is_negative);
    } else if (has_text_label_) {
        QCBORDecode_GetBignumInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
            static_cast<uint8_t>(tag_requirement::must_be_tag), &result, &is_negative);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    (void)is_negative; // sign is reflected in type(), caller checks pos/neg_bignum
    return {static_cast<const uint8_t*>(result.ptr), result.len};
}

inline bool item_proxy::decimal_or_bigfloat_ok(
        const decoded_item& di, bool is_decimal, tag_requirement req) {
    // Content set is intentionally empty: an untagged two-element array is
    // not accepted as a decimal fraction / bigfloat in either mode.
    if (is_decimal)
        return tag_requirement_ok(
            di, {cbor_type::decimal_fraction,
                 cbor_type::decimal_fraction_pos_bignum,
                 cbor_type::decimal_fraction_neg_bignum},
            {}, req);
    return tag_requirement_ok(
        di, {cbor_type::bigfloat,
             cbor_type::bigfloat_pos_bignum,
             cbor_type::bigfloat_neg_bignum},
        {}, req);
}

inline exp_and_mantissa item_proxy::as_decimal_fraction(tag_requirement tag_req) const {
    // Single path for prefetch, array and lazy access: resolve to a
    // decoded_item (convert_item preserves integer vs raw bignum mantissa)
    // and apply the shared tag rules.
    decoded_item di;
    if (has_cached_) {
        check_cached_present();
        di = cached_;
    } else {
        di = fetch_item();   // throws label_not_found (68) on missing keys
    }
    if (!decimal_or_bigfloat_ok(di, true, tag_req))
        dec_->raise_type_error();
    return di.value.exp_mantissa;
}

inline exp_and_mantissa item_proxy::as_bigfloat(tag_requirement tag_req) const {
    decoded_item di;
    if (has_cached_) {
        check_cached_present();
        di = cached_;
    } else {
        di = fetch_item();
    }
    if (!decimal_or_bigfloat_ok(di, false, tag_req))
        dec_->raise_type_error();
    return di.value.exp_mantissa;
}

inline std::string_view item_proxy::as_mime_data(bool* is_binary, tag_requirement tag_req) const {
    if (has_cached_) {
        check_cached_present();
        // QCBOR tries the text tag spec first, then the binary tag spec.
        if (tag_requirement_ok(cached_, {cbor_type::mime},
                               {cbor_type::text_string}, tag_req)) {
            if (is_binary) *is_binary = false;
            return cached_.value.text;
        }
        if (tag_requirement_ok(cached_, {cbor_type::binary_mime},
                               {cbor_type::byte_string}, tag_req)) {
            if (is_binary) *is_binary = true;
            const auto& b = cached_.value.bytes;
            return b.empty() ? std::string_view{}
                             : std::string_view(
                                   reinterpret_cast<const char*>(b.data()),
                                   b.size());
        }
        dec_->raise_type_error();
        return {};
    }
    UsefulBufC result{nullptr, 0};
    bool is_tag257 = false;
    dec_->require_current_scope(scope_id_);
    if (is_int_label_) {
        QCBORDecode_GetMIMEMessageInMapN(dec_->raw_ctx(), int_label_, static_cast<uint8_t>(tag_req), &result, &is_tag257);
    } else if (has_text_label_) {
        QCBORDecode_GetMIMEMessageInMapSZ(dec_->raw_ctx(), str_label_.c_str(), static_cast<uint8_t>(tag_req), &result, &is_tag257);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    if (is_binary) *is_binary = is_tag257;
    return {static_cast<const char*>(result.ptr), result.len};
}

inline const_byte_span item_proxy::as_uuid(tag_requirement tag_req) const {
    if (has_cached_) {
        check_cached_present();
        if (!tag_requirement_ok(cached_, {cbor_type::uuid},
                                {cbor_type::byte_string}, tag_req)) {
            dec_->raise_type_error();
            return {};
        }
        if (cached_.value.bytes.size() != 16) {
            dec_->raise_type_error();
            return {};
        }
        return cached_.value.bytes;
    }
    UsefulBufC result{nullptr, 0};
    dec_->require_current_scope(scope_id_);
    if (is_int_label_) {
        QCBORDecode_GetBinaryUUIDInMapN(dec_->raw_ctx(), int_label_, static_cast<uint8_t>(tag_req), &result);
    } else if (has_text_label_) {
        QCBORDecode_GetBinaryUUIDInMapSZ(dec_->raw_ctx(), str_label_.c_str(), static_cast<uint8_t>(tag_req), &result);
    } else {
        dec_->raise_type_error();
    }
    dec_->auto_rewind_check();
    if (result.len != 16) {
        dec_->raise_type_error();
        return {};
    }
    return {static_cast<const uint8_t*>(result.ptr), result.len};
}

// ── item_proxy type queries ──

inline cbor_type item_proxy::type() const {
    if (has_cached_)
        return cached_.type;

    dec_->require_current_scope(scope_id_);
    if (is_int_label_ || has_text_label_) {
        QCBORItem item;
        if (is_int_label_) {
            QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                      QCBOR_TYPE_ANY, &item);
        } else {
            QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                       QCBOR_TYPE_ANY, &item);
        }
        dec_->auto_rewind_check();
        return static_cast<cbor_type>(item.uDataType);
    }

    check_pending_container();
    return container_state_->type;
}

inline bool item_proxy::is_int64()  const { return type() == cbor_type::int64; }
inline bool item_proxy::is_uint64() const { return type() == cbor_type::uint64; }
inline bool item_proxy::is_double() const { return type() == cbor_type::double_v; }
inline bool item_proxy::is_float()  const { return type() == cbor_type::float_v; }
inline bool item_proxy::is_string() const { return type() == cbor_type::text_string; }
inline bool item_proxy::is_bytes()  const { return type() == cbor_type::byte_string; }
inline bool item_proxy::is_bool()   const {
    auto t = type(); return t == cbor_type::true_v || t == cbor_type::false_v;
}
inline bool item_proxy::is_bool_true()  const { return type() == cbor_type::true_v; }
inline bool item_proxy::is_bool_false() const { return type() == cbor_type::false_v; }
inline bool item_proxy::is_null()   const { return type() == cbor_type::null_v; }
inline bool item_proxy::is_undef()  const { return type() == cbor_type::undef_v; }
inline bool item_proxy::is_map()    const { return type() == cbor_type::map; }
inline bool item_proxy::is_array()  const { return type() == cbor_type::array; }
inline bool item_proxy::is_simple() const {
    return type() == cbor_type::unknown_simple;
}
inline bool item_proxy::is_container() const {
    auto t = type(); return t == cbor_type::map || t == cbor_type::array;
}

inline bool item_proxy::is_known_tagged_type(cbor_type t) noexcept {
    const auto v = static_cast<uint8_t>(t);
    // Tagged types: bignums (9-12), decimal_fraction/bigfloat (14-19),
    // wrapped_cbor (36) / wrapped_cbor_sequence (75), text-tag group (44-49),
    // binary_mime/days (76-78)
    return (v >= 9 && v <= 12) || (v >= 14 && v <= 19)
        || v == 36 || (v >= 44 && v <= 49) || v == 75 || (v >= 76 && v <= 78);
}

inline item_proxy::tag_status
item_proxy::tag_status_of(const decoded_item& di, QCBORDecodeContext* ctx) {
    if (di.tag_count != 0) {
#ifndef QCBOR_DISABLE_TAGS
        if (ctx != nullptr) {
            QCBORItem tmp{};
            tmp.uDataType = static_cast<uint8_t>(di.type);
            for (unsigned i = 0; i < 4; ++i)
                tmp.uTags[i] = di.uTags[i];
            const uint64_t t = QCBORDecode_GetNthTag(
                ctx, &tmp, static_cast<uint32_t>(di.tag_count - 1));
            if (t != CBOR_TAG_INVALID64)
                return {true, std::optional<uint64_t>(t)};
        }
#else
        (void)ctx;
#endif
        return {true, std::nullopt};
    }

    switch (di.type) {
    case cbor_type::date_string:            return {true, std::optional<uint64_t>(0)};
    case cbor_type::date_epoch:            return {true, std::optional<uint64_t>(1)};
    case cbor_type::pos_bignum:            return {true, std::optional<uint64_t>(2)};
    case cbor_type::neg_bignum:            return {true, std::optional<uint64_t>(3)};
    case cbor_type::decimal_fraction:
    case cbor_type::decimal_fraction_pos_bignum:
    case cbor_type::decimal_fraction_neg_bignum:
        return {true, std::optional<uint64_t>(4)};
    case cbor_type::bigfloat:
    case cbor_type::bigfloat_pos_bignum:
    case cbor_type::bigfloat_neg_bignum:
        return {true, std::optional<uint64_t>(5)};
    case cbor_type::wrapped_cbor:          return {true, std::optional<uint64_t>(24)};
    case cbor_type::wrapped_cbor_sequence: return {true, std::optional<uint64_t>(63)};
    case cbor_type::uri:                   return {true, std::optional<uint64_t>(32)};
    case cbor_type::base64url:             return {true, std::optional<uint64_t>(33)};
    case cbor_type::base64:                return {true, std::optional<uint64_t>(34)};
    case cbor_type::regex:                 return {true, std::optional<uint64_t>(35)};
    case cbor_type::mime:                  return {true, std::optional<uint64_t>(36)};
    case cbor_type::binary_mime:           return {true, std::optional<uint64_t>(257)};
    case cbor_type::uuid:                  return {true, std::optional<uint64_t>(37)};
    case cbor_type::days_epoch:            return {true, std::optional<uint64_t>(100)};
    case cbor_type::days_string:           return {true, std::optional<uint64_t>(1004)};
    default:
        return {is_known_tagged_type(di.type), std::nullopt};
    }
}

inline item_proxy::tag_status item_proxy::current_tag_status() const {
    if (has_cached_)
        return tag_status_of(cached_, dec_->raw_ctx());

    dec_->require_current_scope(scope_id_);
    QCBORItem item{};
    if (is_int_label_) {
        QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                  QCBOR_TYPE_ANY, &item);
        dec_->auto_rewind_check();
    } else if (has_text_label_) {
        QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                   QCBOR_TYPE_ANY, &item);
        dec_->auto_rewind_check();
    } else {
        check_pending_container();
        const QCBORError e = QCBORDecode_PeekNext(dec_->raw_ctx(), &item);
        if (e != QCBOR_SUCCESS)
            throw error(static_cast<errc>(e));
    }

    const decoded_item di = decoder::convert_item(item);
    return tag_status_of(di, dec_->raw_ctx());
}

inline bool item_proxy::is_tag() const {
    return current_tag_status().has_tag;
}

inline std::optional<uint64_t> item_proxy::tag_number() {
    // A pending array element has no label to resolve. Peek at its header
    // just as is_tag() does, leaving it available for as_map()/as_array().
    if (!has_cached_ && !container_state_)
        resolve(); // may throw if out of scope
    return current_tag_status().number;
}

// ── item_proxy nested key chaining ──

inline item_proxy item_proxy::enter_child(bool int_subkey, int64_t ikey,
                                          std::string_view skey) {
    if (is_special_text_key())
        throw error(errc::unexpected_type,
                    "empty or NUL-containing text key cannot be entered as a container");
    dec_->require_current_scope(scope_id_);
    if (is_int_label_) {
        QCBORDecode_EnterMapFromMapN(dec_->raw_ctx(), int_label_);
    } else if (has_text_label_) {
        QCBORDecode_EnterMapFromMapSZ(dec_->raw_ctx(), str_label_.c_str());
    } else {
        // Only a pending array element can enter an unlabelled map.
        check_pending_container(cbor_type::map);
        QCBORDecode_EnterMap(dec_->raw_ctx(), nullptr);
    }
    // EnterMap leaves QCBOR's error state set when the value is missing or
    // not a map. Classify it with the shared recovery rules before touching
    // wrapper depth/scope bookkeeping: recoverable errors are rewound when
    // enabled and thrown; hard errors stay sticky. On success this also
    // rewinds the newly entered map so key lookups start at its beginning.
    dec_->auto_rewind_check();
    mark_container_consumed();
    dec_->map_depth_++;
    const decoder::scope_id child_id = dec_->push_scope();
    auto seg = std::make_shared<decoder::chain_segment>(chain_, *dec_, child_id);

    item_proxy p = int_subkey
        ? item_proxy{*dec_, {}, true, ikey, child_id}
        : item_proxy{*dec_, std::string(skey), false, 0, child_id};
    if (!int_subkey && (skey.empty() || skey.find('\0') != std::string_view::npos)) {
        p = item_proxy{*dec_, dec_->lookup_text_item(skey), std::string(skey), child_id};
    }
    p.chain_ = std::move(seg);
    return p;
}

inline item_proxy item_proxy::operator[](std::string_view subkey) {
    return enter_child(false, 0, subkey);
}

inline item_proxy item_proxy::operator[](int64_t subkey) {
    return enter_child(true, subkey, {});
}

inline item_proxy item_proxy::operator[](const char* subkey) {
    return (*this)[std::string_view(subkey)];
}

// ── item_proxy lifecycle observability ──

inline bool item_proxy::is_resolved() const noexcept {
    return has_cached_;
}

inline void item_proxy::resolve() {
    if (has_cached_) return;

    if (is_int_label_ || has_text_label_)
        dec_->require_current_scope(scope_id_);
    QCBORItem item;
    if (is_int_label_) {
        QCBORDecode_GetItemInMapN(dec_->raw_ctx(), int_label_,
                                  QCBOR_TYPE_ANY, &item);
        dec_->auto_rewind_check();
    } else if (has_text_label_) {
        QCBORDecode_GetItemInMapSZ(dec_->raw_ctx(), str_label_.c_str(),
                                   QCBOR_TYPE_ANY, &item);
        dec_->auto_rewind_check();
    } else {
        // Bare proxy — nothing to resolve (will fail on access)
        return;
    }
    cached_ = dec_->convert_item(item);
    has_cached_ = true;
}

// ============================================================================
// decoder static/private method implementations
// ============================================================================

inline decoded_item decoder::lookup_text_item(std::string_view key) {
    QCBORItem search[2] = {};
    search[0].uDataType  = QCBOR_TYPE_ANY;
    search[0].uLabelType = QCBOR_TYPE_TEXT_STRING;
    search[0].label.string = UsefulBufC{key.data(), key.size()};
    search[1].uLabelType = QCBOR_TYPE_NONE;

    QCBORDecode_GetItemsInMap(&ctx_, search);
    // Missing keys come back as QCBOR_TYPE_NONE without an error; duplicate
    // labels set 62 and must go through the shared classification so the
    // duplicate is recorded, the map is rewound when enabled, and the next
    // lookup is not poisoned. Hard errors stay sticky.
    auto_rewind_check();
    return convert_item(search[0]);
}

inline decoded_item decoder::convert_item(const QCBORItem& item) {
    // QCBOR marks a not-found entry (and some error paths) by zeroing only
    // uDataType and uLabelType; the surrounding struct can still carry a
    // zeroed tag array that must not be counted as four valid tags.
    if (item.uDataType == QCBOR_TYPE_NONE)
        return decoded_item{};

    decoded_item di;
    di.type = static_cast<cbor_type>(item.uDataType);
    di.label_type = static_cast<cbor_type>(item.uLabelType);
    di.nesting_level = item.uNestingLevel;
    di.next_nesting_level = item.uNextNestLevel;
    di.data_allocated = item.uDataAlloc != 0;
    di.label_allocated = item.uLabelAlloc != 0;

    switch (item.uLabelType) {
    case QCBOR_TYPE_TEXT_STRING:
        di.label.text_label = std::string_view(
            static_cast<const char*>(item.label.string.ptr),
            item.label.string.len);
        break;
    case QCBOR_TYPE_INT64:
        di.label.int64_label = item.label.int64;
        break;
    case QCBOR_TYPE_UINT64:
        di.label.uint64_label = item.label.uint64;
        break;
    default:
        break;
    }

#ifndef QCBOR_DISABLE_TAGS
    // Preserve raw tag codes (known tags are folded into uDataType).
    for (uint32_t i = 0; i < QCBOR_MAX_TAGS_PER_ITEM; ++i) {
        di.uTags[i] = item.uTags[i];
        if (item.uTags[i] == CBOR_TAG_INVALID16)
            break;
        ++di.tag_count;
    }
#endif

    switch (item.uDataType) {
    case QCBOR_TYPE_INT64:
        di.value.int64_val = item.val.int64;
        break;
    case QCBOR_TYPE_UINT64:
        di.value.uint64_val = item.val.uint64;
        break;
    case QCBOR_TYPE_DOUBLE:
        di.value.double_val = item.val.dfnum;
        break;
    case QCBOR_TYPE_FLOAT:
        di.value.float_val = item.val.fnum;
        break;
    case QCBOR_TYPE_TRUE:
        di.value.bool_val = true;
        break;
    case QCBOR_TYPE_FALSE:
        di.value.bool_val = false;
        break;
    case QCBOR_TYPE_NULL:
    case QCBOR_TYPE_UNDEF:
        // null and undef carry no payload; leave value at its default state.
        // value.bytes is the union's first member, so the default
        // initialization already gives data() == nullptr and size() == 0.
        break;
    case QCBOR_TYPE_TEXT_STRING:
        di.value.text = std::string_view(
            static_cast<const char*>(item.val.string.ptr),
            item.val.string.len);
        break;
    case QCBOR_TYPE_BYTE_STRING:
    case QCBOR_TYPE_BINARY_MIME:
        di.value.bytes = const_byte_span(
            static_cast<const uint8_t*>(item.val.string.ptr),
            item.val.string.len);
        break;
    // Wrapped CBOR (tag 24) and wrapped CBOR sequence (tag 63): QCBOR keeps
    // the wrapped content bytes in val.string. (The upstream macro names use
    // the QBCOR_TYPE_ spelling.)
    case QBCOR_TYPE_WRAPPED_CBOR:
    case QBCOR_TYPE_WRAPPED_CBOR_SEQUENCE:
        di.value.bytes = const_byte_span(
            static_cast<const uint8_t*>(item.val.string.ptr),
            item.val.string.len);
        break;
    // Spiffy tagged types — carry text or byte data
    case QCBOR_TYPE_URI:
    case QCBOR_TYPE_BASE64URL:
    case QCBOR_TYPE_BASE64:
    case QCBOR_TYPE_REGEX:
    case QCBOR_TYPE_MIME:
    case QCBOR_TYPE_DATE_STRING:
    case QCBOR_TYPE_DAYS_STRING:
        di.value.text = std::string_view(
            static_cast<const char*>(item.val.string.ptr),
            item.val.string.len);
        break;
    case QCBOR_TYPE_UUID:
        di.value.bytes = const_byte_span(
            static_cast<const uint8_t*>(item.val.string.ptr),
            item.val.string.len);
        break;
    case QCBOR_TYPE_DATE_EPOCH:
        di.value.epoch_date_val.seconds = item.val.epochDate.nSeconds;
#ifndef USEFULBUF_DISABLE_ALL_FLOAT
        di.value.epoch_date_val.fraction = item.val.epochDate.fSecondsFraction;
#endif
        break;
    case QCBOR_TYPE_DAYS_EPOCH:
        di.value.int64_val = item.val.epochDays;
        break;
    case QCBOR_TYPE_UKNOWN_SIMPLE:
        di.value.simple_val = item.val.uSimple;
        break;
    // Semantic tagged types — bignum (was missing from cache, caused
    // array-path getter failures since the cursor had moved past the item).
    case QCBOR_TYPE_POSBIGNUM:
    case QCBOR_TYPE_NEGBIGNUM:
        di.value.bytes = const_byte_span(
            static_cast<const uint8_t*>(item.val.bigNum.ptr),
            item.val.bigNum.len);
        break;
    // Decimal fraction / bigfloat with integer mantissa
    case QCBOR_TYPE_DECIMAL_FRACTION:
    case QCBOR_TYPE_BIGFLOAT:
        di.value.exp_mantissa = exp_and_mantissa(
            item.val.expAndMantissa.nExponent,
            item.val.expAndMantissa.Mantissa.nInt);
        break;
    // Decimal fraction / bigfloat with bignum mantissa
    case QCBOR_TYPE_DECIMAL_FRACTION_POS_BIGNUM:
    case QCBOR_TYPE_DECIMAL_FRACTION_NEG_BIGNUM:
    case QCBOR_TYPE_BIGFLOAT_POS_BIGNUM:
    case QCBOR_TYPE_BIGFLOAT_NEG_BIGNUM:
        di.value.exp_mantissa = exp_and_mantissa::from_bignum(
            item.val.expAndMantissa.nExponent,
            const_byte_span(
                static_cast<const uint8_t*>(item.val.expAndMantissa.Mantissa.bigNum.ptr),
                item.val.expAndMantissa.Mantissa.bigNum.len));
        break;
    default:
        // For other types, we just have the type info
        break;
    }

    return di;
}

inline std::error_code decoder::get_items_in_map(const std::vector<item_spec>& specs,
                                                   std::vector<decoded_item>& out) {
    return impl_get_items_in_map(specs, out);
}

inline std::error_code decoder::validate_item_specs(
        const std::vector<item_spec>& specs) {
    for (const item_spec& spec : specs) {
        // Reject on the pointer, not on the first character: an empty text
        // label ("") is a valid CBOR map key.
        if (!spec.is_int_label && spec.label_str == nullptr)
            return make_error_code(errc::unexpected_type);
    }
    return {};
}

inline void decoder::fill_spec_item(const item_spec& spec, QCBORItem& out) {
    out = QCBORItem{};
    if (spec.is_int_label) {
        out.uLabelType = QCBOR_TYPE_INT64;
        out.label.int64 = spec.label_int;
    } else {
        // Validated beforehand: label_str is non-null here.
        out.uLabelType = QCBOR_TYPE_TEXT_STRING;
        out.label.string.ptr = spec.label_str;
        out.label.string.len = strlen(spec.label_str);
    }
    out.uDataType = static_cast<uint8_t>(spec.type);
}

inline std::error_code decoder::get_items_in_map_chunked(
        const std::vector<item_spec>& specs,
        std::vector<decoded_item>& out) {
    // QCBOR v1.2 tracks matched requests in one uint64_t bitmap
    // (MapSearch's uFoundItemBitMap). More than 64 specs in one call shifts
    // past bit 63: the wrapped bit aliases an earlier request, which either
    // reports a false duplicate label (62) or leaves missing items marked as
    // found. Query in chunks of at most 64 specs; MapSearch rewinds to the
    // map start on each call, so later chunks re-scan the same entered map.
    constexpr size_t kMaxSpecsPerCall = 64;

    out.clear();
    if (specs.empty()) return {};

    // Validate the whole batch before issuing any QCBOR call so an invalid
    // spec never yields partial results or side effects on the context.
    if (const std::error_code spec_ec = validate_item_specs(specs))
        return spec_ec;

    out.reserve(specs.size());

    std::vector<QCBORItem> items;
    for (size_t first = 0; first < specs.size(); first += kMaxSpecsPerCall) {
        const size_t count = (specs.size() - first < kMaxSpecsPerCall)
                                 ? (specs.size() - first)
                                 : kMaxSpecsPerCall;
        // Zero-initialize: the trailing entry is the QCBOR_TYPE_NONE sentinel.
        items.assign(count + 1, QCBORItem{});
        for (size_t i = 0; i < count; ++i)
            fill_spec_item(specs[first + i], items[i]);

        QCBORDecode_GetItemsInMap(&ctx_, items.data());
        // Reuse the shared recovery classification: recoverable errors are
        // rewound (clearing uLastError) when auto-rewind is enabled,
        // duplicate labels stay recorded, hard errors stay sticky.
        const uint8_t err = classify_lookup_error();
        if (err != QCBOR_SUCCESS) {
            out.clear();   // never expose a partial batch on error
            return make_error_code(static_cast<errc>(err));
        }

        for (size_t i = 0; i < count; ++i) {
            // QCBOR marks a not-found request by zeroing only uDataType and
            // uLabelType, leaving the zeroed search template's tag array;
            // convert_item() turns a NONE entry into a clean empty item.
            out.push_back(convert_item(items[i]));
        }
    }
    return {};
}

inline std::error_code decoder::impl_get_items_in_map(
        const std::vector<item_spec>& specs,
        std::vector<decoded_item>& out) {

    out.clear();
    if (specs.empty())
        return {};

    // Validate before EnterMap: a malformed request must not leave the
    // context inside an entered map (error_state()/finish() stay clean).
    if (const std::error_code spec_ec = validate_item_specs(specs))
        return spec_ec;

    // Enter the map first (GetItemsInMap requires the context positioned at a map)
    QCBORDecode_EnterMap(&ctx_, nullptr);
    QCBORError enterErr = QCBORDecode_GetError(&ctx_);
    if (enterErr != QCBOR_SUCCESS) {
        classify_lookup_error();
        return make_error_code(static_cast<errc>(enterErr));
    }
    ++map_depth_;
    const scope_id sid = push_scope();

    const std::error_code ec = get_items_in_map_chunked(specs, out);
    if (ec) {
        // Recoverable errors were already rewound/cleared by the chunked
        // classification; exit the map so the decoder stays usable and the
        // wrapper bookkeeping is balanced. With a sticky hard error (or
        // auto-rewind off) QCBOR's ExitMap is a no-op and the error stays.
        QCBORDecode_ExitMap(&ctx_);
        --map_depth_;
        pop_scope();
        // If the state is clean, reset the cursor to the start of the
        // enclosing container (or the input) so the map can be entered again.
        // A duplicate-label failure keeps the cursor at the map end: the
        // duplicate is recorded in duplicate_keys_seen_ (finish still reports
        // 62) and a clean QCBOR finish must not turn into extra_bytes.
        if (ctx_.uLastError == QCBOR_SUCCESS && ec != errc::duplicate_label)
            QCBORDecode_Rewind(&ctx_);
        return ec;
    }

    // ExitMap after GetItemsInMap (it consumes map items but doesn't exit)
    ctx_.uLastError = QCBOR_SUCCESS;
    QCBORDecode_ExitMap(&ctx_);
    QCBORError err = QCBORDecode_GetError(&ctx_);
    --map_depth_;
    pop_scope();
    return err == QCBOR_SUCCESS ? std::error_code{}
                                 : make_error_code(static_cast<errc>(err));
}

// ============================================================================
// map_scope template members (defined after item_proxy for GCC completeness)
// ============================================================================

template<typename T>
inline auto map_scope::get_or(std::string_view key, T def) const {
    return (*this)[key].get_or(std::move(def));
}

template<typename T>
inline auto map_scope::get_or(int64_t key, T def) const {
    return (*this)[key].get_or(std::move(def));
}

template<typename T>
inline std::optional<T> map_scope::try_get(std::string_view key) const {
    return (*this)[key].template try_get<T>();
}

template<typename T>
inline std::optional<T> map_scope::try_get(int64_t key) const {
    return (*this)[key].template try_get<T>();
}

} // namespace qcborpp

#endif // QCBORPP_DECODER_HPP
