#pragma once

// #55: the continuous-scroll strip's viewport model. Everything about the strip
// that is not Win32 or Direct2D: the layout, the scroll offset, the shared
// horizontal pan, the current page and its navigation pin, keys, hit scrolling,
// position carry, per-tab state and the scrollbar's integer units. The canvas
// owns one and forwards input to it; the unit tests drive it headless.
//
// UNITS. Everything is `double` DIPs, like StripLayout.hpp. The viewport size is
// set by the caller (client size in DIPs).
//
// INPUT vs CURRENT PAGE. scroll_by, scroll_to, key (but Home and End), pan_x_by
// and scroll_to_pos only move the view; none of them derives the current page.
// Vertical input (scroll_by, scroll_to, scroll_to_pos, the LineUp/LineDown/
// PageUp/PageDown keys) ends the navigation pin (spec 4.6); horizontal input
// (pan_x_by, the Left/Right keys) keeps it, since it cannot change which page is
// on screen. The caller calls recompute_current() after input, so it can tell
// whether the page changed.
//
// Callers must also call recompute_current() after restore, relayout and
// apply_carry, which move the view without deriving the current page (a pin
// that apply_carry sets keeps its page through the recompute).
//
// TWO COLUMNS (#167). build(..., 2) lays the pages out in rows of two
// (StripLayout). The horizontal model then has its own branch (spec 4.3,
// StripColumns.hpp): the content is symmetric about a spine, W wide, and every
// page sits against the spine. visible() stays the y-only set and feeds the
// geometry; on_screen() is the both-axes subset (spec 4.4). One column keeps
// every path below exactly as it was.
//
// Two columns amend the pin rule above (spec 4.7, amending #55 spec 4.6): a
// horizontal pan can take a page off screen there, so pan_x_by ends the pin
// when the pinned page leaves on_screen(). Navigation, Home and End pan their
// page on screen; relayout and set_viewport pan a pinned page back on screen,
// and end the pin when no pan can.
//
// RIGHT TO LEFT (#276). Two columns can be mirrored: page_rect() reflects every
// page about the viewport's centre, so the lower-numbered page of a row, the
// cover and an odd tail sit in the right column, and a strip wider than the
// viewport starts at its right edge. The pan keeps its meaning: 0 where reading
// starts, vp_w - W at the far end. So only the deltas measured on screen change
// sign (pan_delta); the layout, the clamp, the zoom and the saved state do not
// know the direction, and setting it is a flag flip that leaves the same pages
// on screen. One column ignores the flag.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "ui/detail/StripCarry.hpp"
#include "ui/detail/StripColumns.hpp"
#include "ui/detail/StripLayout.hpp"
#include "ui/detail/StripSchedule.hpp"
#include "ui/detail/StripScroll.hpp"
#include "ui/detail/StripScrollbar.hpp"

namespace litepdf::ui {

// The margin a search hit keeps from the viewport's top and bottom edge to count
// as fully visible: the one paged mode's scroll_into_view uses.
inline constexpr double kStripHitMarginDip = kHitMarginDip;

enum class StripKey { LineUp, LineDown, PageUp, PageDown, Home, End, Left, Right };

// What strip_reschedule hands the scheduler (#167 spec 4.4, 4.5): V, P and
// retain as page sets, V in P0 order, and the travel P1 walks P in.
struct StripScheduleSets {
    StripPageSet visible, prefetch, retain;
    std::vector<int> visible_by_area;
    StripTravel travel = StripTravel::Down;
};

class StripViewport {
public:
    // No pages, scroll 0, desired pan 0, tracker reset, travel Down. The viewport
    // size is kept.
    void reset() noexcept {
        sizes_.clear();
        layout_ = StripLayout();
        scroll_y_ = 0;
        desired_pan_x_ = 0;
        tracker_.reset();
        travel_ = StripTravel::Down;
        columns_ = 1;
    }

