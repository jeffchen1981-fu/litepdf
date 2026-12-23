// Cross-page selection (#168), canvas side: every selection the canvas builds
// -- Select All, a drag's commit, a double click's press-time word, and the
// live drag Copy reads -- goes through span_ends and materialize_span. PR 1's
// rows keep a selection on one page and pin that the reroute changed nothing a
// user sees. PR 2's rows drag across pages in the strip: the range update, the
// three-handle cache (D8), the nearest visible page (D9) and the layout zoom
// (D10).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "CanvasRig.hpp"
#include "core/TextSelection.hpp"

using namespace canvas_rig;
using Catch::Approx;
using litepdf::core::TextSelection;
using litepdf::ui::AutoScroll;
using litepdf::ui::AutoScrollZone;
using litepdf::ui::ScrollEdge;
using litepdf::ui::auto_scroll_dy;
using litepdf::ui::derive_current_page;
using litepdf::ui::extent_moved;
using litepdf::ui::kAutoScrollBandDip;
using litepdf::ui::kAutoScrollMaxElapsedMs;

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
// not DPI aware, so a DIP is a pixel; a point is the layout's zoom in DIPs.
Px on_strip_page(Rig& rig, int page, float px, float py) {
    const auto r = Access::strip_page_rect(rig.canvas(), page);
    const double zoom = Access::strip_layout(rig.canvas()).zoom_pct();
    return Px{static_cast<int>(r.x + px * zoom), static_cast<int>(r.y + py * zoom)};
}

// kMarker in the strip at zoom 1.0, `page` navigated and landed.
void marker_strip(Rig& rig, int page) {
    rig.view().set_zoom_pct(1.0f);
    rig.enter_strip();
    rig.canvas().strip_navigate(page);
    rig.land_strip(page);
}

// strip-1000.pdf in the strip at `zoom`, `page` navigated to. At zoom 0.4 a page is
// 316.8 DIP and the gap 8, so pages page..page+2 are on screen, their lines
// included.
void strip1000_at(Rig& rig, float zoom, int page) {
    rig.view().set_zoom_pct(zoom);
    rig.enter_strip();
    rig.canvas().strip_navigate(page);
}

// The line of strip-1000.pdf page `page`: its vertical middle, in points, and its
// start, 4 pt left of the "Strip" hit quad.
Box strip_line(int page) {
    return word_box(kStrip1000, static_cast<std::size_t>(page), "Strip");
}

Px line_start(Rig& rig, int page) {
    const Box b = strip_line(page);
    return on_strip_page(rig, page, b.left - 4.0f, (b.top + b.bottom) * 0.5f);
}

// 2 DIP inside the page's right edge, on the line's middle.
Px line_end(Rig& rig, int page) {
    const Box b = strip_line(page);
    const auto r = Access::strip_page_rect(rig.canvas(), page);
    const Px mid = on_strip_page(rig, page, 0.0f, (b.top + b.bottom) * 0.5f);
    return Px{static_cast<int>(r.x + r.w - 2.0), mid.y};
}

// The middle of strip page `page`'s rect.
Px mid_page(Rig& rig, int page) {
    const auto r = Access::strip_page_rect(rig.canvas(), page);
    return Px{static_cast<int>(r.x + r.w * 0.5), static_cast<int>(r.y + r.h * 0.5)};
}

std::vector<int> span_pages(const TextSelection& sel) {
    std::vector<int> out;
    for (const auto& [page, span] : sel.spans) {
        (void)span;
        out.push_back(page);
    }
    return out;
}

// strip-1000.pdf's line on page index i.
std::string T(int n) { return "Strip page " + std::to_string(n) + " of 1000."; }

// A row that sends Access::wheel needs a wheel that moves: at 0 lines it does
// nothing, and near 21 lines a still pointer can land in a gap.
void require_usual_wheel() {
    UINT lines = 0;
    REQUIRE(SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0));
    if (lines == WHEEL_PAGESCROLL) return;
    if (lines < 1 || lines > 20) SKIP("SPI_GETWHEELSCROLLLINES is " << lines);
}

void press(Rig& rig, Px at) { Access::left_down(rig.canvas(), at.x, at.y); }
void move(Rig& rig, Px to) { Access::mouse_move(rig.canvas(), to.x, to.y); }
void release(Rig& rig, Px at) { Access::left_up(rig.canvas(), at.x, at.y); }

const TextSelection& committed(Rig& rig) {
    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    return *sel;
}

}  // namespace

// #258 D3 (spec 3.7): the strip selects the document. Only the current page is built at once;
// the extractor's 999 tasks wait on the deferred dispatcher.
TEST_CASE("PdfCanvas strip select all selects the whole document", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(sel->anchor.page == 0);
    CHECK(sel->extent.page == 999);
    CHECK(sel->whole);
    REQUIRE(sel->spans.size() == 1);
    REQUIRE(sel->span(0) != nullptr);
    CHECK(sel->span(0)->text_utf8 == "Strip page 1 of 1000.");
    CHECK_FALSE(sel->complete());
    CHECK(rig.deferred().queued() == 999);
}

TEST_CASE("PdfCanvas single page select all builds a whole current-page selection",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(sel->whole);
    CHECK(sel->anchor.page == rig.view().current_page());
    CHECK(sel->extent.page == rig.view().current_page());
    CHECK(sel->spans.size() == 1);
    CHECK(join_text(*sel) == "Strip page 1 of 1000.");
}

