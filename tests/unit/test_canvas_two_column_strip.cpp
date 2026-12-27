// #167 PR 2: the two-column strip on a real PdfCanvas, driven through the rig
// (no MainWindow wiring yet). kPairs: cover 420 x 595 pt, then (1) 420 x 400,
// (2) 420 x 1600, (3) 420 x 1600, (4) 420 x 400.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "CanvasRig.hpp"

using namespace canvas_rig;
using Catch::Approx;

namespace {

bool contains(const std::vector<int>& v, int page) {
    return std::find(v.begin(), v.end(), page) != v.end();
}

double slot_w(PdfCanvas& c) { return (Access::strip_viewport_w(c) - 8.0) / 2.0; }

}  // namespace

TEST_CASE("PdfCanvas two-column: switch_layout stores the column count before the kick",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.view().set_dual_page(true);
    rig.view().set_continuous(true);
    rig.canvas().switch_layout(LayoutKind::Strip, 2, true);
    CHECK(rig.canvas().strip_columns() == 2);
    rig.strip_kick(KickReason::Layout);
    const auto r1 = Access::strip_page_rect(rig.canvas(), 1);
    const auto r2 = Access::strip_page_rect(rig.canvas(), 2);
    CHECK(r2.x == Approx(r1.x + r1.w + 8.0));
    CHECK(r2.y == r1.y);
}

TEST_CASE("PdfCanvas two-column: one column keeps a column count of one", "[ui][canvas][strip]") {
    Rig rig;
    rig.enter_strip();
    CHECK(rig.canvas().strip_columns() == 1);
    rig.view().set_dual_page(true);
    rig.canvas().switch_layout(LayoutKind::PagedSpread, 2, true);
    CHECK(rig.canvas().strip_columns() == 1);   // 2 counts in the strip only
}

TEST_CASE("PdfCanvas two-column: Fit Width and Fit Page fit the half slot without a snap",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();

    SECTION("Fit Width from a right page") {
        c.strip_navigate(2);
        rig.view().set_zoom_mode_fit_width();
        c.apply_viewport();
        CHECK(rig.view().current_page() == 2);   // no snap to the pair's left page
        rig.strip_kick(KickReason::Zoom);
        CHECK(Access::strip_page_rect(c, 2).w == Approx(slot_w(c)));
        CHECK(rig.view().current_page() == 2);
    }
    SECTION("Fit Width from the cover row") {
        c.strip_navigate(0);
        rig.view().set_zoom_mode_fit_width();
        c.apply_viewport();
        rig.strip_kick(KickReason::Zoom);
        CHECK(Access::strip_page_rect(c, 0).w == Approx(slot_w(c)));
        CHECK(rig.view().current_page() == 0);
    }
    SECTION("Fit Page from the short page of a pair") {
        c.strip_navigate(1);
        rig.view().set_zoom_mode_fit_page();
        c.apply_viewport();
        CHECK(rig.view().current_page() == 1);
        rig.strip_kick(KickReason::Zoom);
        const double want = std::min(slot_w(c) * 1600.0 / 420.0, Access::strip_viewport_h(c));
        CHECK(Access::strip_page_rect(c, 2).h == Approx(want));
        CHECK(rig.view().current_page() == 1);
    }
    SECTION("Fit Page from the cover row") {
        c.strip_navigate(0);
        rig.view().set_zoom_mode_fit_page();
        c.apply_viewport();
        rig.strip_kick(KickReason::Zoom);
        const double want = std::min(slot_w(c) * 595.0 / 420.0, Access::strip_viewport_h(c));
        CHECK(Access::strip_page_rect(c, 0).h == Approx(want));
        CHECK(rig.view().current_page() == 0);
    }
}

TEST_CASE("PdfCanvas two-column: a carry from the spread keeps a right page on screen",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.view().set_zoom_pct(2.0f);
    enter_spread_from(rig, 2, 0.0);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    CHECK(Access::strip_current_page(c) == 2);
    CHECK(rig.view().current_page() == 2);
    CHECK(Access::strip_pinned(c));
    const auto r = Access::strip_page_rect(c, 2);
    CHECK(r.x >= 0.0);
    CHECK(r.x + r.w <= Access::strip_viewport_w(c));
}