    // A fresh layout: scroll 0, no pan, unpinned. `columns` is 1 or 2 (#167);
    // anything else is 1.
    void build(std::vector<StripPageSize> sizes, double zoom_pct, int columns = 1) {
        sizes_ = std::move(sizes);
        columns_ = columns == 2 ? 2 : 1;
        layout_ = StripLayout(sizes_, zoom_pct, columns_);
        scroll_y_ = 0;
        desired_pan_x_ = 0;
        tracker_.reset();
        travel_ = StripTravel::Down;
    }

    // #276: mirrors two columns (see RIGHT TO LEFT above). Kept by reset() and
    // build(); the caller sets it for each view it builds.
    void set_right_to_left(bool on) noexcept { right_to_left_ = on; }

    bool has_layout() const noexcept { return layout_.page_count() > 0; }
    const StripLayout& layout() const noexcept { return layout_; }
    int columns() const noexcept { return columns_; }

    // spec 4.5: the viewport-top point stays put across a zoom change, and the
    // desired pan scales with the pages. False, and nothing touched, when the
    // zoom is unchanged or there are no pages.
    bool relayout(double zoom_pct) {
        if (!has_layout() || zoom_pct == layout_.zoom_pct()) return false;
        const StripPos top = layout_.position_at(scroll_y_);
        const double ratio = layout_.zoom_pct() > 0 ? zoom_pct / layout_.zoom_pct() : 1.0;
        layout_ = StripLayout(sizes_, zoom_pct, columns_);
        scroll_y_ = relayout_scroll(top, layout_, vp_h_);
        desired_pan_x_ *= ratio;
        keep_pin_on_screen();
        return true;
    }

    // Keeps the top point; only the clamp can move it.
    void set_viewport(double w, double h) {
        vp_w_ = w;
        vp_h_ = h;
        scroll_y_ = clamp_strip_scroll(scroll_y_, layout_.total_height(), vp_h_);
        if (has_layout()) keep_pin_on_screen();
    }

    // Scroll input: ends the pin and sets the travel from the direction of the
    // clamped target (unchanged when it does not move). True when scroll_y moved.
    bool scroll_by(double dy) { return scroll_to(scroll_y_ + dy); }
    bool scroll_to(double y) {
        tracker_.scroll_input();
        return move_to(y);
    }

    // PR3-R6: whether scroll_by(dy) would move scroll_y. False with no layout. Moves
    // nothing, ends no pin.
    bool can_scroll_by(double dy) const noexcept {
        return has_layout() &&
               clamp_strip_scroll(scroll_y_ + dy, layout_.total_height(), vp_h_) != scroll_y_;
    }

    // Moves the content `dx` to the right on screen.
    bool pan_x_by(double dx) {
        const double before = pan_x_eff();
        desired_pan_x_ =
            apply_pan_x_delta(desired_pan_x_, pan_delta(dx), content_width(), vp_w_);
        if (columns_ == 2 && tracker_.pinned() && !is_on_screen(tracker_.current()))
            tracker_.scroll_input();
        return pan_x_eff() != before;
    }

    // spec 6.1. Returns whether anything moved or a pin was set.
    bool key(StripKey k) {
        if (!has_layout()) return false;
        switch (k) {
        case StripKey::LineUp: return scroll_by(-kStripArrowStepDip);
        case StripKey::LineDown: return scroll_by(kStripArrowStepDip);
        case StripKey::PageUp: return scroll_by(-kStripPageStepFraction * vp_h_);
        case StripKey::PageDown: return scroll_by(kStripPageStepFraction * vp_h_);
        case StripKey::Left: return pan_x_by(kStripArrowStepDip);
        case StripKey::Right: return pan_x_by(-kStripArrowStepDip);
        case StripKey::Home: {
            if (columns_ != 2) return pin_at(0.0, 0);
            const bool pinned = pin_at(0.0, 0);
            return bring_page_on_screen_x(0) || pinned;
        }
        case StripKey::End: {
            if (columns_ != 2) return pin_at(layout_.total_height(), layout_.page_count() - 1);
            const double y = layout_.total_height();
            const double target = clamp_strip_scroll(y, y, vp_h_);
            const int page = end_page_two_column(layout_, target, vp_h_);
            const bool pinned = pin_at(y, page);
            return bring_page_on_screen_x(page) || pinned;
        }
        }
        return false;
    }

