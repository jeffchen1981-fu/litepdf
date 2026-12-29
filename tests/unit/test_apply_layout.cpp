// #167 PR 4: ApplyLayout.hpp, what MainWindow runs on every tab switch and layout
// command, on a real canvas (MainWindow itself is not in this binary). kPairs:
// cover 420 x 595 pt, then (1) 420 x 400, (2) 420 x 1600, (3) 420 x 1600, (4) 420 x 400.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

#include "CanvasRig.hpp"
#include "ui/detail/ApplyLayout.hpp"

using namespace canvas_rig;
using litepdf::ui::EffectiveLayout;
using litepdf::ui::apply_layout;
using litepdf::ui::two_page_kick_page;

namespace {

constexpr EffectiveLayout kOneColumn{LayoutKind::Strip, 1};
constexpr EffectiveLayout kTwoColumns{LayoutKind::Strip, 2};
constexpr EffectiveLayout kSpread{LayoutKind::PagedSpread, 1};
constexpr EffectiveLayout kSingle{LayoutKind::PagedSingle, 1};

constexpr const char* kOnePage = "tests/fixtures/blank-1page.pdf";

// The layout as MainWindow enters it from a paged single page.
void enter(Rig& rig, const EffectiveLayout& target) {
    rig.view().set_dual_page(target.columns == 2);
    apply_layout(rig.canvas(), &rig.view(), target, true);
    rig.strip_kick(KickReason::Layout);
}

}  // namespace

TEST_CASE("apply_layout: one column to two and back", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kOneColumn);
    CHECK(rig.canvas().layout() == LayoutKind::Strip);
    CHECK(rig.canvas().strip_columns() == 1);
    CHECK(rig.view().continuous());
    CHECK(rig.view().l1_capacity() == 5);

    rig.view().set_dual_page(true);
    apply_layout(rig.canvas(), &rig.view(), kTwoColumns, true);
    CHECK(rig.canvas().strip_columns() == 2);
    CHECK(rig.view().continuous());
    CHECK(rig.view().two_column());
    CHECK(rig.view().l1_capacity() == 10);

    rig.view().set_dual_page(false);
    apply_layout(rig.canvas(), &rig.view(), kOneColumn, true);
    CHECK(rig.canvas().strip_columns() == 1);
    CHECK_FALSE(rig.view().two_column());
    CHECK(rig.view().l1_capacity() == 5);

    apply_layout(rig.canvas(), &rig.view(), kSingle, true);
    CHECK(rig.canvas().layout() == LayoutKind::PagedSingle);
    CHECK_FALSE(rig.view().continuous());
}

TEST_CASE("apply_layout: the same target switches nothing", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kTwoColumns);
    const auto epoch = rig.canvas().render_epoch();
    apply_layout(rig.canvas(), &rig.view(), kTwoColumns, true);
    CHECK(rig.canvas().render_epoch() == epoch);
    CHECK(rig.canvas().strip_columns() == 2);
}

// The preference was turned off in another tab: this one comes back in a layout the
// canvas already shows, still holding the cap of its two columns.
TEST_CASE("apply_layout: a tab switch sets the incoming view's cap", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kOneColumn);
    DocumentView& second = rig.second_view(kPairs);
    second.set_l1_capacity(10);
    rig.canvas().set_view(&second);
    apply_layout(rig.canvas(), &second, kOneColumn, false);
    CHECK(second.l1_capacity() == 5);
    CHECK(second.continuous());
}

TEST_CASE("apply_layout: no view is paged single", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kTwoColumns);
    rig.canvas().set_view(nullptr);
    apply_layout(rig.canvas(), nullptr, kSingle, false);
    CHECK(rig.canvas().layout() == LayoutKind::PagedSingle);
    CHECK(rig.canvas().strip_columns() == 1);
}

TEST_CASE("two_page_kick_page: a strip is not snapped to the left page",
          "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kOneColumn);
    rig.canvas().strip_navigate(2);
    REQUIRE(rig.view().current_page() == 2);
    int calls = 0;
    rig.canvas().set_on_page_changed([&calls](int) { ++calls; });

    rig.view().set_dual_page(true);
    apply_layout(rig.canvas(), &rig.view(), kTwoColumns, true);
    CHECK(two_page_kick_page(rig.canvas(), rig.view()) == 2);
    rig.strip_kick(KickReason::Spread);
    CHECK(rig.view().current_page() == 2);
    CHECK(Access::strip_pinned(rig.canvas()));
    CHECK(calls == 0);
}

TEST_CASE("two_page_kick_page: the paged spread is snapped", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    rig.canvas().change_current_page(2);
    int calls = 0;
    rig.canvas().set_on_page_changed([&calls](int) { ++calls; });

    rig.view().set_dual_page(true);
    apply_layout(rig.canvas(), &rig.view(), kSpread, true);
    CHECK(two_page_kick_page(rig.canvas(), rig.view()) == 1);
    CHECK(rig.view().current_page() == 1);
    CHECK(calls == 1);
}

// Review Focus 4.
TEST_CASE("apply_layout: a one-page document in two columns", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single, kOnePage);
    enter(rig, kTwoColumns);
    PdfCanvas& c = rig.canvas();
    const auto r = Access::strip_page_rect(c, 0);
    CHECK(r.w > 0);
    CHECK(r.x + r.w <= Access::strip_viewport_w(c) / 2);
    Access::key(c, VK_END);
    CHECK(rig.view().current_page() == 0);
    Access::key(c, VK_HOME);
    CHECK(rig.view().current_page() == 0);

    rig.view().set_dual_page(false);
    apply_layout(c, &rig.view(), kOneColumn, true);
    rig.strip_kick(KickReason::Spread);
    CHECK(rig.view().current_page() == 0);
    CHECK(Access::strip_on_screen(c) == std::vector<int>{0});
}

// Review Focus 5.
TEST_CASE("apply_layout: a rotation keeps a right page current", "[ui][canvas][strip]") {
    Rig rig(kWidth, kHeight, Layout::Single);
    enter(rig, kTwoColumns);
    rig.canvas().strip_navigate(2);
    rig.rotate(true);
    CHECK(rig.view().current_page() == 2);
    const auto on = Access::strip_on_screen(rig.canvas());
    CHECK(std::find(on.begin(), on.end(), 2) != on.end());
}
