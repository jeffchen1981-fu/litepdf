#pragma once

// #274: the find bar's counter text and its edit width. Pure, so
// headless-testable.

#include "core/SearchSession.hpp"

#include <algorithm>
#include <string>

namespace litepdf::ui {

// "3 / 57" with a current hit, "57 hits" before one is chosen. While pages are
// still being scanned both numbers can grow, which a trailing ellipsis says.
// Without hits: just the ellipsis during the scan, nothing after it.
inline std::wstring find_counter_text(const litepdf::core::SearchSession::Progress& p) {
    std::wstring text;
    if (p.current) {
        text = std::to_wstring(*p.current + 1) + L" / " + std::to_wstring(p.total);
    } else if (p.total > 0) {
        text = std::to_wstring(p.total) + (p.total == 1 ? L" hit" : L" hits");
    }
    if (!p.complete) text += L'\u2026';
    return text;
}

// The find bar's edit width: `full`, less whatever the bar and its right
// margin lack on a narrow canvas, but never under `least`. All in pixels.
inline int find_edit_width(int full, int least, int bar_w, int right_margin,
                           int canvas_w) {
    return std::clamp(full - (bar_w + right_margin - canvas_w), least, full);
}

}  // namespace litepdf::ui
