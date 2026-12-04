/*
 * qcborpp/uuid.hpp -- UUID text parsing helpers
 *
 * Copyright (c) 2024
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef QCBORPP_UUID_HPP
#define QCBORPP_UUID_HPP

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <system_error>

namespace qcborpp {

/**
 * Parse a textual UUID into 16 raw bytes.
 *
 * Accepts the canonical 8-4-4-4-12 form with hyphens, the 32-hex-digit
 * form without hyphens, and an optional "urn:uuid:" prefix.  Hex digits
 * may be upper or lower case.
 *
 * @param text  Textual UUID.
 * @param out   Receives the 16 bytes on success.
 * @return true on success, false on bad length, bad hyphen position, or
 *         non-hex characters.
 */
inline bool parse_uuid_text(std::string_view text, uint8_t out[16]) noexcept {
    if (text.size() >= 9 && text.substr(0, 9) == "urn:uuid:")
        text.remove_prefix(9);

    std::array<char, 32> hex{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '-') {
            if (text.size() != 36 ||
                (i != 8 && i != 13 && i != 18 && i != 23))
                return false;
            continue;
        }
        if (n == hex.size())
            return false;
        hex[n++] = text[i];
    }
    if (n != 32)
        return false;

    uint64_t hi = 0;
    uint64_t lo = 0;
    const char* first = hex.data();
    const char* middle = first + 16;
    const char* last = first + 32;

    auto r1 = std::from_chars(first, middle, hi, 16);
    auto r2 = std::from_chars(middle, last, lo, 16);
    if (r1.ec != std::errc{} || r1.ptr != middle ||
        r2.ec != std::errc{} || r2.ptr != last)
        return false;

    for (int i = 0; i < 8; ++i) {
        out[i]     = static_cast<uint8_t>(hi >> (56 - 8 * i));
        out[8 + i] = static_cast<uint8_t>(lo >> (56 - 8 * i));
    }
    return true;
}

} // namespace qcborpp

#endif // QCBORPP_UUID_HPP