TEST_CASE("PdfCanvas two-column: paint draws both pages of a row and leaves the cover row's "
          "right column",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    rig.land_strip(0);
    {
        const auto r0 = Access::strip_page_rect(c, 0);
        const auto r2 = Access::strip_page_rect(c, 2);
        const int y = static_cast<int>(r0.y + 40);
        const int x_cover = static_cast<int>(r0.x + r0.w / 2);
        const int x_right = static_cast<int>(r2.x + 50);
        REQUIRE(y >= 0);
        REQUIRE(y < kHeight);
        REQUIRE(x_cover >= 0);
        REQUIRE(x_right < kWidth);
        CHECK(Access::painted_pixel(c, x_cover, y) == kWhite);
        CHECK(Access::painted_pixel(c, x_right, y) == kChrome);
    }
    Access::strip_scroll_to(c, CarriedPosition{1, 0.0});
    rig.land_strip(1);
    rig.land_strip(2);
    {
        const auto r1 = Access::strip_page_rect(c, 1);
        const auto r2 = Access::strip_page_rect(c, 2);
        const int y = static_cast<int>(r1.y + 40);
        const int x1 = static_cast<int>(r1.x + r1.w / 2);
        const int x2 = static_cast<int>(r2.x + r2.w / 2);
        REQUIRE(y >= 0);
        REQUIRE(y < kHeight);
        REQUIRE(x1 >= 0);
        REQUIRE(x2 < kWidth);
        CHECK(Access::painted_pixel(c, x1, y) == kWhite);
        CHECK(Access::painted_pixel(c, x2, y) == kWhite);
    }
}

TEST_CASE("PdfCanvas two-column: the cap of ten keeps more than five pages",
          "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single, kLarge);
    rig.view().set_zoom_pct(0.25f);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    const std::vector<int> on = Access::strip_on_screen(c);
    REQUIRE(on.size() >= 6);
    REQUIRE(on.size() <= 10);
    for (int p : on) rig.land_strip(p);
    for (int p : on) CHECK(rig.view().l1_contains(p));
    // L1 may also hold a landed prefetch page, so the cap is counted over the
    // whole document.
    rig.view().set_l1_capacity(5);
    int kept = 0;
    for (int p = 0; p < rig.view().page_count(); ++p) kept += rig.view().l1_contains(p) ? 1 : 0;
    CHECK(kept == 5);
}

// Moved from PR 2 Task 5 (it needs enter_two_column_strip): the canvas caller
// passes the hit's turned left and right edges. Counter-clockwise, ZENITH (near
// the unturned top-right corner) lands near the left edge of the right-column
// page, so its centring pan is not clamped and only the turned edges centre it.
TEST_CASE("PdfCanvas two-column: a rotated hit is panned on screen by its turned edges",
          "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.view().set_zoom_pct(2.0f);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(kMarkWordPage);
    rig.land_strip(kMarkWordPage);
    rig.rotate(false);

    Access::pan_by(c, 1e6f, 0.0f);   // the left end: the right column is off screen
    REQUIRE_FALSE(contains(Access::strip_on_screen(c), kMarkWordPage));

    const SearchSession::Hit h = marker_hit(rig.view());
    c.scroll_into_view(h);

    const auto size = rig.view().page_sizes()[kMarkWordPage];
    const litepdf::core::Rotation rot{3};
    const double zoom = rig.view().zoom_pct();
    const auto r = Access::strip_page_rect(c, kMarkWordPage);
    const double vp_w = Access::strip_viewport_w(c);
    const double turned_x0 =
        r.x + litepdf::ui::hit_left_pt(h, rot, size.width_pt, size.height_pt) * zoom;
    const double turned_x1 =
        r.x + litepdf::ui::hit_right_pt(h, rot, size.width_pt, size.height_pt) * zoom;
    // Every turned page is as wide as this one, so W = 2 * (4 + r.w).
    const double content_w = 2.0 * (4.0 + r.w);
    const double pan = Access::strip_pan_x(c);
    REQUIRE(pan < -1.0);
    REQUIRE(pan > vp_w - content_w + 1.0);
    CHECK((turned_x0 + turned_x1) / 2.0 == Approx(vp_w / 2.0).margin(1.0));
}

// The clockwise counterpart. kMarker's pages are A4 portrait (595 x 842 pt), so
// hit_at(1, 300.0f) (100..200 x 300..318 pt) turns to x 524..542 pt on the
// 842 pt wide turned page: centre 533 pt, where the clamp cannot engage. A
// counter-clockwise turn would centre x = 309 pt instead, the unturned edges
// x = 150 pt.
TEST_CASE("PdfCanvas two-column: a clockwise hit is centred by its turned edges",
          "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.view().set_zoom_pct(2.0f);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(1);
    rig.land_strip(1);
    rig.rotate(true);

    Access::pan_by(c, -1e6f, 0.0f);   // the right end: the left column is off screen
    REQUIRE_FALSE(contains(Access::strip_on_screen(c), 1));

    const SearchSession::Hit h = hit_at(1, 300.0f);
    c.scroll_into_view(h);

    const auto size = rig.view().page_sizes()[1];
    const litepdf::core::Rotation rot{1};
    const double zoom = rig.view().zoom_pct();
    const auto r = Access::strip_page_rect(c, 1);
    const double vp_w = Access::strip_viewport_w(c);
    const double turned_x0 =
        r.x + litepdf::ui::hit_left_pt(h, rot, size.width_pt, size.height_pt) * zoom;
    const double turned_x1 =
        r.x + litepdf::ui::hit_right_pt(h, rot, size.width_pt, size.height_pt) * zoom;
    const double content_w = 2.0 * (4.0 + r.w);
    const double pan = Access::strip_pan_x(c);
    REQUIRE(pan < -1.0);
    REQUIRE(pan > vp_w - content_w + 1.0);
    CHECK((turned_x0 + turned_x1) / 2.0 == Approx(vp_w / 2.0).margin(1.0));
}