// #258 D3 and R8 (spec 3.7): other pages may hold text, so a text-less current page still
// selects the document; that page gets an empty span.
TEST_CASE("PdfCanvas strip select all on a text-less page still selects the document",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().strip_navigate(1);
    REQUIRE(rig.view().current_page() == 1);
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(sel->whole);
    CHECK(sel->lo_page() == 0);
    CHECK(sel->hi_page() == 3);
    REQUIRE(sel->span(1) != nullptr);
    CHECK(sel->span(1)->text_utf8.empty());
    CHECK(sel->span(1)->quads.empty());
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

// ---------------------------------------------------------------------------
// PR 2: a strip drag crosses pages. strip-1000.pdf at zoom 0.4 with page 3 on top
// unless stated; page index i holds T(i + 1).

TEST_CASE("PdfCanvas a strip drag selects across three pages", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    const Px to = line_end(rig, 5);
    move(rig, to);

    const TextSelection& live = Access::live_selection(rig.canvas());
    CHECK(span_pages(live) == std::vector<int>{3, 4, 5});
    REQUIRE(live.span(4) != nullptr);
    CHECK(live.span(4)->text_utf8 == T(5));
    REQUIRE(live.span(3) != nullptr);
    REQUIRE(live.span(5) != nullptr);
    CHECK_FALSE(live.span(3)->quads.empty());
    CHECK_FALSE(live.span(5)->quads.empty());

    release(rig, to);
    const std::string want = T(4) + "\r\n" + T(5) + "\r\n" + T(6);
    CHECK(join_text(committed(rig)) == want);
    CHECK(Access::selection_copy_text(rig.canvas()) == want);
}

TEST_CASE("PdfCanvas a backward strip drag selects the same three pages",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_end(rig, 5));
    const Px to = line_start(rig, 3);
    move(rig, to);
    release(rig, to);

    const TextSelection& sel = committed(rig);
    CHECK(sel.anchor.page == 5);
    CHECK(sel.extent.page == 3);
    CHECK(join_text(sel) == T(4) + "\r\n" + T(5) + "\r\n" + T(6));
}

TEST_CASE("PdfCanvas a strip drag that shrinks drops the far page", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    move(rig, line_end(rig, 5));
    const std::size_t builds = rig.view().sync_text_builds();
    const Px to = line_end(rig, 4);
    move(rig, to);

    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{3, 4});
    // Page 4 entered as interior, so its handle was dropped: the shrink rebuilds it.
    CHECK(rig.view().sync_text_builds() == builds + 1);

    release(rig, to);
    CHECK(join_text(committed(rig)) == T(4) + "\r\n" + T(5));
}

TEST_CASE("PdfCanvas a strip drag back over one page boundary builds nothing",
          "[ui][canvas][selection]") {
    // D8: A -> B -> C -> B. The previous extent keeps its handle.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    move(rig, line_end(rig, 4));
    move(rig, line_end(rig, 5));
    const std::size_t builds = rig.view().sync_text_builds();
    move(rig, line_end(rig, 4));

    CHECK(rig.view().sync_text_builds() == builds);
    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{3, 4});
}

TEST_CASE("PdfCanvas a strip drag holds at most three text handles", "[ui][canvas][selection]") {
    // 0.25 is set_zoom_pct's floor: pages 3-6 are whole on screen, and page 7
    // shows its top 18 DIP.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.25f, 3);

    press(rig, mid_page(rig, 3));
    for (int page = 4; page <= 6; ++page) {
        move(rig, mid_page(rig, page));
        CHECK(Access::live_extent_page(rig.canvas()) == page);
        CHECK(Access::drag_cache_size(rig.canvas()) <= 3);
    }
    move(rig, Px{mid_page(rig, 3).x, kHeight - 5});
    CHECK(Access::drag_cache_size(rig.canvas()) == 3);
    CHECK(Access::live_extent_page(rig.canvas()) == 7);
}

TEST_CASE("PdfCanvas a strip drag maps a gap to the nearer page", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    const Px from = line_start(rig, 3);
    press(rig, from);
    const auto r3 = Access::strip_page_rect(rig.canvas(), 3);
    const auto r4 = Access::strip_page_rect(rig.canvas(), 4);
    const double b = r3.y + r3.h;
    const double t = r4.y;

    move(rig, Px{from.x, static_cast<int>(std::floor(b)) + 2});
    CHECK(Access::live_extent_page(rig.canvas()) == 3);
    CHECK(Access::live_extent(rig.canvas()).y == Approx(792.0));   // clamped to the page

    move(rig, Px{from.x, static_cast<int>(std::ceil(t)) - 2});
    CHECK(Access::live_extent_page(rig.canvas()) == 4);
    CHECK(Access::live_extent(rig.canvas()).y == Approx(0.0));
}

TEST_CASE("PdfCanvas a strip drag below the canvas stops at the screen's last page",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    const Px from = line_start(rig, 3);
    press(rig, from);
    move(rig, Px{from.x, kHeight + 200});

    // The page under the viewport's bottom edge, never the one past it.
    CHECK(Access::live_extent_page(rig.canvas()) == 5);
    RECT rc{};
    REQUIRE(GetClientRect(rig.canvas().hwnd(), &rc));
    const auto d = Access::strip_drawn_rect(rig.canvas(), 5);
    const double zoom = Access::strip_layout(rig.canvas()).zoom_pct();
    const double want_y = (static_cast<double>(rc.bottom - rc.top) - d.y) / zoom;
    CHECK(Access::live_extent(rig.canvas()).y == Approx(want_y).margin(0.5));
    CHECK(Access::live_selection(rig.canvas()).span(6) == nullptr);
}

TEST_CASE("PdfCanvas a strip drag above the canvas stops at the screen's first page",
          "[ui][canvas][selection]") {
    // PR-R1: the viewport top is page 3's anchor, which is page 2's bottom. The
    // clamped pointer ties pages 2 and 3, and only page 3 is on screen.
    {
        Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
        strip1000_at(rig, 0.4f, 3);

        const Px from = line_start(rig, 4);
        press(rig, from);
        move(rig, Px{from.x, -50});
        CHECK(Access::live_extent_page(rig.canvas()) == 3);
        CHECK(Access::live_extent(rig.canvas()).y == Approx(0.0));
        CHECK(Access::live_selection(rig.canvas()).span(2) == nullptr);
    }
    {
        Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
        strip1000_at(rig, 0.4f, 0);

        const Px from = line_start(rig, 1);
        press(rig, from);
        move(rig, Px{from.x, -50});
        CHECK(Access::live_extent_page(rig.canvas()) == 0);
    }
}

