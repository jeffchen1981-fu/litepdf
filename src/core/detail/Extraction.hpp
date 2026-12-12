#pragma once

// core-internal (#258): the pure helpers of the background text extractor in
// SearchSession (plan ruling 3). Header-only and MuPDF-free, so both are
// tested without a document.

#include <cstddef>
#include <string_view>
#include <vector>

namespace litepdf::core::detail {

// #258 D16: the most LITEPDF_EXTRACT_DELAY_MS may ask for.
inline constexpr int kExtractDelayMaxMs = 50;

// #258 D16 (plan ruling 1): plain decimal digits give min(value, 50),
// overflow-safe; empty, a sign, or any other character gives 0.
inline int parse_extract_delay_ms(std::wstring_view value) noexcept {
    if (value.empty()) return 0;
    int v = 0;
    for (const wchar_t c : value) {
        if (c < L'0' || c > L'9') return 0;
        // Saturate once past the cap: v stays <= 10 * 50 + 9, so no overflow,
        // and every later character is still checked for being a digit.
        if (v <= kExtractDelayMaxMs) v = v * 10 + static_cast<int>(c - L'0');
    }
    return v > kExtractDelayMaxMs ? kExtractDelayMaxMs : v;
}

// #258 D7: the order the extractor submits pages of [lo, hi] in. First the
// visible pages that are in range, in the order given; then current + 1 .. hi;
// then lo .. current - 1. `current` is never included (the UI thread builds
// it), and no page appears twice. When `current` is outside [lo, hi], the sweep
// after the visible pages is lo .. hi. Empty when lo > hi. May throw
// std::bad_alloc.
inline std::vector<int> extraction_order(int lo, int hi, const std::vector<int>& visible,
                                         int current) {
    std::vector<int> order;
    if (lo > hi) return order;
    const auto count = static_cast<std::size_t>(hi - lo) + 1;
    std::vector<bool> taken(count, false);
    const bool current_in_range = current >= lo && current <= hi;
    if (current_in_range) taken[static_cast<std::size_t>(current - lo)] = true;

    const auto add = [&](int page) {
        if (page < lo || page > hi) return;
        const auto k = static_cast<std::size_t>(page - lo);
        if (taken[k]) return;
        taken[k] = true;
        order.push_back(page);
    };

    for (const int page : visible) add(page);
    if (current_in_range) {
        for (int p = current + 1; p <= hi; ++p) add(p);
        for (int p = lo; p < current; ++p) add(p);
    } else {
        for (int p = lo; p <= hi; ++p) add(p);
    }
    return order;
}

}  // namespace litepdf::core::detail
