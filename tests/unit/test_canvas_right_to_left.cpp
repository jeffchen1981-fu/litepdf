// #276: two-page view read right to left, on a real PdfCanvas through the rig.
// kPairs: cover 420 x 595 pt, then (1) 420 x 400, (2) 420 x 1600, (3) 420 x 1600,
// (4) 420 x 400. Every page has a coloured ruler, 16 pt wide, down its LEFT edge.
// In a 1000 wide canvas the slots are [0, 496] and [504, 1000].

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <utility>
#include <vector>

#include "CanvasRig.hpp"

using namespace canvas_rig;
using Catch::Approx;

namespace {

// The ruler's red is 0, which the page, the chrome and a hit never have.
bool is_ruler(std::uint32_t px) { return ((px >> 16) & 0xFFu) < 0x10u && (px & 0xFFu) > 0x80u; }

}  // namespace

TEST_CASE("PdfCanvas rtl: the spread puts the lower page on the right, unmirrored",
          "[ui][canvas][spread]") {
    Rig rig;
    rig.view().set_right_to_left(true);
    rig.kick(3);
    rig.land_both();
    PdfCanvas& c = rig.canvas();

    // Page 3 is 1600 pt tall and fills the height; page 4 is 400 pt and centred.
    CHECK(Access::painted_pixel(c, 750, 20) == kWhite);
    CHECK(Access::painted_pixel(c, 250, 20) == kChrome);
    CHECK(Access::painted_pixel(c, 250, kHeight / 2) == kWhite);
    // The ruler is still at each page's own left edge.
    CHECK(is_ruler(Access::painted_pixel(c, 510, kHeight / 2)));
    CHECK(is_ruler(Access::painted_pixel(c, 6, kHeight / 2)));
    CHECK_FALSE(is_ruler(Access::painted_pixel(c, 990, kHeight / 2)));
}

TEST_CASE("PdfCanvas rtl: hits follow their page to the other side", "[ui][canvas][spread]") {
    Rig rig;
    rig.view().set_right_to_left(true);
    rig.kick(3);
    rig.land_both();
    PdfCanvas& c = rig.canvas();
    const float pct = rig.view().zoom_pct();
    const int   qx  = static_cast<int>(150.0f * pct);
    const int   qy  = static_cast<int>(109.0f * pct);

    c.set_hits_source([](std::size_t page) {
        return page == 3 ? std::vector<SearchSession::Hit>{hit_at(3, 100.0f)}
                         : std::vector<SearchSession::Hit>{};
    });
    CHECK(Access::painted_pixel(c, 504 + qx, qy) != kWhite);
    const int top4 = (kHeight - static_cast<int>(page_dip(rig.view(), 400.0f))) / 2;
    CHECK(Access::painted_pixel(c, qx, top4 + qy) == kWhite);
    c.set_hits_source(nullptr);
}

TEST_CASE("PdfCanvas rtl: a page with no partner sits on the right", "[ui][canvas][spread]") {
    const int page = GENERATE(0, 3);
    CAPTURE(page);
    Rig rig(kWidth, kHeight, Layout::Spread, kMarker);
    rig.view().set_right_to_left(true);
    SECTION("in its slot, the empty one outlined on the left") {
        rig.view().set_zoom_pct(0.5f);
        rig.kick(page);
        rig.land_left();
        CHECK(Access::painted_pixel(rig.canvas(), 750, kHeight / 2) == kWhite);
        CHECK(Access::painted_pixel(rig.canvas(), 250, kHeight / 2) == kChrome);
        // The outline straddles x = 4 and x = 492, the mirror of 508.
        CHECK(Access::painted_pixel(rig.canvas(), 491, kHeight / 2) != kChrome);
        CHECK(Access::painted_pixel(rig.canvas(), 508, kHeight / 2) == kChrome);
    }
    SECTION("past its slot, when it is wider") {
        rig.view().set_zoom_pct(1.0f);
        rig.kick(page);
        rig.land_left();
        CHECK(Access::painted_pixel(rig.canvas(), 990, kHeight / 2) == kWhite);
        CHECK(Access::painted_pixel(rig.canvas(), 410, kHeight / 2) == kWhite);
        CHECK(Access::painted_pixel(rig.canvas(), 400, kHeight / 2) == kChrome);
    }
}

TEST_CASE("PdfCanvas rtl: a spread wider than the canvas starts at its right edge",
          "[ui][canvas][spread]") {
    // 50%: pages of 298 x 421 in slots of 146, so the pair overflows a 300 canvas.
    Rig rig(300, kHeight, Layout::Spread, kMarker);
    rig.view().set_right_to_left(true);
    rig.view().set_zoom_pct(0.5f);
    rig.kick(0);
    rig.land_left();
    rig.view().set_zoom_pct(1.0f);
    rig.kick(0);
    rig.land_left();
    PdfCanvas& c = rig.canvas();
    const float w = Access::content_extent(c).w;
    REQUIRE(w > 300.0f);

    // Page 0's ink starts 36 pt from its left edge, x = -260 when the right edge shows.
    CHECK(rig.pan_x() == 0.0f);
    CHECK_FALSE(is_dark(Access::painted_pixel(c, 70, 70)));

    SECTION("the Left key and a rightward drag reveal the left side") {
        Access::key(c, VK_RIGHT);
        CHECK(rig.pan_x() == 0.0f);                 // nothing further right
        Access::key(c, VK_LEFT);
        CHECK(rig.pan_x() == Approx(-100.0f));
        Access::pan_by(c, 1000.0f, 0.0f);
        CHECK(rig.pan_x() == Approx(300.0f - w));
        CHECK(is_dark(Access::painted_pixel(c, 70, 70)));   // the square, 36..108
    }
    SECTION("a tilt left reveals the left side") {
        Access::hwheel(c, 120);
        CHECK(rig.pan_x() == 0.0f);
        Access::hwheel(c, -120);
        CHECK(rig.pan_x() < 0.0f);
    }
}