    // spec 6.3: the page's anchor, clamped; the page becomes current and pinned.
    void navigate(int page) {
        if (!has_layout()) return;
        page = std::clamp(page, 0, layout_.page_count() - 1);
        move_to(layout_.anchor(page));
        tracker_.navigate(page);
        bring_page_on_screen_x(page);
    }

    // #167 spec 4.7: with the vertical position set, pans the smallest amount
    // that puts the page wholly inside [0, vp_w); a page wider than the viewport
    // gets its left edge at x = 0, or its right edge at vp_w when mirrored, where
    // its reading starts (#276). The clamped pan becomes the desired pan. A
    // no-op unless two columns with a layout. True when the pan moved.
    bool bring_page_on_screen_x(int page) {
        if (columns_ != 2 || !has_layout() || page < 0 || page >= layout_.page_count())
            return false;
        const StripPageRect r = page_rect(page);
        if (r.x >= 0 && r.x + r.w <= vp_w_) return false;
        double delta;
        if (r.w <= vp_w_)
            delta = r.x < 0 ? -r.x : vp_w_ - (r.x + r.w);
        else
            delta = mirrored() ? vp_w_ - (r.x + r.w) : -r.x;
        const double before = pan_x_eff();
        desired_pan_x_ = effective_pan_x(before + pan_delta(delta), content_width(), vp_w_);
        return pan_x_eff() != before;
    }

    // spec 6.3 (Find, cross-tab result) with the paged 24 DIP margin: a quad that
    // lies inside the viewport by that margin stays put; any other is centred
    // vertically. The quad is given in the page's points; it is mapped to document
    // y with the layout's zoom. The hit's page becomes current and pinned either
    // way. Returns whether the view scrolled.
    bool scroll_hit_into_view(int page, double q_top_pt, double q_bottom_pt) {
        if (!has_layout() || page < 0 || page >= layout_.page_count()) return false;
        const double zoom = layout_.zoom_pct();
        const double q_top = layout_.top(page) + q_top_pt * zoom;
        const double q_bottom = layout_.top(page) + q_bottom_pt * zoom;
        bool scrolled = false;
        const bool fully_visible = q_top - scroll_y_ >= kStripHitMarginDip &&
                                   q_bottom - scroll_y_ <= vp_h_ - kStripHitMarginDip;
        if (!fully_visible) scrolled = move_to((q_top + q_bottom) / 2.0 - vp_h_ / 2.0);
        tracker_.navigate(page);
        return scrolled;
    }

    // #167 spec 4.8: the same y step, then in two columns the quad's x extent
    // (its left and right edge in the page's points) is kept if it lies inside
    // [24, vp_w - 24], else the pan centres it; then the clamp. One column
    // ignores the x edges. Returns whether the scroll or the pan moved.
    bool scroll_hit_into_view(int page, double q_top_pt, double q_bottom_pt, double q_left_pt,
                              double q_right_pt) {
        const bool scrolled = scroll_hit_into_view(page, q_top_pt, q_bottom_pt);
        if (columns_ != 2 || !has_layout() || page < 0 || page >= layout_.page_count())
            return scrolled;
        const double zoom = layout_.zoom_pct();
        const double x = page_rect(page).x;
        const double x0 = x + q_left_pt * zoom;
        const double x1 = x + q_right_pt * zoom;
        if (x0 >= kStripHitMarginDip && x1 <= vp_w_ - kStripHitMarginDip) return scrolled;
        const double before = pan_x_eff();
        desired_pan_x_ =
            effective_pan_x(before + pan_delta(vp_w_ / 2.0 - (x0 + x1) / 2.0),
                            content_width(), vp_w_);
        return scrolled || pan_x_eff() != before;
    }

