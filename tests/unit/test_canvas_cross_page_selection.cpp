// Cross-page selection (#168), canvas side: every selection the canvas builds
// -- Select All, a drag's commit, a double click's press-time word, and the
// live drag Copy reads -- goes through span_ends and materialize_span. PR 1
// keeps every selection on one page; these rows pin that the reroute changed
// nothing a user sees. PR 2 extends this file with the cross-page rows.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>

#include "CanvasRig.hpp"
#include "core/TextSelection.hpp"

using namespace canvas_rig;

namespace {

constexpr const char* kStrip1000 = "tests/fixtures/strip-1000.pdf";

// A hit quad's bounds, in points.
struct Box { float left, top, right, bottom; };

// The single whole-word hit for `word` on `page`, from a Document of its own.
Box word_box(const char* path, std::size_t page, const char* word) {
    const Document doc = open_fixture(path);
    Document::SearchFlags flags;
    flags.match_case = true;
    flags.whole_word = true;
    const auto hits = doc.page_hits(page, word, flags);
    REQUIRE(hits.size() == 1);
    const auto& h = hits[0];
    return Box{h.ul_x, h.ul_y, h.ur_x, h.ll_y};
}

struct Px { int x; int y; };

// Client pixel of the point (px, py), in points, on strip page `page`. The rig is
// not DPI aware and the zoom is 1.0, so a point is a DIP is a pixel.
Px on_strip_page(Rig& rig, int page, float px, float py) {
    const auto r = Access::strip_page_rect(rig.canvas(), page);
    return Px{static_cast<int>(r.x + px), static_cast<int>(r.y + py)};
}

// kMarker in the strip at zoom 1.0, `page` navigated and landed.
void marker_strip(Rig& rig, int page) {
    rig.view().set_zoom_pct(1.0f);
    rig.enter_strip();
    rig.canvas().strip_navigate(page);
    rig.land_strip(page);
}

}  // namespace

TEST_CASE("PdfCanvas strip select all selects the current page", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    rig.enter_strip();
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(sel->anchor.page == 0);
    CHECK(sel->extent.page == 0);
    CHECK(sel->spans.size() == 1);
    CHECK(join_text(*sel) == "Strip page 1 of 1000.");
}

TEST_CASE("PdfCanvas strip select all on a text-less page makes no selection",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.enter_strip();
    rig.canvas().strip_navigate(1);
    REQUIRE(rig.view().current_page() == 1);
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas a strip drag over a blank page commits no selection",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    marker_strip(rig, 1);

    const Px at = on_strip_page(rig, 1, 50.0f, 50.0f);
    Access::left_down(rig.canvas(), at.x, at.y);
    REQUIRE(Access::gesture_live(rig.canvas()));
    Access::mouse_move(rig.canvas(), at.x + 100, at.y);
    Access::left_up(rig.canvas(), at.x + 100, at.y);
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas a strip double click commits the word under it", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    marker_strip(rig, 0);

    const Box b = word_box(kMarker, 0, "marker");
    const Px at = on_strip_page(rig, 0, (b.left + b.right) * 0.5f, (b.top + b.bottom) * 0.5f);
    // Win32's real order. A second press while the first gesture is still live
    // is refused, so the first button-up is needed.
    Access::left_down(rig.canvas(), at.x, at.y);
    Access::left_up(rig.canvas(), at.x, at.y);
    Access::left_double(rig.canvas(), at.x, at.y);
    Access::left_up(rig.canvas(), at.x, at.y);

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(join_text(*sel) == "marker");
}

TEST_CASE("PdfCanvas copy text during a live drag is the live range", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    marker_strip(rig, 0);

    const Box first = word_box(kMarker, 0, "Rotation");
    const Box last  = word_box(kMarker, 0, "text");
    const float mid_y = (first.top + first.bottom) * 0.5f;
    // 3 pt past the line's end: inside the last glyph, the integer pixel could
    // truncate past its midpoint.
    const Px from = on_strip_page(rig, 0, first.left + 1.0f, mid_y);
    const Px to   = on_strip_page(rig, 0, last.right + 3.0f, mid_y);
    Access::left_down(rig.canvas(), from.x, from.y);
    Access::mouse_move(rig.canvas(), to.x, to.y);

    REQUIRE(rig.canvas().has_live_selection());
    CHECK(Access::selection_copy_text(rig.canvas()) == "Rotation marker text");

    Access::left_up(rig.canvas(), to.x, to.y);
    CHECK_FALSE(rig.canvas().has_live_selection());
    CHECK(Access::selection_copy_text(rig.canvas()) == "Rotation marker text");
}
