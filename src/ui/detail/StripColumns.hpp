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

}  // namespace litepdf::ui