TEST_CASE("PdfCanvas a strip press maps through the layout zoom", "[ui][canvas][selection]") {
    // D10: a zoom whose relayout has not run yet must not map the press.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    rig.view().set_zoom_pct(0.8f);
    REQUIRE(Access::strip_layout(rig.canvas()).zoom_pct() == Approx(0.4));

    const Px at = line_start(rig, 3);
    press(rig, at);
    const auto d = Access::strip_drawn_rect(rig.canvas(), 3);
    const auto pt = Access::live_anchor(rig.canvas());
    CHECK(pt.x == Approx((at.x - d.x) / 0.4).margin(0.05));
    CHECK(pt.y == Approx((at.y - d.y) / 0.4).margin(0.05));
}

TEST_CASE("PdfCanvas a words drag across a page break snaps each end on its own page",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    const Box w = word_box(kStrip1000, 3, "page");
    const Px at = on_strip_page(rig, 3, (w.left + w.right) * 0.5f, (w.top + w.bottom) * 0.5f);
    const Box o = word_box(kStrip1000, 4, "of");
    const Px to = on_strip_page(rig, 4, (o.left + o.right) * 0.5f, (o.top + o.bottom) * 0.5f);

    Access::left_down(rig.canvas(), at.x, at.y);
    Access::left_up(rig.canvas(), at.x, at.y);
    Access::left_double(rig.canvas(), at.x, at.y);   // Words
    move(rig, to);
    release(rig, to);

    CHECK(join_text(committed(rig)) == "page 4 of 1000.\r\nStrip page 5 of");
}

TEST_CASE("PdfCanvas a drag that flips across the anchor keeps only the new side",
          "[ui][canvas][selection]") {
    // Review Focus 1: forward to backward in one move.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_end(rig, 4));
    move(rig, line_end(rig, 5));
    const Px to = line_start(rig, 3);
    move(rig, to);

    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{3, 4});
    release(rig, to);
    CHECK(join_text(committed(rig)) == T(4) + "\r\n" + T(5));
}

TEST_CASE("PdfCanvas a drag back onto the anchor page is a one-page selection again",
          "[ui][canvas][selection]") {
    // Review Focus 2.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    move(rig, line_end(rig, 5));
    const Px to = line_end(rig, 3);
    move(rig, to);

    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{3});
    release(rig, to);
    CHECK(join_text(committed(rig)) == T(4));
}

TEST_CASE("PdfCanvas a drag from a text-less page selects the next page's text",
          "[ui][canvas][selection]") {
    // Review Focus 3: the anchor page has no text, so its span stays empty.
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.view().set_zoom_pct(0.4f);
    rig.enter_strip();
    rig.canvas().strip_navigate(1);

    const auto r1 = Access::strip_page_rect(rig.canvas(), 1);
    press(rig, Px{static_cast<int>(r1.x + 20.0), static_cast<int>(r1.y + 20.0)});
    REQUIRE(Access::gesture_live(rig.canvas()));
    {
        const TextSelection& live = Access::live_selection(rig.canvas());
        REQUIRE(live.spans.count(1) == 1);
        CHECK(live.spans.at(1).quads.empty());
    }

    const Box z = word_box(kMarker, kMarkWordPage, "ZENITH");
    const auto r2 = Access::strip_page_rect(rig.canvas(), kMarkWordPage);
    const Px below = on_strip_page(rig, kMarkWordPage, 0.0f, z.bottom + 10.0f);
    const Px to{static_cast<int>(r2.x + r2.w - 2.0), below.y};
    move(rig, to);
    release(rig, to);

    const TextSelection& sel = committed(rig);
    CHECK(join_text(sel) == "ZENITH");
    REQUIRE(sel.spans.count(1) == 1);
    CHECK(sel.spans.at(1).quads.empty());
    CHECK(sel.spans.at(1).text_utf8.empty());
}

TEST_CASE("PdfCanvas a drag keeps its anchor text after the current page moves on",
          "[ui][canvas][selection]") {
    // Review Focus 4: the anchor's handle is the #98 slot's share, and a strip
    // scroll that moves the current page empties the slot.
    require_usual_wheel();
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    REQUIRE(rig.view().current_page() == 3);

    press(rig, line_start(rig, 3));
    // At one line a notch is 16 DIP and a page 324.8.
    for (int i = 0; i < 60 && rig.view().current_page() <= 3; ++i) {
        Access::wheel(rig.canvas(), -120);
    }
    REQUIRE(rig.view().current_page() > 3);

    const Px to = line_end(rig, rig.view().current_page());
    move(rig, to);
    release(rig, to);
    const std::string text = join_text(committed(rig));
    CHECK(text.rfind(T(4) + "\r\n", 0) == 0);
}

TEST_CASE("PdfCanvas copy during a stale cross-page drag is the live range and builds nothing",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    const Px to = line_end(rig, 5);
    move(rig, to);
    lose_capture_silently(rig.canvas());
    const std::size_t builds = rig.view().sync_text_builds();

    // R1: Copy materialises the two ends from the cache.
    CHECK(Access::selection_copy_text(rig.canvas()) == T(4) + "\r\n" + T(5) + "\r\n" + T(6));
    CHECK(rig.view().sync_text_builds() == builds);

    // The next move finds the gesture stale and cancels it.
    move(rig, to);
    CHECK_FALSE(Access::gesture_live(rig.canvas()));
}

TEST_CASE("PdfCanvas a drag that flips back across the anchor drops the old side's interior page",
          "[ui][canvas][selection]") {
    // Review Focus 1, the other direction: backward to forward in one move.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.25f, 3);
    const auto r6 = Access::strip_page_rect(rig.canvas(), 6);
    REQUIRE(r6.y + r6.h <= kHeight);

    press(rig, line_end(rig, 5));
    move(rig, line_start(rig, 3));
    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{3, 4, 5});
    const Px to = line_end(rig, 6);
    move(rig, to);

    CHECK(span_pages(Access::live_selection(rig.canvas())) == std::vector<int>{5, 6});
    release(rig, to);
    // The anchor is at page 5's line end, so a forward drag takes nothing from page 5.
    CHECK(join_text(committed(rig)) == T(7));
}