    // The tracker's page after (re)deriving it; a pin keeps its page.
    // Two columns: from the on-screen areas (#167 spec 4.7).
    int recompute_current() {
        if (columns_ != 2) return tracker_.recompute(layout_, scroll_y_, vp_h_);
        if (tracker_.pinned()) return tracker_.current();
        std::vector<OnScreenArea> areas;
        for (int p : on_screen()) areas.push_back({p, visible_area(p)});
        return tracker_.recompute_to(
            derive_current_page_two_column(layout_, scroll_y_, vp_h_, areas));
    }

    int current_page() const noexcept { return tracker_.current(); }
    bool pinned() const noexcept { return tracker_.pinned(); }
    double scroll_y() const noexcept { return scroll_y_; }
    double viewport_w() const noexcept { return vp_w_; }
    double viewport_h() const noexcept { return vp_h_; }

    // The pages of the rows on screen vertically; V in one column only.
    StripRange visible() const { return layout_.visible(scroll_y_, scroll_y_ + vp_h_); }

    // The search start page (spec 6.3): the first page on screen, else the
    // current page when only gaps are showing.
    int top_visible_page() const {
        const StripRange v = visible();
        return v.empty() ? current_page() : v.first;
    }

    // P: one viewport ahead in the travel direction, minus V.
    StripRange prefetch() const { return prefetch_range(layout_, scroll_y_, vp_h_, travel_); }

    // One viewport each side of V's span, so P is always inside it.
    StripRange retain() const {
        return layout_.visible(scroll_y_ - vp_h_, scroll_y_ + 2 * vp_h_);
    }

    // The direction the last scroll moved in.
    StripTravel travel() const noexcept { return travel_; }

    // The scheduler's input sets. One column: exactly today's (the ranges as
    // sets, the travel inferred from them). Two columns (#167 spec 4.4, 4.5):
    // V = on_screen(); P = the pages whose own rect meets the band one viewport
    // ahead in the travel direction and the horizontal band [0, vp_w), minus V;
    // retain = the pages of the rows one viewport above and below whose rect
    // meets [-vp_w, 2 vp_w); the travel is the viewport's own.
    StripScheduleSets schedule_sets() const {
        StripScheduleSets s;
        s.visible_by_area = visible_by_area();
        if (columns_ != 2) {
            const StripRange v = visible();
            const StripRange p = prefetch();
            s.visible = to_set(v);
            s.prefetch = to_set(p);
            s.retain = to_set(retain());
            s.travel = inferred_travel(v, p);
            return s;
        }
        s.visible.pages = on_screen();
        s.travel = travel_;
        const double y0 = scroll_y_;
        const bool down = travel_ == StripTravel::Down;
        const double b0 = down ? y0 + vp_h_ : y0 - vp_h_;
        const double b1 = down ? y0 + 2 * vp_h_ : y0;
        const StripRange band = layout_.visible(b0, b1);
        for (int p = band.first; p <= band.last; ++p) {
            const double t = layout_.top(p);
            if (!(t < b1 && t + layout_.height(p) > b0)) continue;   // per page, not per row
            const StripPageRect r = page_rect(p);
            if (!meets_viewport_x(r) || s.visible.contains(p)) continue;
            s.prefetch.pages.push_back(p);
        }
        const StripRange keep = retain();
        for (int p = keep.first; p <= keep.last; ++p) {
            const StripPageRect r = page_rect(p);
            if (r.x < 2 * vp_w_ && r.x + r.w > -vp_w_) s.retain.pages.push_back(p);
        }
        return s;
    }

