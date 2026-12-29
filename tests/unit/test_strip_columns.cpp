// #167 PR 2: the two-column strip's horizontal model, page sets, current page
// and navigation, driven headless through StripViewport (spec 4.3-4.9).
// Sizes are PDF points at zoom 1, so 1 pt = 1 DIP; the gap G is 8 DIP.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <utility>
#include <vector>

#include "ui/detail/StripViewport.hpp"

using namespace litepdf::ui;
using Catch::Approx;

namespace {

StripViewport make2(std::vector<StripPageSize> sizes, double w, double h, double zoom = 1.0) {
    StripViewport v;
    v.set_viewport(w, h);
    v.build(std::move(sizes), zoom, 2);
    return v;
}

std::vector<StripPageSize> same(int n, double w, double h) {
    return std::vector<StripPageSize>(static_cast<std::size_t>(n), StripPageSize{w, h});
}

std::vector<int> pages_of(StripRange r) {
    std::vector<int> out;
    for (int p = r.first; p <= r.last; ++p) out.push_back(p);
    return out;
}

}  // namespace

TEST_CASE("StripColumns: the spine is centred while the row fits", "[ui][strip]") {
    StripViewport v = make2(same(3, 300, 400), 1000, 2000);
    CHECK(v.columns() == 2);
    CHECK(v.pan_x_eff() == 0);
    CHECK(v.page_rect(1).x == 196);
    CHECK(v.page_rect(2).x == 504);
    CHECK(v.page_rect(0).x == 196);
    CHECK_FALSE(v.can_pan());
}

TEST_CASE("StripColumns: the pan runs from vp_w - W to 0", "[ui][strip]") {
    StripViewport v = make2(same(3, 600, 400), 1000, 400);
    v.pan_x_by(-1e9);
    CHECK(v.pan_x_eff() == -208);
    CHECK(v.page_rect(2).x + 600 == 1000);
    v.pan_x_by(1e9);
    CHECK(v.pan_x_eff() == 0);
    CHECK(v.page_rect(1).x == 0);
}

TEST_CASE("StripColumns: Fit Width makes W the viewport width", "[ui][strip]") {
    StripViewport v = make2(same(3, 496, 300), 1000, 2000);
    CHECK_FALSE(v.can_pan());
    CHECK(v.page_rect(1).x == 0);
    CHECK(v.page_rect(2).x + 496 == 1000);
}

TEST_CASE("StripColumns: a wider neighbouring row widens W", "[ui][strip]") {
    // The cover fits the half slot at zoom 0.992: (1000 - 8) / 2 = 496.
    StripViewport v = make2({{500, 300}, {1000, 300}, {1000, 300}}, 1000, 300, 0.992);
    REQUIRE(pages_of(v.visible()) == std::vector<int>{0});  // row 1 starts at 313.6
    v.pan_x_by(-1e9);
    CHECK(v.pan_x_eff() == Approx(0));
    v.scroll_to(100);
    REQUIRE(v.visible().contains(1));
    v.pan_x_by(-1e9);
    CHECK(v.pan_x_eff() == Approx(1000 - 2 * (4 + 992)));
}

TEST_CASE("StripColumns: a cover row does not move the spine", "[ui][strip]") {
    StripViewport v = make2({{300, 2000}, {300, 400}, {300, 400}}, 1000, 1000);
    REQUIRE(pages_of(v.visible()) == std::vector<int>{0});
    CHECK(v.page_rect(0).x == 500 - 4 - 300);  // a centred cover would be at 350
}

TEST_CASE("StripColumns: an odd tail sits in the left column", "[ui][strip]") {
    StripViewport v = make2(same(4, 300, 400), 1000, 2000);
    CHECK(v.layout().column_of(0) == 0);
    CHECK(v.layout().column_of(1) == 0);
    CHECK(v.layout().column_of(2) == 1);
    CHECK(v.layout().column_of(3) == 0);
    CHECK(v.page_rect(3).x == 196);
}

