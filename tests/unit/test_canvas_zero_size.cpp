// A minimised window has an empty client area, so MainWindow's layout pass sizes
// the canvas to 0 x 0 and kicks it. Restoring must show what the reader left.

#include "CanvasRig.hpp"

#include <catch2/catch_approx.hpp>

using namespace canvas_rig;
using Catch::Approx;

namespace {

// MainWindow's WM_SIZE: on_layout() sizes the canvas, then a Layout kick.
void resize_strip(Rig& rig, int w, int h) {
    REQUIRE(MoveWindow(rig.canvas().hwnd(), 0, 0, w, h, FALSE));
    rig.strip_kick(KickReason::Layout);
}

enum class Mode { FitWidth, FitPage, Custom };

void set_mode(Rig& rig, Mode m) {
    if (m == Mode::FitWidth) rig.view().set_zoom_mode_fit_width();
    if (m == Mode::FitPage) rig.view().set_zoom_mode_fit_page();
    if (m == Mode::Custom) rig.view().set_zoom_pct(3.0f);   // wider than the canvas
    rig.strip_kick(KickReason::Zoom);
}

void check_round_trip(Mode m, const char* path, int w = 0, int h = 0) {
    Rig rig(kWidth, kHeight, Layout::Single, path);
    rig.enter_strip();
    set_mode(rig, m);
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(rig.view().page_count() / 2);
    // Off the anchor, mid-page; the horizontal half moves only a page wider than
    // the canvas.
    Access::pan_by(c, -120.0f, -120.0f);
    REQUIRE_FALSE(Access::strip_pinned(c));

    const double scroll = Access::strip_scroll_y(c);
    const float  zoom   = rig.view().zoom_pct();
    const int    page   = rig.view().current_page();
    const double left   = Access::strip_page_rect(c, page).x;
    REQUIRE(scroll > 0.0);
    if (m == Mode::Custom) REQUIRE(left < 0.0);
    REQUIRE(page > 0);

    resize_strip(rig, w, h);
    resize_strip(rig, kWidth, kHeight);

    CHECK(rig.view().zoom_pct() == Approx(zoom));
    CHECK(Access::strip_scroll_y(c) == Approx(scroll));
    CHECK(rig.view().current_page() == page);
    CHECK(Access::strip_page_rect(c, page).x == Approx(left));
}

}  // namespace

TEST_CASE("PdfCanvas zero size: the strip at Fit Width keeps its place", "[ui][canvas]") {
    check_round_trip(Mode::FitWidth, kLarge);
}

TEST_CASE("PdfCanvas zero size: the strip at Fit Page keeps its place", "[ui][canvas]") {
    check_round_trip(Mode::FitPage, kLarge);
}

TEST_CASE("PdfCanvas zero size: the strip at a fixed zoom keeps its place", "[ui][canvas]") {
    check_round_trip(Mode::Custom, kLarge);
}

// With few pages the collapsed strip is shorter than the window, so the restore
// clamped the scroll to the top of the document.
TEST_CASE("PdfCanvas zero size: a short strip at Fit Width keeps its place", "[ui][canvas]") {
    check_round_trip(Mode::FitWidth, kPairs);
}

// A window dragged down to its title bar leaves a canvas with a width and no height.
TEST_CASE("PdfCanvas zero size: a strip with no height at Fit Page keeps its place",
          "[ui][canvas]") {
    check_round_trip(Mode::FitPage, kLarge, kWidth, 0);
}

// The paged layouts refit through the same call, and a completion clamps the pan
// against the page it brings.
TEST_CASE("PdfCanvas zero size: a single page at Fit Width keeps its pan", "[ui][canvas]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    rig.view().set_zoom_mode_fit_width();
    rig.canvas().change_current_page(1);
    rig.kick(1);
    rig.land_left();
    Access::pan_by(rig.canvas(), 0.0f, -300.0f);
    const float pan  = rig.pan_y();
    const float zoom = rig.view().zoom_pct();
    REQUIRE(pan < 0.0f);

    for (const int h : {0, kHeight}) {
        REQUIRE(MoveWindow(rig.canvas().hwnd(), 0, 0, h == 0 ? 0 : kWidth, h, FALSE));
        rig.kick(1);
        rig.land_left_completion();
    }

    CHECK(rig.view().zoom_pct() == Approx(zoom));
    CHECK(rig.pan_y() == Approx(pan));
}

TEST_CASE("PdfCanvas zero size: a spread at Fit Width keeps its pan", "[ui][canvas]") {
    Rig rig;
    rig.view().set_zoom_mode_fit_width();
    rig.kick(1);
    rig.land_both();
    Access::pan_by(rig.canvas(), 0.0f, -300.0f);
    const float pan  = rig.pan_y();
    const float zoom = rig.view().zoom_pct();
    REQUIRE(pan < 0.0f);

    for (const int h : {0, kHeight}) {
        REQUIRE(MoveWindow(rig.canvas().hwnd(), 0, 0, h == 0 ? 0 : kWidth, h, FALSE));
        rig.kick(1);
        rig.land_left_completion();
        rig.land_right_completion();
    }

    CHECK(rig.view().zoom_pct() == Approx(zoom));
    CHECK(rig.pan_y() == Approx(pan));
}