TEST_CASE("PdfCanvas rtl: the toggle repaints the pair and renders nothing",
          "[ui][canvas][spread]") {
    Rig rig;
    rig.kick(3);
    rig.land_both();
    PdfCanvas& c = rig.canvas();
    Access::pan_by(c, 0.0f, -200.0f);
    const float y = rig.pan_y();
    REQUIRE(y < 0.0f);
    const int low = kHeight - 20;   // below the scrolled page 4, still on page 3
    ID2D1Bitmap* const left = Access::left_bitmap(c);
    REQUIRE(Access::painted_pixel(c, 750, low) == kChrome);

    c.set_right_to_left(true);
    CHECK(rig.view().right_to_left());
    CHECK(Access::left_bitmap(c) == left);
    CHECK(rig.view().current_page() == 3);
    CHECK(rig.pan_y() == y);
    CHECK(Access::painted_pixel(c, 750, low) == kWhite);
    CHECK(Access::painted_pixel(c, 250, low) == kChrome);
    c.set_right_to_left(false);
    CHECK(Access::painted_pixel(c, 750, low) == kChrome);
}

TEST_CASE("PdfCanvas rtl: a single page ignores the direction", "[ui][canvas]") {
    Rig rig(400, kHeight, Layout::Single, kMarker);
    rig.view().set_right_to_left(true);
    rig.view().set_zoom_pct(1.0f);
    rig.kick(0);
    rig.land_left();
    CHECK(Access::placement(rig.canvas()).x == 0.0f);
    Access::key(rig.canvas(), VK_RIGHT);
    CHECK(rig.pan_x() == Approx(-100.0f));
}

TEST_CASE("PdfCanvas rtl: a tab switch drops the outgoing page only when the direction differs",
          "[ui][canvas][spread]") {
    Rig rig;
    rig.kick(1);
    rig.land_both();
    DocumentView& other = rig.second_view(kPairs);
    other.set_dual_page(true);
    SECTION("the same direction keeps it until the next one lands") {
        rig.canvas().set_view(&other);
        CHECK(Access::left_bitmap(rig.canvas()) != nullptr);
    }
    SECTION("another direction") {
        other.set_right_to_left(true);
        rig.canvas().set_view(&other);
        CHECK(Access::left_bitmap(rig.canvas()) == nullptr);
    }
    SECTION("a direction toggled while shown counts") {
        rig.canvas().set_right_to_left(true);
        other.set_right_to_left(true);
        rig.canvas().set_view(&other);
        CHECK(Access::left_bitmap(rig.canvas()) != nullptr);
    }
    rig.canvas().set_view(&rig.view());
}

TEST_CASE("PdfCanvas rtl: two columns are mirrored and the toggle keeps the place",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.view().set_right_to_left(true);
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    CHECK(Access::strip_page_rect(c, 1).x > Access::strip_page_rect(c, 2).x);
    CHECK(Access::strip_page_rect(c, 0).x == Approx(504.0).margin(20));

    c.strip_navigate(3);
    const double y = Access::strip_scroll_y(c);
    const auto   on = Access::strip_on_screen(c);
    c.set_right_to_left(false);
    CHECK(Access::strip_page_rect(c, 3).x < Access::strip_page_rect(c, 4).x);
    CHECK(Access::strip_scroll_y(c) == y);
    CHECK(Access::strip_on_screen(c) == on);
    CHECK(rig.view().current_page() == 3);
}

TEST_CASE("PdfCanvas rtl: a strip laid out for another tab takes that tab's direction",
          "[ui][canvas][strip]") {
    Rig rig;
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    REQUIRE(Access::strip_page_rect(c, 1).x < Access::strip_page_rect(c, 2).x);
    DocumentView& other = rig.second_view(kPairs);
    other.set_dual_page(true);
    other.set_continuous(true);
    other.set_right_to_left(true);
    c.set_view(&other);
    rig.strip_kick(KickReason::TabSwitch);
    CHECK(Access::strip_page_rect(c, 1).x > Access::strip_page_rect(c, 2).x);
    c.set_view(&rig.view());
    rig.strip_kick(KickReason::TabSwitch);
    CHECK(Access::strip_page_rect(c, 1).x < Access::strip_page_rect(c, 2).x);
}

TEST_CASE("PdfCanvas rtl: a page shown alone keeps its place entering two columns",
          "[ui][canvas][strip]") {
    // Page 1 at 300%: 1785 DIPs in a 1000 wide canvas.
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.view().set_right_to_left(true);
    rig.view().set_zoom_pct(3.0f);
    rig.kick(1);
    rig.canvas().change_current_page(1);
    rig.land_left();
    Access::pan_by(rig.canvas(), -300.0f, 0.0f);
    REQUIRE(rig.pan_x() == Approx(-300.0f));
    rig.enter_two_column_strip();
    CHECK(Access::strip_page_rect(rig.canvas(), 1).x == Approx(-300.0));
}