    // V by visible height, largest first, ties to the lower index; the current
    // page (the tracker's value, never a fresh derivation) goes first when it is
    // in V. That is the order PR 1's scheduler takes. Two columns (#167 spec
    // 4.4): on_screen() by visible area, the same ties and current-page rule.
    std::vector<int> visible_by_area() const {
        std::vector<int> out;
        std::vector<std::pair<int, double>> pages;
        if (columns_ == 2) {
            for (int p : on_screen()) pages.emplace_back(p, visible_area(p));
        } else {
            const StripRange v = visible();
            if (v.empty()) return out;
            const double y0 = scroll_y_;
            const double y1 = scroll_y_ + vp_h_;
            for (int p = v.first; p <= v.last; ++p) {
                const double t = layout_.top(p);
                pages.emplace_back(p, std::min(t + layout_.height(p), y1) - std::max(t, y0));
            }
        }
        if (pages.empty()) return out;
        std::stable_sort(pages.begin(), pages.end(), [](const auto& a, const auto& b) {
            return a.second > b.second + kStripTieDip;
        });
        out.reserve(pages.size());
        for (const auto& pr : pages) out.push_back(pr.first);
        const auto it = std::find(out.begin(), out.end(), current_page());
        if (it != out.end()) std::rotate(out.begin(), it, it + 1);
        return out;
    }

    double pan_x_eff() const {
        return effective_pan_x(desired_pan_x_, content_width(), vp_w_);
    }

    // spec 4.2, relative to the viewport. Two columns: against the spine
    // (#167 spec 4.3), then reflected about the viewport's centre when mirrored
    // (#276).
    StripPageRect page_rect(int page) const {
        StripPageRect r;
        r.w = layout_.width(page);
        r.h = layout_.height(page);
        if (columns_ == 2) {
            r.x = two_column_page_x(layout_.column_of(page), r.w,
                                    two_column_spine_x(content_width(), pan_x_eff(), vp_w_));
            if (mirrored()) r.x = vp_w_ - (r.x + r.w);
        } else {
            r.x = page_x(r.w, layout_.widest(visible()), pan_x_eff(), vp_w_);
        }
        r.y = layout_.top(page) - scroll_y_;
        return r;
    }

    // #167 spec 4.4: the pages whose rect meets the viewport on both axes,
    // ascending. In one column it is defined as visible()'s pages, with no
    // horizontal test (a narrower page can sit wholly off screen at an extreme
    // pan there, and today's scheduling counts it).
    std::vector<int> on_screen() const {
        std::vector<int> out;
        const StripRange v = visible();
        for (int p = v.first; p <= v.last; ++p) {
            if (columns_ == 2) {
                const StripPageRect r = page_rect(p);
                if (!meets_viewport_x(r) || !meets_viewport_y(r)) continue;
            }
            out.push_back(p);
        }
        return out;
    }

    // spec 7.1: the page of V whose page_rect contains the viewport-relative point
    // (left and top edges inclusive, right and bottom exclusive). Nullopt in a gap,
    // beside a narrow page, with no layout, or outside the viewport (a page wider
    // than the viewport must not claim the canvas's own scroll bar).
    std::optional<int> page_at(double x, double y) const {
        if (x < 0 || x >= vp_w_ || y < 0 || y >= vp_h_) return std::nullopt;
        const StripRange v = visible();
        for (int p = v.first; p <= v.last; ++p) {
            const StripPageRect r = page_rect(p);
            if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return p;
        }
        return std::nullopt;
    }

    // spec D9 + PR-R1: viewport-relative y, clamped to [0, viewport_h()], mapped to the
    // nearest page of visible() by vertical distance (0 inside [top, bottom]); on a tie,
    // the earlier page. Nullopt with no layout or nothing visible.
    std::optional<int> extent_page_at(double y) const {
        const StripRange v = visible();
        if (!has_layout() || v.empty()) return std::nullopt;
        const double doc_y = scroll_y_ + std::clamp(y, 0.0, vp_h_);
        std::optional<int> best;
        double best_dist = 0;
        for (int p = v.first; p <= v.last; ++p) {
            const double top = layout_.top(p);
            const double bottom = top + layout_.height(p);
            const double dist = doc_y < top ? top - doc_y : (doc_y > bottom ? doc_y - bottom : 0.0);
            if (!best || dist < best_dist) {
                best = p;
                best_dist = dist;
            }
        }
        return best;
    }