// ---------------------------------------------------------------------------
// PR 2: the damaged pages (kDamagedText): pages 0, 1, 4, 7 read with text; 2, 3, 5, 6 do not.

namespace {

// At zoom 0.25 (the floor) the tops are 8, 164.75, 272.75, 429.5, 586.25 and 794.25
// DIP for pages 0-5, so pages 0-4 are whole on screen.
void damaged_strip(Rig& rig) {
    rig.view().set_zoom_pct(0.25f);
    rig.enter_strip();
    REQUIRE(rig.canvas().layout() == LayoutKind::Strip);
    REQUIRE(rig.view().current_page() == 0);
    const auto r4 = Access::strip_page_rect(rig.canvas(), 4);
    REQUIRE(r4.y + r4.h < kHeight);
}

// 1 DIP inside page `p`'s top-left / bottom-right corner.
Px corner_tl(Rig& rig, int p) {
    const auto r = Access::strip_page_rect(rig.canvas(), p);
    return Px{static_cast<int>(r.x + 1.0), static_cast<int>(r.y + 1.0)};
}
Px corner_br(Rig& rig, int p) {
    const auto r = Access::strip_page_rect(rig.canvas(), p);
    return Px{static_cast<int>(r.x + r.w - 1.0), static_cast<int>(r.y + r.h - 1.0)};
}

std::string D(int n) { return "Damaged fixture page " + std::to_string(n) + "."; }

}  // namespace

TEST_CASE("PdfCanvas a strip drag onto a page that cannot be read goes on",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kDamagedText);
    damaged_strip(rig);

    press(rig, corner_tl(rig, 1));
    const std::size_t c0 = rig.view().sync_text_builds();
    move(rig, mid_page(rig, 2));
    const Px in2 = mid_page(rig, 2);
    for (int i = 1; i <= 4; ++i) move(rig, Px{in2.x + i, in2.y});
    CHECK(rig.view().sync_text_builds() == c0 + 1);
    CHECK(Access::gesture_live(rig.canvas()));
    {
        const TextSelection& live = Access::live_selection(rig.canvas());
        REQUIRE(live.spans.count(2) == 1);
        CHECK(live.spans.at(2).quads.empty());
        CHECK(live.spans.at(2).text_utf8.empty());
    }

    const Px to = corner_br(rig, 4);
    move(rig, to);
    release(rig, to);
    const TextSelection& sel = committed(rig);
    CHECK(join_text(sel) == D(2) + "\r\n" + D(5));
    REQUIRE(sel.spans.count(2) == 1);
    REQUIRE(sel.spans.count(3) == 1);
    CHECK(sel.spans.at(2).text_utf8.empty());
    CHECK(sel.spans.at(3).text_utf8.empty());
}

TEST_CASE("PdfCanvas a strip drag across unreadable pages joins their neighbours",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kDamagedText);
    damaged_strip(rig);

    press(rig, corner_tl(rig, 1));
    const std::size_t c0 = rig.view().sync_text_builds();
    move(rig, corner_br(rig, 4));
    CHECK(rig.view().sync_text_builds() == c0 + 3);   // pages 2, 3 and 4
    const Px in4 = mid_page(rig, 4);
    for (int i = 1; i <= 3; ++i) move(rig, Px{in4.x + i, in4.y});
    CHECK(rig.view().sync_text_builds() == c0 + 3);

    // Pages 2 and 3 leave the range, then re-enter as interior.
    move(rig, mid_page(rig, 1));
    const Px to = corner_br(rig, 4);
    move(rig, to);
    CHECK(rig.view().sync_text_builds() == c0 + 3);

    release(rig, to);
    CHECK(join_text(committed(rig)) == D(2) + "\r\n" + D(5));
}

TEST_CASE("PdfCanvas a strip drag does not retry a failed page it comes back to",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kDamagedText);
    damaged_strip(rig);

    press(rig, corner_tl(rig, 1));
    move(rig, mid_page(rig, 2));
    move(rig, corner_br(rig, 4));
    move(rig, corner_tl(rig, 0));   // the range flips past the anchor: pages 2-4 leave it
    const std::size_t c = rig.view().sync_text_builds();

    move(rig, mid_page(rig, 2));
    CHECK(rig.view().sync_text_builds() == c);
    CHECK(Access::gesture_live(rig.canvas()));
}

TEST_CASE("PdfCanvas a strip press on a page that cannot be read starts nothing",
          "[ui][canvas][selection]") {
    // R10: PR 1's press rule.
    Rig rig(kWidth, kHeight, Layout::Single, kDamagedText);
    damaged_strip(rig);

    press(rig, mid_page(rig, 2));
    CHECK_FALSE(Access::gesture_live(rig.canvas()));
}

TEST_CASE("PdfCanvas a new drag tries a page that failed in the last one again",
          "[ui][canvas][selection]") {
    // Review Focus 5: the failed set dies with the gesture.
    Rig rig(kWidth, kHeight, Layout::Single, kDamagedText);
    damaged_strip(rig);

    press(rig, corner_tl(rig, 1));
    move(rig, mid_page(rig, 2));
    release(rig, mid_page(rig, 2));

    press(rig, corner_tl(rig, 1));
    const std::size_t c0 = rig.view().sync_text_builds();
    move(rig, mid_page(rig, 2));
    CHECK(rig.view().sync_text_builds() == c0 + 1);
}

// ---------------------------------------------------------------------------
// Task 4: paint by span across pages (PR-R3), and D14's carry to the paged layouts.

namespace {

// The committed three-page drag of the rows below: pages 3..5 from the strip.
void drag_three_pages(Rig& rig) {
    strip1000_at(rig, 0.4f, 3);
    press(rig, line_start(rig, 3));
    const Px to = line_end(rig, 5);
    move(rig, to);
    release(rig, to);
}

const std::string kThreePagesText = T(4) + "\r\n" + T(5) + "\r\n" + T(6);

}  // namespace