TEST_CASE("StripColumns: on_screen drops a column panned off and a short page scrolled past",
          "[ui][strip]") {
    SECTION("a column panned off") {
        StripViewport v = make2(same(3, 600, 400), 500, 400);
        v.scroll_to(v.layout().top(1));
        CHECK(pages_of(v.visible()) == std::vector<int>{1, 2});
        CHECK(v.on_screen() == std::vector<int>{1});
        v.pan_x_by(-1e9);
        CHECK(pages_of(v.visible()) == std::vector<int>{1, 2});
        CHECK(v.on_screen() == std::vector<int>{2});
    }
    SECTION("a short page scrolled past") {
        StripViewport v = make2({{300, 300}, {300, 1600}, {300, 400}}, 1000, 300);
        v.scroll_to(v.layout().top(1) + 500);
        CHECK(v.on_screen() == std::vector<int>{1});
    }
}

TEST_CASE("StripColumns: one column on_screen is visible even panned off", "[ui][strip]") {
    StripViewport v;
    v.set_viewport(1000, 500);
    v.build({{5000, 100}, {1100, 100}}, 1.0);
    CHECK(v.columns() == 1);
    CHECK(v.page_rect(1).x >= 1000);
    CHECK(v.on_screen() == std::vector<int>{0, 1});
}

TEST_CASE("StripColumns: the pan clamp reads visible not on_screen", "[ui][strip]") {
    StripViewport v = make2({{100, 100}, {2000, 300}, {1000, 300}}, 1000, 300);
    v.scroll_to(v.layout().top(1));
    v.pan_x_by(-1e9);
    const std::vector<int> on = v.on_screen();
    CHECK(std::find(on.begin(), on.end(), 1) == on.end());
    CHECK(v.pan_x_eff() == 1000 - 2 * (4 + 2000));
}

// ---- Task 3: the scheduler's page sets (spec 4.4, 4.5) ----

namespace {

constexpr std::size_t kMiB = std::size_t{1} << 20;
constexpr std::size_t kGiB = std::size_t{1} << 30;

// Mixed widths and heights, so V, P and retain change shape along the strip.
std::vector<StripPageSize> mixed(int n) {
    std::vector<StripPageSize> out;
    for (int i = 0; i < n; ++i)
        out.push_back({400.0 + (i % 3) * 200.0, 300.0 + (i % 5) * 150.0});
    return out;
}

void check_one_column_sets(const StripViewport& v) {
    const StripScheduleSets s = v.schedule_sets();
    CHECK(s.visible == to_set(v.visible()));
    CHECK(s.prefetch == to_set(v.prefetch()));
    CHECK(s.retain == to_set(v.retain()));
    CHECK(s.visible_by_area == v.visible_by_area());
    CHECK(s.travel == inferred_travel(v.visible(), v.prefetch()));
}

}  // namespace

TEST_CASE("StripColumns: one column schedule_sets is today's input", "[ui][strip]") {
    StripViewport v;
    v.set_viewport(1000, 800);
    v.build(mixed(60), 1.0);
    REQUIRE(v.columns() == 1);
    check_one_column_sets(v);
    v.scroll_to(9000);   // down
    check_one_column_sets(v);
    v.scroll_to(4000);   // up
    check_one_column_sets(v);
    v.scroll_to(1e12);   // the end
    check_one_column_sets(v);
}

TEST_CASE("StripColumns: V is the on-screen set", "[ui][strip]") {
    StripViewport v = make2(same(3, 600, 400), 500, 400);
    v.scroll_to(v.layout().top(1));
    REQUIRE(pages_of(v.visible()) == std::vector<int>{1, 2});
    CHECK(v.schedule_sets().visible == StripPageSet{{1}});
}

TEST_CASE("StripColumns: prefetch is tested per page", "[ui][strip]") {
    StripViewport v = make2({{300, 300}, {300, 1600}, {300, 400}, {300, 300}, {300, 300}},
                            1000, 300);
    v.scroll_to(v.layout().top(1) + 500);
    REQUIRE(v.travel() == StripTravel::Down);
    const StripScheduleSets s = v.schedule_sets();
    CHECK(s.visible == StripPageSet{{1}});
    CHECK_FALSE(s.prefetch.contains(2));
}

TEST_CASE("StripColumns: retain keeps the far column within one viewport width", "[ui][strip]") {
    {
        StripViewport v = make2(same(3, 600, 400), 500, 400);
        CHECK(v.schedule_sets().retain.contains(2));
    }
    {
        StripViewport v = make2(same(3, 2000, 400), 500, 400);
        const StripScheduleSets s = v.schedule_sets();
        CHECK_FALSE(s.retain.contains(2));
        CHECK(s.retain.contains(1));
    }
}