    // #167 spec 4.11: the drag's extent page. One column: the y form, x ignored.
    // Two columns, the point clamped to the viewport: of the rows with a page
    // on screen, the one whose band is nearest y (ties to the lower row); of
    // that row's on-screen pages, the one whose x extent is nearest x (ties to
    // the lower page). Nullopt with nothing on screen.
    std::optional<int> extent_page_at(double x, double y) const {
        if (columns_ != 2) return extent_page_at(y);
        const double cx = std::clamp(x, 0.0, vp_w_);
        const double cy = std::clamp(y, 0.0, vp_h_);
        const auto gap = [](double v, double lo, double hi) {
            return v < lo ? lo - v : (v > hi ? v - hi : 0.0);
        };
        std::optional<int> best;
        int best_row = 0;
        double best_dy = 0;
        double best_dx = 0;
        for (int p : on_screen()) {
            const int row = layout_.row_of(p);
            const double top = layout_.top(p) - scroll_y_;
            const double dy = gap(cy, top, top + layout_.row_height(row));
            const StripPageRect r = page_rect(p);
            const double dx = gap(cx, r.x, r.x + r.w);
            if (!best || dy < best_dy || (row == best_row && dx < best_dx)) {
                best = p;
                best_row = row;
                best_dy = dy;
                best_dx = dx;
            }
        }
        return best;
    }

    // spec 7.4: the pages a background tab keeps. V capped at the L1 count `cap`,
    // largest visible area first, the current page first (visible_by_area's order).
    std::vector<int> retained_for_background(std::size_t cap) const {
        std::vector<int> out = visible_by_area();
        if (out.size() > cap) out.resize(cap);
        return out;
    }

    // spec 6.1: something to pan, vertically or horizontally. A page within
    // kStripFitTolDip of the viewport width fits (StripScroll.hpp).
    bool can_pan() const {
        return layout_.total_height() > vp_h_ || content_width() > vp_w_ + kStripFitTolDip;
    }

    // spec 7.3.
    CarriedPosition carry() const {
        if (!has_layout()) return {};
        return carry_from_strip(layout_, std::clamp(current_page(), 0, layout_.page_count() - 1),
                                scroll_y_);
    }
    void apply_carry(const CarriedPosition& c) {
        if (!has_layout()) return;
        CarriedPosition at = c;
        at.page = std::clamp(c.page, 0, layout_.page_count() - 1);
        scroll_y_ = strip_scroll_for(layout_, at, vp_h_);
        tracker_.navigate(at.page);
    }

    // spec 7.3: the horizontal pan a carry into the strip arrives with (the
    // outgoing layout's pan, scaled by the zoom ratio). Stored as the desired
    // pan, so only pan_x_eff clamps it. Not an input: the pin is kept.
    void set_desired_pan_x(double x) noexcept { desired_pan_x_ = x; }

    // #167 spec 4.8: pan so `page`'s left edge sits at viewport x, as far as the
    // clamp allows. In one column a page that fits is centred whatever the pan, so
    // the pan becomes 0. In two columns a pinned page the clamp leaves off screen
    // is panned back on (spec 4.7). Not an input: the pin is kept.
    void place_page_x(int page, double x) {
        if (!has_layout() || page < 0 || page >= layout_.page_count()) return;
        if (columns_ != 2 && layout_.width(page) <= vp_w_ + kStripFitTolDip) {
            desired_pan_x_ = 0.0;
            return;
        }
        desired_pan_x_ = effective_pan_x(pan_x_eff() + pan_delta(x - page_rect(page).x),
                                         content_width(), vp_w_);
        keep_pin_on_screen();
    }

    // spec 7.4.
    StripTabState save() const {
        StripTabState s;
        s.top = layout_.position_at(scroll_y_);
        s.desired_pan_x = desired_pan_x_;
        s.zoom_pct = layout_.zoom_pct();
        return s;
    }
    void restore(const StripTabState& s) {
        if (!has_layout()) return;
        scroll_y_ = relayout_scroll(s.top, layout_, vp_h_);
        desired_pan_x_ = s.zoom_pct > 0
                             ? s.desired_pan_x * layout_.zoom_pct() / s.zoom_pct
                             : s.desired_pan_x;
        tracker_.reset();
    }

