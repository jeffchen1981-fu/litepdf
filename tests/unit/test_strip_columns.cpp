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