TEST_CASE("StripColumns: visible_by_area orders on-screen pages by area", "[ui][strip]") {
    StripViewport v = make2({{300, 300}, {300, 400}, {300, 200}}, 1000, 1000);
    v.recompute_current();
    REQUIRE_FALSE(v.pinned());
    CHECK(v.visible_by_area() == std::vector<int>{1, 0, 2});  // 120,000 / 90,000 / 60,000
    v.navigate(2);
    REQUIRE(v.pinned());
    CHECK(v.visible_by_area() == std::vector<int>{2, 1, 0});
}

TEST_CASE("StripColumns: the background trim keeps on-screen pages only", "[ui][strip]") {
    StripViewport v = make2(same(3, 600, 400), 500, 400);
    v.scroll_to(v.layout().top(1));
    CHECK(v.retained_for_background(10) == std::vector<int>{1});
}

TEST_CASE("StripColumns: P walks up in descending order", "[ui][strip]") {
    StripViewport v = make2({{300, 300}, {300, 1600}, {300, 200}}, 1000, 500);
    v.scroll_to(1e12);
    v.scroll_to(716);
    REQUIRE(v.travel() == StripTravel::Up);
    const StripScheduleSets s = v.schedule_sets();
    CHECK(s.visible == StripPageSet{{1}});
    CHECK(s.prefetch == StripPageSet{{0, 2}});
    CHECK(s.travel == StripTravel::Up);

    ScheduleInput in;
    in.visible = s.visible;
    in.visible_by_area = s.visible_by_area;
    in.prefetch = s.prefetch;
    in.retain = s.retain;
    in.travel = s.travel;
    in.scale = 1.0f;
    in.l1_capacity = 10;
    in.l1_budget = kGiB;
    in.bytes_of = [](int) { return kMiB; };
    CHECK(plan_strip_pass({}, in).submit_p1 == std::vector<int>{2, 0});
}

// ---- Task 4: current page, pin and navigation (spec 4.7) ----
// Viewport input never derives the current page: each check recomputes first,
// as the canvas does.

namespace {

bool contains(const std::vector<int>& v, int page) {
    return std::find(v.begin(), v.end(), page) != v.end();
}

bool wholly_inside_x(const StripPageRect& r, double vp_w) {
    return r.x >= 0 && r.x + r.w <= vp_w;
}

}  // namespace

TEST_CASE("StripColumns: the current page follows the pan", "[ui][strip]") {
    StripViewport v = make2(same(5, 600, 400), 500, 400);
    v.scroll_to(v.layout().top(1));
    CHECK(v.recompute_current() == 1);
    v.pan_x_by(-1e9);
    CHECK(v.recompute_current() == 2);
    v.set_viewport(1300, 400);   // both pages wholly on screen, equal areas
    CHECK(v.recompute_current() == 1);
}

TEST_CASE("StripColumns: the top rule needs page 0 on screen", "[ui][strip]") {
    StripViewport v = make2(same(7, 600, 300), 500, 400);
    v.pan_x_by(-1e9);
    REQUIRE(v.scroll_y() == 0);
    CHECK(v.on_screen() == std::vector<int>{2});
    CHECK(v.recompute_current() == 2);
}

TEST_CASE("StripColumns: the bottom rule takes the last row's on-screen page", "[ui][strip]") {
    {
        StripViewport v = make2(same(7, 600, 300), 500, 400);
        v.scroll_to(1e12);
        CHECK(v.recompute_current() == 5);   // row 3's left page
    }
    {
        // The cover shows 172,000 DIP^2, page 1 only 4,000: the area rule would
        // name the cover.
        StripViewport v = make2({{600, 500}, {200, 40}, {600, 40}}, 500, 400);
        v.scroll_to(1e12);
        REQUIRE(v.scroll_y() == 164);
        CHECK(v.recompute_current() == 1);
    }
}

TEST_CASE("StripColumns: the current page is by area, not height", "[ui][strip]") {
    StripViewport v = make2({{100, 100}, {200, 280}, {750, 200}, {100, 100}, {100, 100}},
                            1000, 300);
    v.scroll_to(v.layout().top(1));
    REQUIRE(v.scroll_y() == 116);
    v.pan_x_by(-1e9);
    CHECK(v.recompute_current() == 2);   // 150,000 against 56,000; heights 200 against 280
}

