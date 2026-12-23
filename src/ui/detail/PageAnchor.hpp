#pragma once

// PR-A2: where a page should land when its pixmap arrives.
//
// Before this PR the completion handler zeroed the pan unconditionally
// (PdfCanvas.cpp, WM_USER_RENDER_DONE). That is right for a page turn and
// wrong for everything else: pan to the bottom of a page and press Zoom In and
// the view snaps back to the top; switch tabs and the per-tab pan that
// MainWindow::on_tab_switch restores is destroyed by the very next completion.
//
// An anchor names the intent instead:
//
//   Top     pan_y = 0                     PgDn / Home / End / outline click /
//                                         thumbnail click / wheel flip forward
//   Bottom  pan_y = viewport - content    wheel flip backward
//   Hit     centre the quad, 24 DIP margin  search navigation
//   None    keep the current pan, re-clamp  same-page re-render (resize, DPI,
//                                           zoom, pane toggle, invert, tab
//                                           switch)
//
// Both pan formulas depend on PR-A1 having moved the origin: under the old
// centred origin pan_y = 0 meant "centred", not "top".
//
// LIFETIME. (epoch, page, slot) does not identify a request -- a same-page zoom
// or resize produces a second P0 with an identical triple -- so the anchor
// records the SEQ of the submission batch that carried it and is applied only
// by a completion whose seq matches.
//
// TAKING IS NOT RETIRING. A spread submits two renders under ONE seq and both
// must apply the anchor: Bottom measures against the UNION of the two slots,
// which is not final until the second half lands, and either half can arrive
// first (two workers in every format but FB2, and an L1 cache hit returns
// before any MuPDF work). So
// take() does not mutate; the canvas calls mark_applied() when it actually
// applied one; and the anchor is retired by the NEXT stamp(). That yields:
//   - a failed render (null completion) marks nothing by itself, so the retry's
//     stamp carries the intent forward -- the recovery path. The failed RIGHT
//     half of the anchor's own batch does end the pair's landing (#198): nothing
//     more is coming to measure, so a Bottom, or a Hit on the left page, is
//     placed for good and a later same-page re-render keeps the user's pan. A
//     Hit on a failed page with no bitmap has nothing to measure and stays
//     pending. A failed LEFT half ends nothing (#201): its page may yet change
//     the extent, so a Bottom or a Hit placed on the right page stays pending
//     for the retry, and only a Top, which needs no extent, is marked. The reader
//     moving the page ends that wait: PdfCanvas::reader_pan_y clears the anchor,
//     or a later render would throw them back. Since #194 it clears any anchor
//     the reader moves away from, except a Hit no slot has placed yet;
//   - a same-page re-render after a completed navigation finds the anchor
//     retired, so it keeps the user's pan instead of snapping to the top;
//   - set_view clears outright (new view, new epoch, different document);
//   - epoch-mismatch drops and stale null completions leave it alone, which is
//     safe precisely because of the seq match: a stale completion can never take
//     an anchor that belongs to a different batch.

#include <algorithm>
#include <cstdint>
#include <utility>

#include "core/SearchSession.hpp"
#include "core/detail/ViewRotation.hpp"

namespace litepdf::ui {

struct PageAnchor {
    enum class Kind { None, Top, Bottom, Hit };

    Kind kind = Kind::None;
    // Meaningful only when kind == Kind::Hit. Carried by value so the anchor
    // outlives the SearchSession::next()/prev() result that produced it.
    litepdf::core::SearchSession::Hit target{};

    static PageAnchor none() noexcept { return PageAnchor{}; }

    static PageAnchor top() noexcept {
        PageAnchor a;
        a.kind = Kind::Top;
        return a;
    }

    static PageAnchor bottom() noexcept {
        PageAnchor a;
        a.kind = Kind::Bottom;
        return a;
    }