TEST_CASE("PdfCanvas a strip selection paints each visible page's part",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    drag_three_pages(rig);

    CHECK(Access::paint_selection_pages(rig.canvas()) == std::vector<int>{3, 4, 5});

    // The viewport top is now page 4's bottom: pages 3 and 4 are off screen.
    rig.canvas().strip_navigate(5);
    CHECK(Access::paint_selection_pages(rig.canvas()) == std::vector<int>{5});
}

TEST_CASE("PdfCanvas a strip selection carried to single page paints the shown page",
          "[ui][canvas][selection]") {
    // D14, R7.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    drag_three_pages(rig);
    rig.canvas().strip_navigate(4);

    rig.view().set_continuous(false);
    rig.canvas().switch_layout(LayoutKind::PagedSingle, 1, true);
    rig.kick(4);
    rig.land_left();

    REQUIRE(rig.view().current_page() == 4);
    CHECK(Access::paint_selection_pages(rig.canvas()) == std::vector<int>{4});
    CHECK(Access::selection_copy_text(rig.canvas()) == kThreePagesText);
}

TEST_CASE("PdfCanvas a strip selection carried to the spread paints nothing",
          "[ui][canvas][selection]") {
    // D14, R7: the spread never paints a selection.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    drag_three_pages(rig);
    rig.canvas().strip_navigate(4);

    rig.view().set_continuous(false);
    rig.view().set_dual_page(true);
    rig.canvas().switch_layout(LayoutKind::PagedSpread, 1, true);
    rig.kick(4);
    rig.land_both();

    CHECK(Access::paint_selection_pages(rig.canvas()).empty());
    CHECK(Access::selection_copy_text(rig.canvas()) == kThreePagesText);
}

// ---------------------------------------------------------------------------
// Task 5: a strip change mid-drag re-maps the extent from the last pointer
// position (D11), and Home and End do nothing during a live drag (D15).

namespace {

// The strip page whose layout rect holds client pixel row `y`. REQUIREs one.
int page_under(Rig& rig, int y) {
    const int n = Access::strip_layout(rig.canvas()).page_count();
    for (int p = 0; p < n; ++p) {
        const auto r = Access::strip_page_rect(rig.canvas(), p);
        if (y >= r.y && y < r.y + r.h) return p;
    }
    FAIL("no strip page under y = " << y);
    return -1;
}

// The live extent is where the pointer at `at` maps on page `q` now.
void check_extent_at(Rig& rig, int q, Px at) {
    CHECK(Access::live_extent_page(rig.canvas()) == q);
    const auto want = Access::strip_page_point_at(rig.canvas(), q, at.x, at.y);
    const auto got  = Access::live_extent(rig.canvas());
    CHECK(got.x == Approx(want.x).margin(0.05));
    CHECK(got.y == Approx(want.y).margin(0.05));
}

}  // namespace

TEST_CASE("PdfCanvas a wheel mid-drag extends the selection without a move",
          "[ui][canvas][selection]") {
    // D11 / F1.
    require_usual_wheel();
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    const Px from = line_start(rig, 3);
    press(rig, from);
    const auto r4 = Access::strip_page_rect(rig.canvas(), 4);
    const Px at{from.x, static_cast<int>(r4.y + r4.h) - 4};
    move(rig, at);
    REQUIRE(Access::live_extent_page(rig.canvas()) == 4);

    const double before = Access::strip_scroll_y(rig.canvas());
    Access::wheel(rig.canvas(), -120);
    REQUIRE(Access::strip_scroll_y(rig.canvas()) > before);

    const int q = page_under(rig, at.y);
    CHECK(q >= 5);
    check_extent_at(rig, q, at);
    const std::vector<int> pages = span_pages(Access::live_selection(rig.canvas()));
    std::vector<int> want;
    for (int p = 3; p <= q; ++p) want.push_back(p);
    CHECK(pages == want);
}

TEST_CASE("PdfCanvas press wheel and release with no motion commits the pages scrolled across",
          "[ui][canvas][selection]") {
    require_usual_wheel();
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    const auto r4 = Access::strip_page_rect(rig.canvas(), 4);
    const Px at{static_cast<int>(r4.x + r4.w * 0.5), static_cast<int>(r4.y + r4.h) - 4};
    press(rig, at);
    // At least 48 DIP even at one line a notch: past page 5's line.
    for (int i = 0; i < 3; ++i) Access::wheel(rig.canvas(), -120);
    release(rig, at);

    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    CHECK(sel->anchor.page == 4);
    CHECK(sel->extent.page >= 5);
    CHECK_FALSE(join_text(*sel).empty());
}

