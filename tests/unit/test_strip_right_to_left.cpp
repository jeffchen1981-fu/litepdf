// #276: two columns read right to left, driven headless through StripViewport.
// Sizes are PDF points at zoom 1, so 1 pt = 1 DIP; the gap G is 8 DIP. Each case
// that compares with left to right checks the reflection: x' = vp_w - (x + w).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <utility>
#include <vector>

#include "ui/detail/StripViewport.hpp"

using namespace litepdf::ui;
using Catch::Approx;

namespace {

StripViewport make(std::vector<StripPageSize> sizes, double w, double h, bool rtl,
                   int columns = 2) {
    StripViewport v;
    v.set_viewport(w, h);
    v.set_right_to_left(rtl);
    v.build(std::move(sizes), 1.0, columns);
    return v;
}

std::vector<StripPageSize> same(int n, double w, double h) {
    return std::vector<StripPageSize>(static_cast<std::size_t>(n), StripPageSize{w, h});
}

}  // namespace

TEST_CASE("StripRtl: the lower page, the cover and an odd tail sit on the right",
          "[ui][strip]") {
    const StripViewport v = make(same(4, 300, 400), 1000, 2000, true);
    CHECK(v.page_rect(1).x == 504);
    CHECK(v.page_rect(2).x == 196);
    CHECK(v.page_rect(0).x == 504);
    CHECK(v.page_rect(3).x == 504);
    CHECK(v.page_at(510, v.page_rect(1).y + 5) == 1);
    CHECK(v.page_at(200, v.page_rect(1).y + 5) == 2);
    CHECK(v.extent_page_at(990, v.page_rect(1).y + 5) == 1);
}

TEST_CASE("StripRtl: one column ignores the direction", "[ui][strip]") {
    StripViewport v = make({{300, 400}, {1500, 400}}, 1000, 2000, true, 1);
    CHECK(v.page_rect(1).x == 0);
    v.pan_x_by(-100);
    CHECK(v.pan_x_eff() == -100);
    CHECK(v.page_rect(1).x == -100);
}

TEST_CASE("StripRtl: a wide strip starts at its right edge and pans to its left one",
          "[ui][strip]") {
    StripViewport v = make(same(3, 600, 400), 1000, 400, true);
    CHECK(v.pan_x_eff() == 0);
    CHECK(v.page_rect(1).x + 600 == 1000);
    // Content dragged right by 50, as the hand tool and the Left key do.
    CHECK(v.pan_x_by(50));
    CHECK(v.page_rect(1).x == 450);
    CHECK(v.pan_x_by(1e9));
    CHECK(v.page_rect(2).x == 0);
    CHECK_FALSE(v.pan_x_by(10));
    CHECK(v.pan_x_by(-1e9));
    CHECK(v.page_rect(1).x + 600 == 1000);
}

TEST_CASE("StripRtl: the arrow keys follow the screen", "[ui][strip]") {
    StripViewport v = make(same(3, 600, 400), 1000, 400, true);
    CHECK_FALSE(v.key(StripKey::Right));        // already at the right edge
    const double x = v.page_rect(1).x;
    CHECK(v.key(StripKey::Left));
    CHECK(v.page_rect(1).x == x + kStripArrowStepDip);
    CHECK(v.key(StripKey::Right));
    CHECK(v.page_rect(1).x == x);
}

TEST_CASE("StripRtl: the right edge survives a zoom and a narrower viewport", "[ui][strip]") {
    StripViewport v = make(same(3, 600, 400), 1000, 400, true);
    v.relayout(2.0);
    CHECK(v.page_rect(1).x + 1200 == 1000);
    v.set_viewport(700, 400);
    CHECK(v.page_rect(1).x + 1200 == 700);
}

TEST_CASE("StripRtl: navigation pans its page on screen", "[ui][strip]") {
    StripViewport v = make(same(5, 600, 400), 700, 400, true);
    v.navigate(2);
    CHECK(v.page_rect(2).x == 0);
    CHECK(v.current_page() == 2);
    v.navigate(3);
    CHECK(v.page_rect(3).x + 600 == 700);
    v.key(StripKey::End);
    CHECK(v.page_rect(4).x == 0);
    v.key(StripKey::Home);
    CHECK(v.page_rect(0).x + 600 == 700);
}

TEST_CASE("StripRtl: a page wider than the viewport lands at its right edge", "[ui][strip]") {
    StripViewport v = make(same(5, 900, 400), 700, 400, true);
    v.navigate(2);
    CHECK(v.page_rect(2).x + 900 == 700);
    v.navigate(1);
    CHECK(v.page_rect(1).x + 900 == 700);
}

TEST_CASE("StripRtl: a hit off screen is centred", "[ui][strip]") {
    StripViewport v = make(same(3, 900, 400), 700, 400, true);
    REQUIRE(v.scroll_hit_into_view(2, 100, 118, 400, 460));
    const double x = v.page_rect(2).x;
    CHECK(x + 430 == Approx(350));
    // On screen by the margin: it stays.
    CHECK_FALSE(v.scroll_hit_into_view(2, 100, 118, 400, 460));
    CHECK(v.page_rect(2).x == x);
}

TEST_CASE("StripRtl: place_page_x puts the page's left edge where asked", "[ui][strip]") {
    StripViewport v = make(same(3, 900, 400), 700, 400, true);
    v.navigate(1);
    v.place_page_x(1, -50);
    CHECK(v.page_rect(1).x == -50);
    v.navigate(2);   // a pinned page is kept on screen, so pin the one to place
    v.place_page_x(2, -120);
    CHECK(v.page_rect(2).x == -120);
}

TEST_CASE("StripRtl: turning the direction mirrors the view in place", "[ui][strip]") {
    StripViewport v = make({{300, 300}, {900, 400}, {500, 700}, {600, 600}, {700, 500}},
                           800, 500, false);
    v.scroll_to(450);
    v.pan_x_by(-130);
    v.recompute_current();
    const auto on = v.on_screen();
    const auto by_area = v.visible_by_area();
    const int current = v.current_page();
    const double y = v.scroll_y();
    std::vector<StripPageRect> before;
    for (int p = 0; p < 5; ++p) before.push_back(v.page_rect(p));

    v.set_right_to_left(true);
    CHECK(v.on_screen() == on);
    CHECK(v.visible_by_area() == by_area);
    CHECK(v.recompute_current() == current);
    CHECK(v.scroll_y() == y);
    for (int p = 0; p < 5; ++p) {
        const StripPageRect& b = before[static_cast<std::size_t>(p)];
        CHECK(v.page_rect(p).x == Approx(800 - (b.x + b.w)));
        CHECK(v.page_rect(p).y == b.y);
    }
    v.set_right_to_left(false);
    for (int p = 0; p < 5; ++p) {
        CHECK(v.page_rect(p).x == before[static_cast<std::size_t>(p)].x);
    }
}