    static PageAnchor hit(const litepdf::core::SearchSession::Hit& h) {
        PageAnchor a;
        a.kind   = Kind::Hit;
        a.target = h;
        return a;
    }
};

// A hit quad's view-frame box, in points from the top-left of its page AS DRAWN
// (#53): turned by `r` on a page whose view-frame size is view_w_pt x view_h_pt
// (DocumentView::known_page_size / page_sizes()). At 90 and 270 degrees the
// vertical extent comes from the quad's x extent.
inline litepdf::core::ViewRect hit_view_rect(const litepdf::core::SearchSession::Hit& h,
                                             litepdf::core::Rotation r, float view_w_pt,
                                             float view_h_pt) noexcept {
    const float x0 = std::min({h.geom.ul_x, h.geom.ur_x, h.geom.ll_x, h.geom.lr_x});
    const float x1 = std::max({h.geom.ul_x, h.geom.ur_x, h.geom.ll_x, h.geom.lr_x});
    const float y0 = std::min({h.geom.ul_y, h.geom.ur_y, h.geom.ll_y, h.geom.lr_y});
    const float y1 = std::max({h.geom.ul_y, h.geom.ur_y, h.geom.ll_y, h.geom.lr_y});
    return litepdf::core::local_rect_to_view(litepdf::core::ViewRect{x0, y0, x1 - x0, y1 - y0},
                                             r, litepdf::core::ViewRect{0, 0, view_w_pt, view_h_pt});
}

// A hit quad's top and bottom edge, in points from the top of its page as drawn.
inline float hit_top_pt(const litepdf::core::SearchSession::Hit& h, litepdf::core::Rotation r,
                        float view_w_pt, float view_h_pt) noexcept {
    return hit_view_rect(h, r, view_w_pt, view_h_pt).y;
}
inline float hit_bottom_pt(const litepdf::core::SearchSession::Hit& h, litepdf::core::Rotation r,
                           float view_w_pt, float view_h_pt) noexcept {
    const litepdf::core::ViewRect v = hit_view_rect(h, r, view_w_pt, view_h_pt);
    return v.y + v.h;
}

// A hit quad's left and right edge, in points from the left of its page as
// drawn (#167: the two-column strip pans a hit on screen by these).
inline float hit_left_pt(const litepdf::core::SearchSession::Hit& h, litepdf::core::Rotation r,
                         float view_w_pt, float view_h_pt) noexcept {
    return hit_view_rect(h, r, view_w_pt, view_h_pt).x;
}
inline float hit_right_pt(const litepdf::core::SearchSession::Hit& h, litepdf::core::Rotation r,
                          float view_w_pt, float view_h_pt) noexcept {
    const litepdf::core::ViewRect v = hit_view_rect(h, r, view_w_pt, view_h_pt);
    return v.x + v.w;
}

// The canvas's single pending-anchor slot. Nothing outside PdfCanvas owns one.
class AnchorSlot {
public:
    // Record an intent. Replaces whatever was pending -- the newer navigation
    // is the one the user asked for -- and clears the applied mark, so the
    // fresh intent is not retired by its own stamp(). The seq is not known yet;
    // stamp() binds it when the submission batch is issued.
    void install(PageAnchor a) {
        anchor_   = std::move(a);
        applied_  = false;
    }

    // Open a submission batch. Called once per batch from
    // PdfCanvas::next_render_seq(). An anchor that has ALREADY been applied is
    // retired here: its navigation is done, and the batch now opening is a
    // same-page re-render that must keep the user's pan. An anchor that was
    // never applied is carried forward to the new seq instead -- that is what
    // makes a failed or cancelled render recover on the retry.
    void stamp(std::uint64_t seq) noexcept {
        if (applied_) {
            anchor_  = PageAnchor::none();
            applied_ = false;
        }
        seq_ = seq;
    }

    // The anchor for `completion_seq`, or Kind::None. Does NOT mutate: both
    // halves of a spread carry one seq and both must apply it (see the LIFETIME
    // note above). An out-of-order completion gets None and leaves the slot
    // untouched, so it can neither apply nor destroy a live intent.
    PageAnchor take(std::uint64_t completion_seq) const {
        if (anchor_.kind == PageAnchor::Kind::None) return PageAnchor::none();
        if (completion_seq != seq_)                 return PageAnchor::none();
        return anchor_;
    }

    // The canvas calls this only after an application actually happened -- not
    // merely after take() returned something. A completion that took an anchor
    // but could not apply it (no bitmap yet) must NOT mark it, or the intent
    // would be retired without ever taking effect.
    void mark_applied() noexcept { applied_ = true; }

    void clear() {
        anchor_  = PageAnchor::none();
        applied_ = false;
    }

    bool pending() const noexcept {
        return anchor_.kind != PageAnchor::Kind::None;
    }
    bool applied() const noexcept { return applied_; }
    PageAnchor::Kind kind() const noexcept { return anchor_.kind; }
    // The page of a pending Hit; meaningless for any other kind.
    std::size_t hit_page() const noexcept { return anchor_.target.page; }
    // The pending Hit itself; meaningless for any other kind.
    const litepdf::core::SearchSession::Hit& hit() const noexcept { return anchor_.target; }
    // Installed and not applied yet: a move that has not finished landing. Its
    // anchor sets the pan when it does; until then the pan can still be the one
    // the move started from (#218).
    bool landing() const noexcept { return pending() && !applied_; }

private:
    PageAnchor    anchor_{};
    std::uint64_t seq_     = 0;
    bool          applied_ = false;
};

}  // namespace litepdf::ui