TEST_CASE("PdfCanvas a zoom mid-drag re-maps the extent through the new layout",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    const Px at = line_end(rig, 4);
    move(rig, at);

    rig.view().set_zoom_pct(0.5f);
    // The Ctrl+wheel relayout: the strip relayouts and ends in strip_after_change.
    Access::resubmit(rig.canvas());
    REQUIRE(Access::strip_layout(rig.canvas()).zoom_pct() == Approx(0.5));

    const int q = page_under(rig, at.y);
    check_extent_at(rig, q, at);

    release(rig, at);
    CHECK(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas an input that moves nothing leaves a still press a click",
          "[ui][canvas][selection]") {
    require_usual_wheel();
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 0);
    REQUIRE(Access::strip_scroll_y(rig.canvas()) == 0.0);

    const Px at = line_start(rig, 0);
    press(rig, at);
    const auto pressed = Access::live_extent(rig.canvas());
    Access::wheel(rig.canvas(), 120);   // up, at the top: nothing moves

    const auto now = Access::live_extent(rig.canvas());
    CHECK(now.x == pressed.x);
    CHECK(now.y == pressed.y);
    CHECK(Access::live_extent_page(rig.canvas()) == 0);
    CHECK_FALSE(Access::gesture_moved(rig.canvas()));

    release(rig, at);
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas a rotated page's landing bitmap does not make a still press a drag",
          "[ui][canvas][selection]") {
    // D11's tolerance: the landing moves page 0's drawn rect from its layout rect
    // to the bitmap's natural extent, 0.72 DIP at zoom 1.0, and at 270 degrees the
    // local x is measured up from the drawn rect's bottom. A turn alone does not
    // make the bitmap stale (the view turns it with a transform), so the press
    // comes before page 0's first landing: no bitmap yet, the layout rect.
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    rig.view().set_zoom_pct(1.0f);
    rig.enter_strip();
    rig.rotate(false);   // 270 degrees, page 0 not landed

    const auto r = Access::strip_page_rect(rig.canvas(), 0);
    REQUIRE_FALSE(Access::strip_slot_fresh(rig.canvas(), 0));
    {
        const auto d = Access::strip_drawn_rect(rig.canvas(), 0);
        REQUIRE(d.w == static_cast<float>(r.w));
        REQUIRE(d.h == static_cast<float>(r.h));
    }
    const int x0 = static_cast<int>(r.x) + 200;
    const int y0 = static_cast<int>(r.y + 596.0) - 100;
    Access::left_down(rig.canvas(), x0, y0);
    REQUIRE(Access::gesture_live(rig.canvas()));
    const auto pressed = Access::live_anchor(rig.canvas());

    rig.land_strip(0);   // drawn rect: layout -> natural
    REQUIRE(Access::strip_drawn_rect(rig.canvas(), 0).h == 596.0f);
    Access::key(rig.canvas(), VK_LEFT);   // the page fits: a strip change that moves nothing

    const auto now = Access::live_extent(rig.canvas());
    CHECK(Access::live_extent_page(rig.canvas()) == 0);
    const double dx = static_cast<double>(now.x) - pressed.x;
    const double dy = static_cast<double>(now.y) - pressed.y;
    const double d  = std::sqrt(dx * dx + dy * dy);
    CHECK(d > 0.3);   // non-vacuous: the re-map did move the extent
    CHECK(d <= 1.0);
    CHECK_FALSE(Access::gesture_moved(rig.canvas()));

    Access::left_up(rig.canvas(), x0, y0);
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas End and Home do nothing during a strip selection drag",
          "[ui][canvas][selection]") {
    // D15.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    const Px at = line_end(rig, 4);
    move(rig, at);
    const double scroll = Access::strip_scroll_y(rig.canvas());
    const int    cur    = rig.view().current_page();
    const int    ext    = Access::live_extent_page(rig.canvas());

    for (const WPARAM vk : {static_cast<WPARAM>(VK_END), static_cast<WPARAM>(VK_HOME)}) {
        Access::key(rig.canvas(), vk);
        CHECK(Access::strip_scroll_y(rig.canvas()) == scroll);
        CHECK(rig.view().current_page() == cur);
        CHECK(Access::live_extent_page(rig.canvas()) == ext);
    }

    release(rig, at);
    Access::key(rig.canvas(), VK_END);
    CHECK(Access::strip_scroll_y(rig.canvas()) > scroll);
    CHECK(rig.view().current_page() == 999);
}

TEST_CASE("PdfCanvas End scrolls during a stale selection drag", "[ui][canvas][selection]") {
    // D15's capture condition: a drag that lost the capture is not live input.
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    move(rig, line_end(rig, 4));
    lose_capture_silently(rig.canvas());

    const double scroll = Access::strip_scroll_y(rig.canvas());
    const int    ext    = Access::live_extent_page(rig.canvas());
    const auto   ext_pt = Access::live_extent(rig.canvas());
    Access::key(rig.canvas(), VK_END);
    CHECK(Access::strip_scroll_y(rig.canvas()) > scroll);
    // D11: the re-map leaves a drag without the capture alone; the next move
    // cancels it.
    CHECK(Access::live_extent_page(rig.canvas()) == ext);
    const auto now = Access::live_extent(rig.canvas());
    CHECK(now.x == ext_pt.x);
    CHECK(now.y == ext_pt.y);
}

TEST_CASE("PdfCanvas fifty wheel notches mid-drag add a viewport of pages at a time",
          "[ui][canvas][selection]") {
    // D15, R1: each re-map steps the extent by what one scroll brought on screen.
    require_usual_wheel();
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);

    press(rig, line_start(rig, 3));
    move(rig, line_end(rig, 4));

    RECT rc{};
    REQUIRE(GetClientRect(rig.canvas().hwnd(), &rc));
    const double viewport_h = static_cast<double>(rc.bottom - rc.top);
    const int max_step = static_cast<int>(std::ceil(viewport_h / (316.8 + 8.0))) + 1;
    CHECK(max_step == 4);

    int prev = Access::live_extent_page(rig.canvas());
    for (int i = 0; i < 50; ++i) {
        Access::wheel(rig.canvas(), -120);
        const int now = Access::live_extent_page(rig.canvas());
        CHECK(now - prev <= max_step);
        prev = now;
    }
    CHECK(Access::gesture_live(rig.canvas()));
    CHECK(Access::live_extent_page(rig.canvas()) >= 6);
}

// ---------------------------------------------------------------------------
// #168 PR 3 Task 2: auto-scroll arms on a move into a band or past the canvas, and each
// step scrolls by speed times the time since the last step (spec D12).

namespace {

// The canvas client height. The rig is not DPI aware, so pixels are DIPs.
int client_h(Rig& rig) {
    RECT rc{};
    REQUIRE(GetClientRect(rig.canvas().hwnd(), &rc));
    return rc.bottom - rc.top;
}

// The zone of client row y with both bands live: what a step reads there.
AutoScrollZone zone_at(Rig& rig, int y) {
    AutoScroll a;
    return a.zone(static_cast<float>(y), static_cast<float>(client_h(rig)));
}

void move_at(Rig& rig, Px to, std::uint64_t t) {
    Access::set_now_ms(rig.canvas(), t);
    move(rig, to);
}

void step_at(Rig& rig, std::uint64_t t) {
    Access::set_now_ms(rig.canvas(), t);
    Access::auto_scroll_step(rig.canvas());
}

double scroll(Rig& rig) { return Access::strip_scroll_y(rig.canvas()); }

// A press at `at` on the clock's second 1000.
void press_at(Rig& rig, Px at) {
    Access::set_now_ms(rig.canvas(), 1000);
    press(rig, at);
}

}  // namespace

