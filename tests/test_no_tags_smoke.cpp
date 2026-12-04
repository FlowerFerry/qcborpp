/*
 * tests/test_no_tags_smoke.cpp
 *
 * Smoke test for a QCBOR_DISABLE_TAGS build.  Only tag-free types are
 * exercised; this file must compile and run with QCBOR_DISABLE_TAGS.
 */
#include <qcborpp/qcborpp.hpp>

int main() {
    qcborpp::dynamic_encoder enc;
    enc.open_map();
    enc.add_text("v");
    enc.add_int64(42);
    enc.close_map();

    const qcborpp::const_byte_span data = enc.finish();
    qcborpp::decoder dec(data);
    auto m = dec.map();
    return m["v"].as_int64() == 42 ? 0 : 1;
}