    StripScrollInfo scroll_info() const {
        return strip_scroll_info(layout_.total_height(), vp_h_, scroll_y_);
    }
    bool scroll_to_pos(int pos) {
        return scroll_to(strip_scroll_from_pos(pos, layout_.total_height(), vp_h_));
    }

private:
    bool mirrored() const noexcept { return columns_ == 2 && right_to_left_; }

    // The pan change that moves the content `dx` to the right on screen.
    double pan_delta(double dx) const noexcept { return mirrored() ? -dx : dx; }

    // A page's on-screen area: its rect's overlap with the viewport on both axes.
    double visible_area(int page) const {
        const StripPageRect r = page_rect(page);
        const double w = std::min(r.x + r.w, vp_w_) - std::max(r.x, 0.0);
        const double h = std::min(r.y + r.h, vp_h_) - std::max(r.y, 0.0);
        return w > 0 && h > 0 ? w * h : 0.0;
    }

    // The rect against the half-open bands [0, vp_w) and [0, vp_h). A band of no
    // size is empty: a page that straddles 0 does not meet it.
    bool meets_viewport_x(const StripPageRect& r) const noexcept {
        return vp_w_ > 0 && r.x < vp_w_ && r.x + r.w > 0;
    }
    bool meets_viewport_y(const StripPageRect& r) const noexcept {
        return vp_h_ > 0 && r.y < vp_h_ && r.y + r.h > 0;
    }

    bool is_on_screen(int page) const {
        const std::vector<int> on = on_screen();
        return std::binary_search(on.begin(), on.end(), page);
    }

    // relayout and set_viewport, two columns: a pinned page that left the screen
    // is panned back. One that is above or below the viewport is out of any pan's
    // reach: the pin ends and the pan stays, so what is still in view stays there.
    // A zero-size viewport (a minimised window) shows nothing, so it proves
    // nothing about the pinned page: the pin and the pan wait for a real size.
    void keep_pin_on_screen() {
        if (columns_ != 2 || !tracker_.pinned()) return;
        if (vp_w_ <= 0 || vp_h_ <= 0) return;
        const int page = tracker_.current();
        if (is_on_screen(page)) return;
        if (meets_viewport_y(page_rect(page)))
            bring_page_on_screen_x(page);
        else
            tracker_.scroll_input();
    }

    // What the horizontal pan clamps against: the widest page of visible() in
    // one column, the two-column content width W there (spec 4.3). Both read
    // visible(), never on_screen() (spec 4.4: an x-filtered set would oscillate).
    double content_width() const {
        return columns_ == 2 ? two_column_content_width(layout_, visible())
                             : layout_.widest(visible());
    }

    // Clamps and applies a target scroll, setting the travel from its direction.
    // True when scroll_y moved.
    bool move_to(double y) {
        const double target = clamp_strip_scroll(y, layout_.total_height(), vp_h_);
        if (target > scroll_y_)
            travel_ = StripTravel::Down;
        else if (target < scroll_y_)
            travel_ = StripTravel::Up;
        const bool moved = target != scroll_y_;
        scroll_y_ = target;
        return moved;
    }

    // Home and End: scroll to y and pin `page`. True when the scroll moved or the
    // pin or page changed.
    bool pin_at(double y, int page) {
        const bool was_pinned = tracker_.pinned();
        const int was_page = tracker_.current();
        const bool moved = move_to(y);
        tracker_.navigate(page);
        return moved || !was_pinned || was_page != page;
    }

    std::vector<StripPageSize> sizes_;
    StripLayout layout_;
    double vp_w_ = 0;
    double vp_h_ = 0;
    double scroll_y_ = 0;
    double desired_pan_x_ = 0;
    CurrentPageTracker tracker_;
    StripTravel travel_ = StripTravel::Down;
    int columns_ = 1;
    bool right_to_left_ = false;
};

}  // namespace litepdf::ui