TEST_CASE("PdfCanvas auto-scroll below the canvas scrolls by speed times the time since the last step",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);

    const double s0 = scroll(rig);
    move_at(rig, Px{start.x, H + 40}, 1000);
    CHECK(Access::auto_scroll_running(c));
    CHECK(scroll(rig) == s0);   // PR3-R4: the arming move does not step

    const double want = auto_scroll_dy(zone_at(rig, H + 40), 40);
    CHECK(want > 0.0);
    step_at(rig, 1040);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));
}

// The canvas side of the Top edge: a negative client y, can_scroll_by(-dy), scroll_by(-dy),
// and the re-map carrying the extent up (PR gate finding: every other row drives Bottom).
TEST_CASE("PdfCanvas auto-scroll above the canvas scrolls up and the extent follows",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const Px start = line_start(rig, 3);
    REQUIRE(start.y >= static_cast<int>(kAutoScrollBandDip));   // the press is not in the top band
    press_at(rig, start);

    const double s0 = scroll(rig);
    REQUIRE(s0 > 0.0);
    move_at(rig, Px{start.x, -40}, 1000);
    REQUIRE(Access::auto_scroll_running(c));

    const double want = auto_scroll_dy(zone_at(rig, -40), 40);
    REQUIRE(want < 0.0);
    step_at(rig, 1040);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));

    // A page's worth of steps up: the extent leaves page 3 for a page above it.
    std::uint64_t t = 1040;
    for (int i = 0; i < 4; ++i) step_at(rig, t += 100);
    CHECK(scroll(rig) < s0 - 300.0);
    CHECK(Access::gesture_live(c));
    CHECK(Access::live_extent_page(c) < 3);
}

TEST_CASE("PdfCanvas auto-scroll two steps 15 ms apart scroll 15 ms each",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);

    const double want = auto_scroll_dy(zone_at(rig, H + 40), 15);
    REQUIRE(want > 0.0);
    double s0 = scroll(rig);
    step_at(rig, 1015);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));
    s0 = scroll(rig);
    step_at(rig, 1030);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));
}

TEST_CASE("PdfCanvas auto-scroll a late step scrolls by the 100 ms clamp",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);

    const double want = auto_scroll_dy(zone_at(rig, H + 40), kAutoScrollMaxElapsedMs);
    REQUIRE(want > 0.0);
    const double s0 = scroll(rig);
    step_at(rig, 1500);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));
}

TEST_CASE("PdfCanvas auto-scroll the band inside the bottom edge scrolls down",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    const int H = client_h(rig);
    const Px mid = mid_page(rig, 4);
    press_at(rig, mid);
    const int y = H - static_cast<int>(kAutoScrollBandDip / 2);
    move_at(rig, Px{mid.x, y}, 1000);

    const double want = auto_scroll_dy(zone_at(rig, y), 40);
    REQUIRE(want > 0.0);
    const double s0 = scroll(rig);
    step_at(rig, 1040);
    CHECK(scroll(rig) - s0 == Approx(want).margin(1e-6));
}

TEST_CASE("PdfCanvas auto-scroll the extent follows the scroll", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    const Px at{start.x, H - static_cast<int>(kAutoScrollBandDip / 2)};
    move_at(rig, at, 1000);

    const litepdf::core::SelEnd before{Access::live_extent_page(c), Access::live_extent(c)};
    const double s0 = scroll(rig);
    step_at(rig, 1100);
    REQUIRE(scroll(rig) > s0);

    check_extent_at(rig, Access::strip_extent_page_at(c, at.y), at);
    const litepdf::core::SelEnd now{Access::live_extent_page(c), Access::live_extent(c)};
    CHECK(extent_moved(before, now));
}

TEST_CASE("PdfCanvas auto-scroll a pointer back out of the zone stops at the next step",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);
    REQUIRE(Access::auto_scroll_running(c));

    const double s0 = scroll(rig);
    move_at(rig, mid_page(rig, 4), 1010);
    CHECK(scroll(rig) == s0);
    CHECK(Access::auto_scroll_running(c));   // a move out of the zone does not stop

    step_at(rig, 1020);
    CHECK(scroll(rig) == s0);
    CHECK_FALSE(Access::auto_scroll_running(c));
}

TEST_CASE("PdfCanvas auto-scroll a move in the zone steps by the time since the previous step",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);

    double s0 = scroll(rig);
    move_at(rig, Px{start.x, H + 60}, 1030);
    CHECK(scroll(rig) - s0 ==
          Approx(auto_scroll_dy(zone_at(rig, H + 60), 30)).margin(1e-6));
    s0 = scroll(rig);
    move_at(rig, Px{start.x, H + 60}, 1045);
    CHECK(scroll(rig) - s0 ==
          Approx(auto_scroll_dy(zone_at(rig, H + 60), 15)).margin(1e-6));
}

TEST_CASE("PdfCanvas auto-scroll at a document end keeps the pin and the current page",
          "[ui][canvas][selection]") {
    SECTION("short document") {
        Rig rig(kWidth, kHeight, Layout::Single, kMarker);
        rig.view().set_zoom_pct(0.25f);
        rig.enter_strip();
        rig.canvas().strip_navigate(2);
        PdfCanvas& c = rig.canvas();
        const int H = client_h(rig);
        const auto& layout = Access::strip_layout(c);
        REQUIRE(scroll(rig) == Approx(layout.total_height() - H).margin(1e-6));
        REQUIRE(Access::strip_pinned(c));
        REQUIRE(rig.view().current_page() == 2);
        REQUIRE(derive_current_page(layout, scroll(rig), H) == 3);

        const Px p = mid_page(rig, 0);
        press_at(rig, p);
        move_at(rig, Px{p.x, H + 40}, 1000);
        step_at(rig, 1050);

        CHECK(scroll(rig) == Approx(layout.total_height() - H).margin(1e-6));
        CHECK(Access::strip_pinned(c));
        CHECK(rig.view().current_page() == 2);
    }
    SECTION("long document") {
        Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
        strip1000_at(rig, 0.4f, 3);
        PdfCanvas& c = rig.canvas();
        const int H = client_h(rig);
        REQUIRE(Access::strip_pinned(c));
        REQUIRE(rig.view().current_page() == 3);

        const Px start = line_start(rig, 3);
        press_at(rig, start);
        move_at(rig, Px{start.x, H + 200}, 1000);
        const double s0 = scroll(rig);
        step_at(rig, 1100);
        REQUIRE(scroll(rig) - s0 > 16.0);

        CHECK_FALSE(Access::strip_pinned(c));
        const int want = derive_current_page(Access::strip_layout(c), scroll(rig), H);
        CHECK(rig.view().current_page() == want);
        CHECK(want != 3);
    }
}

