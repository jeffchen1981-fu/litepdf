// #54 Task 1: pure-logic tests for the full-screen geometry and session helpers.
//
// The iconic case and the "saved placement in full screen" cases are the
// load-bearing ones: a refit while minimized would resize the window to the
// monitor and un-minimize it, and persisting the live (full-screen) placement
// would restore the next launch into a borderless window.

#include "ui/detail/FullScreenMath.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using litepdf::ui::detail::full_screen_needs_refit;
using litepdf::ui::detail::session_placement;

namespace {
RECT make_rect(LONG l, LONG t, LONG r, LONG b) {
    RECT rc{};
    rc.left = l;
    rc.top = t;
    rc.right = r;
    rc.bottom = b;
    return rc;
}

WINDOWPLACEMENT make_placement(UINT show_cmd, const RECT& normal) {
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    wp.showCmd = show_cmd;
    wp.rcNormalPosition = normal;
    return wp;
}
}  // namespace

TEST_CASE("full_screen: refit false on an exact monitor match",
          "[ui][full_screen]") {
    const RECT mon = make_rect(0, 0, 1920, 1080);
    const RECT win = make_rect(0, 0, 1920, 1080);
    REQUIRE_FALSE(full_screen_needs_refit(win, mon, false));
}

TEST_CASE("full_screen: refit true when any edge differs by one",
          "[ui][full_screen]") {
    const RECT mon = make_rect(0, 0, 1920, 1080);
    REQUIRE(full_screen_needs_refit(make_rect(1, 0, 1920, 1080), mon, false));
    REQUIRE(full_screen_needs_refit(make_rect(0, -1, 1920, 1080), mon, false));
    REQUIRE(full_screen_needs_refit(make_rect(0, 0, 1919, 1080), mon, false));
    REQUIRE(full_screen_needs_refit(make_rect(0, 0, 1920, 1081), mon, false));
}

TEST_CASE("full_screen: refit true for the same size on another monitor",
          "[ui][full_screen]") {
    const RECT win = make_rect(0, 0, 1920, 1080);
    const RECT mon = make_rect(1920, 0, 3840, 1080);
    REQUIRE(full_screen_needs_refit(win, mon, false));
}

TEST_CASE("full_screen: refit true for a maximized-style rect inset by the frame",
          "[ui][full_screen]") {
    const RECT win = make_rect(-8, -8, 1928, 1048);
    const RECT mon = make_rect(0, 0, 1920, 1080);
    REQUIRE(full_screen_needs_refit(win, mon, false));
}

TEST_CASE("full_screen: refit skipped while iconic", "[ui][full_screen]") {
    const RECT win = make_rect(-32000, -32000, -31840, -31972);
    const RECT mon = make_rect(0, 0, 1920, 1080);
    REQUIRE_FALSE(full_screen_needs_refit(win, mon, true));
    REQUIRE(full_screen_needs_refit(win, mon, false));
}

TEST_CASE("full_screen: session keeps the live placement when windowed",
          "[ui][full_screen]") {
    const WINDOWPLACEMENT live =
        make_placement(SW_SHOWNORMAL, make_rect(100, 120, 900, 700));
    const WINDOWPLACEMENT saved =
        make_placement(SW_SHOWMAXIMIZED, make_rect(10, 20, 810, 620));

    const WINDOWPLACEMENT& got = session_placement(false, live, saved);
    REQUIRE(&got == &live);
    REQUIRE(got.showCmd == static_cast<UINT>(SW_SHOWNORMAL));
    REQUIRE(got.rcNormalPosition.left == 100);
    REQUIRE(got.rcNormalPosition.top == 120);
    REQUIRE(got.rcNormalPosition.right == 900);
    REQUIRE(got.rcNormalPosition.bottom == 700);
}

TEST_CASE("full_screen: session keeps the saved placement in full screen",
          "[ui][full_screen]") {
    const UINT show_cmd = GENERATE(static_cast<UINT>(SW_SHOWNORMAL),
                                   static_cast<UINT>(SW_SHOWMAXIMIZED));
    const WINDOWPLACEMENT live =
        make_placement(SW_SHOWNORMAL, make_rect(0, 0, 1920, 1080));
    const WINDOWPLACEMENT saved =
        make_placement(show_cmd, make_rect(10, 20, 810, 620));

    const WINDOWPLACEMENT& got = session_placement(true, live, saved);
    REQUIRE(&got == &saved);
    REQUIRE(got.showCmd == show_cmd);
    REQUIRE(got.rcNormalPosition.left == 10);
    REQUIRE(got.rcNormalPosition.top == 20);
    REQUIRE(got.rcNormalPosition.right == 810);
    REQUIRE(got.rcNormalPosition.bottom == 620);
}
