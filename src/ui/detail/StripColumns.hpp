#pragma once

// #167 spec 4.3: the two-column strip's horizontal model as pure functions.
// No Win32, no Direct2D, no MuPDF.
//
// In content coordinates with the spine at x = 0, a row's left page occupies
// [-G/2 - w_l, -G/2] and its right page [G/2, G/2 + w_r]. The content is
// symmetric about the spine: H = G/2 + the widest page over visible() (the
// y-only set, so the pan clamp cannot oscillate), W = 2H. While W fits the
// viewport the spine sits at its centre; otherwise the pan runs over
// [vp_w - W, 0] and the spine sits at pan + H. A cover row or an odd tail (the
// right column empty) does not move the spine.

#include <algorithm>
#include <vector>

#include "ui/detail/StripLayout.hpp"
#include "ui/detail/StripScroll.hpp"

namespace litepdf::ui {

// A page's rectangle relative to the viewport's top-left corner, in DIPs.
struct StripPageRect {
    double x = 0, y = 0, w = 0, h = 0;
};

// W = 2 * (G/2 + the widest page of v); G when v is empty.
inline double two_column_content_width(const StripLayout& l, StripRange v) {
    return 2.0 * (kStripGapDip / 2.0 + l.widest(v));
}

// The spine's viewport x: centred while the content fits (within
// kStripFitTolDip), else at the clamped pan plus half the content width.
inline double two_column_spine_x(double content_w, double pan_x_eff, double vp_w) noexcept {
    if (content_w <= vp_w + kStripFitTolDip) return vp_w / 2.0;
    return pan_x_eff + content_w / 2.0;
}

// A page's viewport x from its column (0 left, 1 right) and the spine.
inline double two_column_page_x(int column, double page_w, double spine_x) noexcept {
    return column == 1 ? spine_x + kStripGapDip / 2.0 : spine_x - kStripGapDip / 2.0 - page_w;
}

// An on-screen page and its visible area (x overlap times y overlap with the
// viewport), in DIP^2.
struct OnScreenArea {
    int page;
    double area;
};

// #167 spec 4.7, in order. With the strip at least 1 DIP taller than the
// viewport: at max scroll, the largest on-screen page of the last row (none:
// fall through); at scroll 0, page 0 if it is on screen. Otherwise the largest
// on-screen area, ties within kStripTieDip to the lower index. Nothing on
// screen: the page at the viewport top. No pages: -1. `on_screen` ascends.
inline int derive_current_page_two_column(const StripLayout& l, double scroll_y, double vp_h,
                                          const std::vector<OnScreenArea>& on_screen) {
    const int n = l.page_count();
    if (n <= 0) return -1;
    if (on_screen.empty()) return std::clamp(l.position_at(scroll_y).page, 0, n - 1);

    auto largest = [&](auto&& keep) {
        int best = -1;
        double best_a = -1.0;
        for (const OnScreenArea& p : on_screen) {
            if (!keep(p.page)) continue;
            if (p.area > best_a + kStripTieDip) {  // ties keep the lower index
                best_a = p.area;
                best = p.page;
            }
        }
        return best;
    };

    const double total = l.total_height();
    const bool tall = total - vp_h >= 1.0;
    if (tall && scroll_y >= (total - vp_h) - 0.5) {
        const int last_row = l.row_of(n - 1);
        const int p = largest([&](int page) { return l.row_of(page) == last_row; });
        if (p >= 0) return p;
    } else if (tall && scroll_y <= 0.5 && on_screen.front().page == 0) {
        return 0;
    }
    return largest([](int) { return true; });
}

// #167 spec 4.7: End's page. Of the last row's pages, the one with the largest
// vertical overlap with [scroll_y, scroll_y + vp_h), ties to the higher index.
// The horizontal pan is not consulted. No pages: -1.
inline int end_page_two_column(const StripLayout& l, double scroll_y, double vp_h) {
    const int n = l.page_count();
    if (n <= 0) return -1;
    const StripRange row = l.row_pages(l.row_of(n - 1));
    const double y1 = scroll_y + vp_h;
    int best = row.last;
    double best_ov = -1e300;
    for (int p = row.last; p >= row.first; --p) {  // descending: ties keep the higher
        const double t = l.top(p);
        const double ov = std::min(t + l.height(p), y1) - std::max(t, scroll_y);
        if (ov > best_ov + kStripTieDip) {
            best_ov = ov;
            best = p;
        }
    }
    return best;
}

}  // namespace litepdf::ui