TEST_CASE("PdfCanvas auto-scroll a press in the bottom band waits for the middle",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const int by = H - static_cast<int>(kAutoScrollBandDip / 2);
    const int mx = mid_page(rig, 5).x;
    REQUIRE(Access::strip_extent_page_at(c, by) >= 0);

    SECTION("band press") {
        press_at(rig, Px{mx, by});
        REQUIRE(Access::gesture_live(c));
        const double s0 = scroll(rig);
        move_at(rig, Px{mx + 40, by}, 1000);
        move_at(rig, Px{mx + 80, by}, 1050);
        CHECK_FALSE(Access::auto_scroll_running(c));
        CHECK(scroll(rig) == s0);

        move_at(rig, mid_page(rig, 4), 1060);
        move_at(rig, Px{mx, by}, 1070);
        CHECK(Access::auto_scroll_running(c));
        step_at(rig, 1110);
        CHECK(scroll(rig) - s0 == Approx(auto_scroll_dy(zone_at(rig, by), 40)).margin(1e-6));
    }
    SECTION("leaving the canvas") {
        press_at(rig, Px{mx, by});
        REQUIRE(Access::gesture_live(c));
        move_at(rig, Px{mx, H + 20}, 1000);
        CHECK(Access::auto_scroll_running(c));
        const double s0 = scroll(rig);
        step_at(rig, 1040);
        CHECK(scroll(rig) - s0 ==
              Approx(auto_scroll_dy(zone_at(rig, H + 20), 40)).margin(1e-6));
    }
}

TEST_CASE("PdfCanvas auto-scroll a stopped timer's late step does nothing after a resize",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);
    REQUIRE(Access::auto_scroll_running(c));

    const Px mid = mid_page(rig, 4);
    move_at(rig, mid, 1010);
    step_at(rig, 1020);
    REQUIRE_FALSE(Access::auto_scroll_running(c));
    REQUIRE(Access::gesture_live(c));

    SetWindowPos(c.hwnd(), nullptr, 0, 0, kWidth, mid.y + 10, SWP_NOMOVE | SWP_NOZORDER);
    REQUIRE(zone_at(rig, mid.y).edge == ScrollEdge::Bottom);

    const double s0 = scroll(rig);
    step_at(rig, 1060);   // a WM_TIMER queued before the KillTimer
    CHECK(scroll(rig) == s0);
    CHECK_FALSE(Access::auto_scroll_running(c));
}

// ---------------------------------------------------------------------------
// #168 PR 3 Task 3: every exit stops the timer, a stale drag cancels at the step, and a real
// WM_TIMER drives the step.

namespace {

// Press on page 3's line, then drag below the canvas so the timer is armed.
Px arm_below(Rig& rig) {
    PdfCanvas& c = rig.canvas();
    const int H = client_h(rig);
    const Px start = line_start(rig, 3);
    press_at(rig, start);
    move_at(rig, Px{start.x, H + 40}, 1000);
    REQUIRE(Access::auto_scroll_running(c));
    return start;
}

}  // namespace

TEST_CASE("PdfCanvas auto-scroll a stale drag cancels at the step and never scrolls",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    arm_below(rig);

    lose_capture_silently(c);
    const double s0 = scroll(rig);
    step_at(rig, 1050);
    CHECK_FALSE(Access::gesture_live(c));
    CHECK_FALSE(Access::auto_scroll_running(c));
    CHECK(scroll(rig) == s0);
}

TEST_CASE("PdfCanvas auto-scroll stops on release", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const Px start = arm_below(rig);
    const int H = client_h(rig);

    release(rig, Px{start.x, H + 40});   // the clock is still 1000: the release's move steps 0 ms
    CHECK_FALSE(Access::auto_scroll_running(c));

    const double s0 = scroll(rig);
    step_at(rig, 1100);   // a WM_TIMER queued before the KillTimer (PR3-R5)
    CHECK(scroll(rig) == s0);
}

TEST_CASE("PdfCanvas auto-scroll stops when the drag is cancelled", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    arm_below(rig);

    REQUIRE(GetCapture() == c.hwnd());
    ReleaseCapture();   // sends WM_CAPTURECHANGED, which runs cancel_gesture
    CHECK_FALSE(Access::gesture_live(c));
    CHECK_FALSE(Access::auto_scroll_running(c));
}

TEST_CASE("PdfCanvas auto-scroll stops on a layout switch", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    arm_below(rig);

    rig.view().set_continuous(false);
    rig.canvas().switch_layout(LayoutKind::PagedSingle, 1, true);
    CHECK_FALSE(Access::auto_scroll_running(c));
}

TEST_CASE("PdfCanvas auto-scroll runs from a real WM_TIMER", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    strip1000_at(rig, 0.4f, 3);
    PdfCanvas& c = rig.canvas();
    const Px start = arm_below(rig);
    const int H = client_h(rig);

    const double s0 = scroll(rig);
    Access::set_now_ms(c, 1050);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (scroll(rig) == s0) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        MSG m{};
        if (PeekMessageW(&m, c.hwnd(), WM_TIMER, WM_TIMER, PM_REMOVE)) {
            DispatchMessageW(&m);
        } else {
            Sleep(1);
        }
    }
    // Later timer messages step 0 ms: the clock stays at 1050.
    CHECK(scroll(rig) - s0 == Approx(auto_scroll_dy(zone_at(rig, H + 40), 50)).margin(1e-6));
    release(rig, Px{start.x, H + 40});
}