TEST_CASE("StripColumns: Home brings the cover on screen", "[ui][strip]") {
    StripViewport v = make2(same(5, 600, 400), 500, 400);
    v.scroll_to(v.layout().top(3));
    v.pan_x_by(-1e9);
    v.key(StripKey::Home);
    CHECK(v.recompute_current() == 0);
    CHECK(v.pinned());
    CHECK(contains(v.on_screen(), 0));
}

TEST_CASE("StripColumns: End pins by vertical overlap", "[ui][strip]") {
    SECTION("an equal-height last row pins its right page, panned on screen") {
        StripViewport v = make2(same(5, 950, 400), 1000, 400);
        v.key(StripKey::End);
        CHECK(v.recompute_current() == 4);
        CHECK(v.pinned());
        CHECK(wholly_inside_x(v.page_rect(4), 1000));
    }
    SECTION("a short right page above the viewport leaves the left page") {
        StripViewport v = make2({{300, 300}, {300, 1600}, {300, 400}}, 1000, 300);
        v.key(StripKey::End);
        CHECK(v.recompute_current() == 1);
        CHECK(contains(v.on_screen(), 1));
    }
    SECTION("overlap, not area") {
        StripViewport v = make2({{100, 100}, {200, 280}, {750, 200}}, 1000, 300);
        v.scroll_to(1e12);
        v.pan_x_by(-1e9);   // the right page wholly on screen: 150,000 against 56,000
        v.key(StripKey::End);
        CHECK(v.recompute_current() == 1);
        CHECK(v.pinned());
    }
}

TEST_CASE("StripColumns: navigation brings its page on screen", "[ui][strip]") {
    {
        StripViewport v = make2(same(5, 950, 400), 1000, 400);
        v.navigate(2);
        CHECK(contains(v.on_screen(), 2));
        CHECK(wholly_inside_x(v.page_rect(2), 1000));
    }
    {
        StripViewport v = make2(same(5, 1500, 400), 1000, 400);
        v.navigate(2);
        CHECK(v.page_rect(2).x == 0);
    }
}

TEST_CASE("StripColumns: a pinned page survives zoom and resize", "[ui][strip]") {
    SECTION("zoom") {
        StripViewport v = make2(same(5, 496, 400), 1000, 400);
        v.navigate(2);
        REQUIRE(v.relayout(4.0));
        v.recompute_current();
        CHECK(v.pinned());
        CHECK(v.current_page() == 2);
        CHECK(contains(v.on_screen(), 2));
    }
    SECTION("resize") {
        StripViewport v = make2(same(5, 496, 400), 1000, 400);
        v.navigate(2);
        REQUIRE(v.page_rect(2).x == 504);
        v.set_viewport(400, 400);   // page 2 off screen until the resize pans
        v.recompute_current();
        CHECK(v.pinned());
        CHECK(v.page_rect(2).x == 0);
    }
}

TEST_CASE("StripColumns: a resize that leaves the pinned page below ends the pin", "[ui][strip]") {
    StripViewport v = make2({{300, 400}, {300, 200}, {300, 200}}, 1000, 600);
    v.key(StripKey::End);
    REQUIRE(v.scroll_y() == 24);
    REQUIRE(v.pinned());
    v.set_viewport(1000, 300);   // the last row now starts at viewport y 392
    CHECK_FALSE(v.pinned());
}

TEST_CASE("StripColumns: a horizontal pan ends the pin only off screen", "[ui][strip]") {
    StripViewport v = make2(same(5, 600, 400), 500, 400);
    v.navigate(1);
    v.pan_x_by(-50);
    CHECK(v.pinned());
    v.pan_x_by(-1e9);
    CHECK_FALSE(v.pinned());
}

TEST_CASE("StripColumns: one column keeps the pin on a horizontal pan", "[ui][strip]") {
    StripViewport v;
    v.set_viewport(1000, 500);
    v.build({{1000, 100}, {5000, 100}}, 1.0);
    v.navigate(1);
    v.pan_x_by(-1e9);
    CHECK(v.pinned());
}

// ---- Task 5: a search hit into view on both axes (spec 4.8) ----