namespace {

// The pages Pending at P1, in submission order (by seq).
std::vector<int> p1_in_submit_order(PdfCanvas& c, int pages) {
    std::vector<std::pair<std::uint64_t, int>> seqs;
    for (int p = 0; p < pages; ++p) {
        const auto s = Access::strip_slot(c, p);
        if (s.kind == litepdf::ui::PageStateKind::Pending && s.priority == 1)
            seqs.emplace_back(s.seq, p);
    }
    std::sort(seqs.begin(), seqs.end());
    std::vector<int> out;
    for (const auto& e : seqs) out.push_back(e.second);
    return out;
}

void check_p1_walks_travel(Rig& rig) {
    PdfCanvas& c = rig.canvas();
    const int pages = rig.view().page_count();

    c.strip_navigate(40);   // down
    const std::vector<int> down = p1_in_submit_order(c, pages);
    REQUIRE(down.size() >= 2);
    CHECK(std::is_sorted(down.begin(), down.end()));
    CHECK(down.front() > 40);

    c.strip_navigate(20);   // up
    const std::vector<int> up = p1_in_submit_order(c, pages);
    REQUIRE(up.size() >= 2);
    CHECK(std::is_sorted(up.begin(), up.end(), std::greater<int>()));
    CHECK(up.front() < 20);
}

}  // namespace

// Owed by PR 1's gate (2026-12-18): the canvas hands the scheduler the travel,
// so P1 walks P nearest first, down and up. The scheduler's own tests cannot
// see a wrong travel in strip_reschedule.
TEST_CASE("PdfCanvas strip: P1 walks the travel direction, down and up", "[ui][canvas][strip]") {
    SECTION("one column") {
        Rig rig(kWidth, kHeight, Layout::Single, kLarge);
        rig.view().set_zoom_pct(0.5f);   // several pages one viewport ahead
        rig.enter_strip();
        check_p1_walks_travel(rig);
    }
    SECTION("two columns") {
        Rig rig(kWidth, kHeight, Layout::Single, kLarge);
        rig.view().set_zoom_pct(0.5f);   // several pages one viewport ahead
        rig.enter_two_column_strip();
        check_p1_walks_travel(rig);
    }
}

TEST_CASE("PdfCanvas two-column: the scheduler gets the on-screen set", "[ui][canvas][strip]") {
    // 2.5 x 420 = 1050 DIP: page 2 starts at 1050 + 8 = 1058, past the viewport.
    Rig rig;
    rig.view().set_zoom_pct(2.5f);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(1);
    REQUIRE(Access::strip_on_screen(c) == std::vector<int>{1});
    // Page 2 shares page 1's row but is off screen: not in V, and outside P's
    // horizontal band, so it is never submitted.
    CHECK(Access::strip_slot_kind(c, 1) != litepdf::ui::PageStateKind::None);
    CHECK(Access::strip_slot_kind(c, 2) == litepdf::ui::PageStateKind::None);
}


// P0 renders only on-screen pages either way, so V's membership shows in the
// L1 entry count: an off-screen column takes no entry, and P1 gets it.
TEST_CASE("PdfCanvas two-column: an off-screen column takes no L1 entry", "[ui][canvas][strip]") {
    // 1.7 x 612 = 1040.4 DIP: the right column starts at 1048, past the viewport.
    Rig rig(kWidth, kHeight, Layout::Single, kLarge);
    rig.view().set_zoom_pct(1.7f);
    rig.enter_two_column_strip();
    rig.view().set_l1_capacity(2);
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(41);
    REQUIRE(Access::strip_on_screen(c) == std::vector<int>{41});
    CHECK(Access::strip_slot_kind(c, 42) == litepdf::ui::PageStateKind::None);
    // V {41} leaves one entry of two for P {43}; a V that counted page 42 would
    // leave none.
    CHECK(Access::strip_slot_kind(c, 43) != litepdf::ui::PageStateKind::None);
}