TEST_CASE("StripColumns: a hit in the off-screen column is panned on screen", "[ui][strip]") {
    StripViewport v = make2(same(3, 600, 400), 500, 400);
    REQUIRE_FALSE(contains(v.on_screen(), 2));
    v.scroll_hit_into_view(2, 200, 212, 100, 160);
    const double x0 = v.page_rect(2).x + 100;
    const double x1 = v.page_rect(2).x + 160;
    CHECK(x0 >= 24);
    CHECK(x1 <= 500 - 24);
    v.recompute_current();
    CHECK(v.current_page() == 2);
    CHECK(v.pinned());
}

TEST_CASE("StripColumns: one column ignores a hit's x edges", "[ui][strip]") {
    StripViewport v;
    v.set_viewport(500, 400);
    v.build({{600, 400}, {600, 400}}, 1.0);
    v.scroll_hit_into_view(1, 200, 212, 400, 460);
    CHECK(v.pan_x_eff() == 0);
}

// Final review I-1: a minimised window sizes the canvas to 0 x 0. Nothing is on
// screen then, which must not end the pin or discard the pan.
TEST_CASE("StripColumns: a zero-size viewport keeps the pin and the pan", "[ui][strip]") {
    StripViewport v = make2(same(5, 600, 400), 500, 400);
    v.navigate(2);   // page 2's left edge at x = 0
    REQUIRE(v.pan_x_eff() == -608);
    v.set_viewport(0, 0);
    v.set_viewport(500, 400);
    v.recompute_current();
    CHECK(v.pinned());
    CHECK(v.pan_x_eff() == -608);
    CHECK(v.current_page() == 2);
}

// PR 2 merge gate (Codex): the pinned page is out of reach vertically, so no pan
// can bring it back. Panning to it anyway slid the cover, the only page still in
// view, off screen.
TEST_CASE("StripColumns: a pin lost vertically leaves the pan alone", "[ui][strip]") {
    StripViewport v = make2({{600, 400}, {600, 200}, {600, 200}}, 500, 600);
    v.key(StripKey::End);
    REQUIRE(v.pan_x_eff() == -608);
    v.pan_x_by(200);
    REQUIRE(v.pinned());
    REQUIRE(contains(v.on_screen(), 0));
    v.set_viewport(500, 300);   // the last row now starts at viewport y 400
    CHECK_FALSE(v.pinned());
    CHECK(v.pan_x_eff() == -408);
    CHECK(v.on_screen() == std::vector<int>{0});
}

// PR 2 merge gate (Codex): [0, vp_w) is empty at zero width, so a page that
// straddles x = 0 is not on screen and nothing is rendered or prefetched.
TEST_CASE("StripColumns: a zero-width viewport has nothing on screen", "[ui][strip]") {
    StripViewport v = make2(same(7, 600, 400), 500, 400);
    v.navigate(2);
    v.pan_x_by(300);
    REQUIRE(v.page_rect(1).x == -308);
    v.set_viewport(0, 400);
    REQUIRE(v.page_rect(1).x < 0);
    REQUIRE(v.page_rect(1).x + v.page_rect(1).w > 0);
    CHECK(v.on_screen().empty());
    CHECK(v.schedule_sets().visible.pages.empty());
    CHECK(v.schedule_sets().prefetch.pages.empty());
}

// ---------------------------------------------------------------------------
// #167 PR 3: the drag extent in two columns. A row by y, then a page of it by x.

TEST_CASE("StripColumns: the extent picks the row then the column", "[ui][strip]") {
    // Spine at 500: left pages at [96, 496], right ones at [504, 904]. Row 0 is
    // [8, 308], row 1 [316, 616], row 2 [624, 924].
    StripViewport v = make2(same(5, 400, 300), 1000, 700);
    CHECK(v.extent_page_at(300, 400) == std::optional<int>(1));
    CHECK(v.extent_page_at(700, 400) == std::optional<int>(2));
    CHECK(v.extent_page_at(499, 400) == std::optional<int>(1));   // the spine
    CHECK(v.extent_page_at(501, 400) == std::optional<int>(2));
    CHECK(v.extent_page_at(500, 400) == std::optional<int>(1));   // tie: the lower page
    CHECK(v.extent_page_at(700, 100) == std::optional<int>(0));   // the cover row's empty column
    CHECK(v.extent_page_at(300, 312) == std::optional<int>(0));   // tie: the lower row
    CHECK(v.extent_page_at(300, 5000) == std::optional<int>(3));
    CHECK(v.extent_page_at(-500, 400) == std::optional<int>(1));
    // Bands [-192, 108], [116, 416], [424, 724]: viewport, not document, y.
    v.scroll_to(200);
    REQUIRE(v.scroll_y() == 200);
    CHECK(v.extent_page_at(300, 450) == std::optional<int>(3));
    CHECK(v.extent_page_at(300, 50) == std::optional<int>(0));
}

TEST_CASE("StripColumns: the extent never leaves the screen", "[ui][strip]") {
    StripViewport v = make2({{1000, 600}, {1000, 1600}, {1000, 400}, {1000, 600}, {1000, 600}},
                            1000, 1300);
    v.scroll_to(v.layout().top(1) + 500);
    v.pan_x_by(-1e9);
    // Row 1 is still on screen vertically, but its pages are off it: page 1 to
    // the left, the short page 2 above.
    REQUIRE(v.on_screen() == std::vector<int>{4});
    CHECK(v.extent_page_at(500, 0) == std::optional<int>(4));
    CHECK(v.extent_page_at(-500, 0) == std::optional<int>(4));
}

TEST_CASE("StripColumns: the extent has nothing with nothing on screen", "[ui][strip]") {
    StripViewport v = make2(same(5, 400, 300), 0, 0);
    CHECK_FALSE(v.extent_page_at(0, 0).has_value());
}

TEST_CASE("StripColumns: one column ignores the extent's x", "[ui][strip]") {
    StripViewport v;
    v.set_viewport(1000, 250);
    v.build(same(5, 400, 100), 1.0);
    for (const double x : {-500.0, 0.0, 5000.0}) {
        for (const double y : {-30.0, 50.0, 112.0, 400.0}) {
            CAPTURE(x, y);
            CHECK(v.extent_page_at(x, y) == v.extent_page_at(y));
        }
    }
}

TEST_CASE("StripColumns: the spine and an empty column are gaps", "[ui][strip]") {
    StripViewport v = make2(same(5, 400, 300), 1000, 700);
    CHECK_FALSE(v.page_at(500, 400).has_value());
    CHECK_FALSE(v.page_at(700, 100).has_value());
    CHECK(v.page_at(700, 400) == std::optional<int>(2));
}

// ---- PR 4: place_page_x, the strip-to-strip carry's horizontal half (spec 4.8).

TEST_CASE("StripColumns: place_page_x puts the page's left edge at x", "[ui][strip]") {
    StripViewport v = make2(same(3, 1200, 400), 1000, 400);   // W = 2408, pan in [-1408, 0]
    v.navigate(2);
    v.place_page_x(2, -150);
    CHECK(v.page_rect(2).x == Approx(-150));
    CHECK(v.pinned());
    CHECK(v.current_page() == 2);
    v.navigate(1);
    v.place_page_x(1, -80);
    CHECK(v.page_rect(1).x == Approx(-80));
    v.place_page_x(1, 50);   // past the pan's end: clamped
    CHECK(v.page_rect(1).x == Approx(0).margin(1e-9));
    v.place_page_x(9, -300);   // no such page: nothing moves
    CHECK(v.page_rect(1).x == Approx(0).margin(1e-9));
}

TEST_CASE("StripColumns: place_page_x brings a page the clamp leaves off screen back",
          "[ui][strip]") {
    StripViewport v = make2({{100, 400}, {100, 400}, {2000, 400}}, 1000, 400);
    v.navigate(1);
    v.place_page_x(1, -500);
    const auto r = v.page_rect(1);
    CHECK(r.x >= 0);
    CHECK(r.x + r.w <= 1000);
    CHECK(v.pinned());
}

TEST_CASE("StripViewport: place_page_x in one column", "[ui][strip]") {
    StripViewport wide;
    wide.set_viewport(1000, 400);
    wide.build({{1500, 400}}, 1.0, 1);
    wide.navigate(0);
    wide.place_page_x(0, -200);
    CHECK(wide.page_rect(0).x == Approx(-200));

    // Page 0 fits, so it is centred whatever the pan: the pan is dropped, not left
    // to shift the wider neighbour.
    StripViewport mixed;
    mixed.set_viewport(1000, 400);
    mixed.build({{300, 150}, {1500, 150}}, 1.0, 1);
    mixed.navigate(0);
    mixed.set_desired_pan_x(-100);
    REQUIRE(mixed.pan_x_eff() == Approx(-100));
    mixed.place_page_x(0, 40);
    CHECK(mixed.pan_x_eff() == 0);
}
