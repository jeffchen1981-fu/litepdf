// #167 PR 3: text prefetch in the two-column strip on a real PdfCanvas, driven
// through the rig. strip-1000.pdf, one heading line on each page. Row 1 is pages
// 1 and 2. Text messages stay queued until a test takes them.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "CanvasRig.hpp"
#include "core/TextSelection.hpp"

using namespace canvas_rig;
using litepdf::core::TextSelection;

namespace {

constexpr const char* kStrip1000 = "tests/fixtures/strip-1000.pdf";

struct TextRig : Rig {
    explicit TextRig(float zoom = 0.4f, Dispatch dispatch = Dispatch::Inline)
        : Rig(kWidth, kHeight, Layout::Spread, kStrip1000, dispatch) {
        view().set_zoom_pct(zoom);
    }
    // Row 1 current in the first pass, so both its P0s carry text.
    void enter_at_row_1() {
        view().set_current_page(1);
        enter_two_column_strip();
    }
    // A press and release on the middle of `page`.
    void click(int page) {
        const auto r = Access::strip_drawn_rect(canvas(), page);
        const int x = static_cast<int>(r.x + r.w * 0.5f);
        const int y = static_cast<int>(r.y + r.h * 0.5f);
        Access::left_down(canvas(), x, y);
        REQUIRE(Access::gesture_live(canvas()));
        Access::left_up(canvas(), x, y);
    }
    // Both renders of row 1 landed, its texts still queued, and page 2 submitted
    // once more with a set cancel flag: the worker skips that build and hands
    // back the returned serial.
    std::uint64_t drop_page_2() {
        enter_at_row_1();
        land_strip(1);
        land_strip(2);
        REQUIRE_FALSE(Access::strip_text_requested(canvas(), 2));
        REQUIRE(view().l1_contains(2));
        auto promise = std::make_shared<std::promise<std::uint64_t>>();
        auto serial = promise->get_future();
        view().request_page_render(
            2, 1, [](fz_pixmap*, fz_context*) {},
            std::make_shared<std::atomic<bool>>(true),
            [](Document::TextPage) {},
            [promise](std::uint64_t s) { promise->set_value(s); });
        REQUIRE(serial.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        return serial.get();
    }
    void send_drop(std::uint64_t serial, std::uint64_t epoch) {
        SendMessageW(canvas().hwnd(), WM_USER_TEXT_DROPPED, static_cast<WPARAM>(serial),
                     static_cast<LPARAM>(epoch));
    }
};

// The selection helpers of test_canvas_cross_page_selection.cpp. A DIP is a
// pixel in the rig; a point is the layout's zoom in DIPs.
struct Px { int x; int y; };

Px on_strip_page(Rig& rig, int page, float px, float py) {
    const auto r = Access::strip_page_rect(rig.canvas(), page);
    const double zoom = Access::strip_layout(rig.canvas()).zoom_pct();
    return Px{static_cast<int>(r.x + px * zoom), static_cast<int>(r.y + py * zoom)};
}

// The bounds, in points, of the "Strip" hit quad on strip-1000.pdf page `page`.
struct Box { float left, top, bottom; };

Box strip_line(int page) {
    const Document doc = open_fixture(kStrip1000);
    Document::SearchFlags flags;
    flags.match_case = true;
    flags.whole_word = true;
    const auto hits = doc.page_hits(static_cast<std::size_t>(page), "Strip", flags);
    REQUIRE(hits.size() == 1);
    return Box{hits[0].ul_x, hits[0].ul_y, hits[0].ll_y};
}

// 4 pt left of the line's first glyph, on the line's middle.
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

void press(Rig& rig, Px at) { Access::left_down(rig.canvas(), at.x, at.y); }
void move(Rig& rig, Px to) { Access::mouse_move(rig.canvas(), to.x, to.y); }
void release(Rig& rig, Px at) { Access::left_up(rig.canvas(), at.x, at.y); }

const TextSelection& committed(Rig& rig) {
    const auto& sel = rig.view().selection();
    REQUIRE(sel.has_value());
    return *sel;
}

std::vector<int> span_pages(const TextSelection& sel) {
    std::vector<int> out;
    for (const auto& [page, span] : sel.spans) {
        (void)span;
        out.push_back(page);
    }
    return out;
}

// strip-1000.pdf's line with number n (page index n - 1).
std::string T(int n) { return "Strip page " + std::to_string(n) + " of 1000."; }

}  // namespace

TEST_CASE("PdfCanvas two-column: a press on either page of the row builds nothing",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_at_row_1();
    rig.land_text({1, 2});
    const std::size_t builds = rig.view().sync_text_builds();
    rig.click(2);
    CHECK(rig.view().sync_text_builds() == builds);
    rig.click(1);
    CHECK(rig.view().sync_text_builds() == builds);
}

TEST_CASE("PdfCanvas two-column: a dropped text is asked for again at once",
          "[ui][canvas][strip]") {
    TextRig rig;
    const std::uint64_t serial = rig.drop_page_2();
    rig.send_drop(serial, rig.canvas().render_epoch());
    CHECK(Access::strip_text_requested(rig.canvas(), 2));
    CHECK(rig.view().text_pending_for(2));
}

TEST_CASE("PdfCanvas two-column: a stale drop asks for nothing", "[ui][canvas][strip]") {
    TextRig rig;
    const std::uint64_t serial = rig.drop_page_2();
    SECTION("another request's serial") {
        rig.send_drop(serial + 1000, rig.canvas().render_epoch());
    }
    SECTION("an earlier epoch") {
        rig.send_drop(serial, rig.canvas().render_epoch() - 1);
    }
    CHECK_FALSE(Access::strip_text_requested(rig.canvas(), 2));
    CHECK(rig.view().text_pending_for(2));
}

TEST_CASE("PdfCanvas two-column: a row reached after its renders were sent still gets its text",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_two_column_strip();
    // Room for all 11 renders, so no landing order evicts page 1 before its text is asked for.
    rig.view().set_l1_capacity(20);
    rig.canvas().strip_navigate(1);
    rig.land_text({1, 2});
    const std::size_t builds = rig.view().sync_text_builds();
    rig.click(2);
    CHECK(rig.view().sync_text_builds() == builds);
}

TEST_CASE("PdfCanvas two-column: crossing the spine keeps the row's text",
          "[ui][canvas][strip]") {
    TextRig rig(2.0f);
    rig.enter_at_row_1();
    rig.land_text({1});
    Access::pan_by(rig.canvas(), -1e6f, 0.0f);
    REQUIRE(rig.view().current_page() == 2);
    CHECK(rig.view().has_text_for(1));
    rig.land_text({1, 2});
}

TEST_CASE("PdfCanvas two-column: leaving for one column asks for the current page's text once",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_at_row_1();
    rig.land_text({1, 2});
    rig.view().set_dual_page(false);
    rig.canvas().switch_layout(LayoutKind::Strip, 1, true);
    CHECK_FALSE(rig.view().has_text_for(1));
    CHECK_FALSE(rig.view().has_text_for(2));
    rig.strip_kick(KickReason::Layout);
    CHECK(rig.view().text_pending_for(1));
    CHECK_FALSE(rig.view().text_pending_for(2));
    CHECK_FALSE(rig.view().has_text_for(2));
}

TEST_CASE("PdfCanvas two-column: a tab switch forgets the row's requests",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_at_row_1();
    rig.land_strip(1);
    rig.land_strip(2);
    REQUIRE(rig.view().text_pending_for(2));
    rig.canvas().set_view(&rig.second_view(kStrip1000));
    rig.canvas().set_view(&rig.view());
    CHECK_FALSE(rig.view().text_pending_for(1));
    CHECK_FALSE(rig.view().text_pending_for(2));
    rig.strip_kick(KickReason::TabSwitch);
    rig.land_text({1, 2});
}

TEST_CASE("PdfCanvas two-column: a row already rendered asks for both pages' text",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_two_column_strip();
    rig.land_strip(1);
    rig.land_strip(2);
    REQUIRE(rig.view().current_page() == 0);
    rig.canvas().strip_navigate(1);
    // No render is left to complete for row 1, so the page change alone asks.
    CHECK(Access::strip_text_requested(rig.canvas(), 1));
    CHECK(Access::strip_text_requested(rig.canvas(), 2));
    rig.land_text({1, 2});
}

TEST_CASE("PdfCanvas two-column: a layout switch forgets the row's requests",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_at_row_1();
    rig.land_strip(1);
    rig.land_strip(2);
    REQUIRE(rig.view().text_pending_for(2));
    rig.canvas().switch_layout(LayoutKind::Strip, 2, true);
    CHECK_FALSE(rig.view().text_pending_for(1));
    CHECK_FALSE(rig.view().text_pending_for(2));
    rig.strip_kick(KickReason::Layout);
    rig.land_text({1, 2});
}

TEST_CASE("PdfCanvas one column: a text drop message changes nothing", "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_strip();
    const int page = rig.view().current_page();
    const bool pending = rig.view().text_pending_for(page);
    SendMessageW(rig.canvas().hwnd(), WM_USER_TEXT_DROPPED, 1,
                 static_cast<LPARAM>(rig.canvas().render_epoch()));
    CHECK(rig.view().text_pending_for(page) == pending);
    CHECK_FALSE(Access::strip_text_requested(rig.canvas(), page));
}

TEST_CASE("PdfCanvas two-column: a drag down the left column takes the right pages between",
          "[ui][canvas][selection]") {
    TextRig rig;
    rig.enter_two_column_strip();
    rig.canvas().strip_navigate(1);

    // Pages 1 and 5 are left pages; 2 and 4 are right ones.
    press(rig, line_start(rig, 1));
    const Px to = line_end(rig, 5);
    move(rig, to);
    release(rig, to);
    CHECK(span_pages(committed(rig)) == std::vector<int>{1, 2, 3, 4, 5});
    CHECK(Access::selection_copy_text(rig.canvas()) ==
          T(2) + "\r\n" + T(3) + "\r\n" + T(4) + "\r\n" + T(5) + "\r\n" + T(6));

    // The extent follows x: page 4 is the right page of the second row.
    press(rig, line_start(rig, 1));
    const Px right = line_end(rig, 4);
    move(rig, right);
    release(rig, right);
    CHECK(span_pages(committed(rig)) == std::vector<int>{1, 2, 3, 4});
    CHECK(committed(rig).extent.page == 4);
}

TEST_CASE("PdfCanvas two-column: a press in the spine or an empty column clears the selection",
          "[ui][canvas][selection]") {
    TextRig rig;
    rig.enter_two_column_strip();
    // The cover row on top: page 0 in the left column, then row 1 below it.
    rig.canvas().strip_navigate(0);
    const auto select_a_line = [&rig] {
        press(rig, line_start(rig, 1));
        const Px to = line_end(rig, 1);
        move(rig, to);
        release(rig, to);
        REQUIRE(rig.view().selection().has_value());
    };
    const auto r0 = Access::strip_page_rect(rig.canvas(), 0);
    const auto r1 = Access::strip_page_rect(rig.canvas(), 1);
    const auto r2 = Access::strip_page_rect(rig.canvas(), 2);
    Px at{};
    select_a_line();
    SECTION("the spine") {
        at = Px{static_cast<int>((r1.x + r1.w + r2.x) * 0.5),
                static_cast<int>(r1.y + r1.h * 0.5)};
        REQUIRE(at.x > r1.x + r1.w);
        REQUIRE(at.x < r2.x);
    }
    SECTION("the cover row's empty column") {
        at = Px{static_cast<int>(r2.x + 50.0), static_cast<int>(r0.y + 50.0)};
    }
    REQUIRE(at.y >= 0);
    REQUIRE(at.y < kHeight);
    press(rig, at);
    CHECK_FALSE(Access::gesture_live(rig.canvas()));
    CHECK_FALSE(rig.view().selection().has_value());
    release(rig, at);
}

TEST_CASE("PdfCanvas two-column: auto-scroll carries the extent to a lower row",
          "[ui][canvas][selection]") {
    TextRig rig;
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    c.strip_navigate(1);
    RECT rc{};
    REQUIRE(GetClientRect(c.hwnd(), &rc));

    std::uint64_t t = 1000;
    Access::set_now_ms(c, t);
    const Px start = line_start(rig, 2);
    press(rig, start);
    move(rig, Px{start.x, static_cast<int>(rc.bottom - rc.top) + 40});
    REQUIRE(Access::auto_scroll_running(c));
    // The arming move already reaches a lower row without a scroll: the scroll
    // steps have to carry the extent past it.
    const int armed_row = Access::strip_layout(c).row_of(Access::live_extent_page(c));

    const double s0 = Access::strip_scroll_y(c);
    for (int i = 0; i < 40 && Access::strip_scroll_y(c) - s0 < 330.0; ++i) {
        Access::set_now_ms(c, t += 100);
        Access::auto_scroll_step(c);
        const std::vector<int> on = Access::strip_on_screen(c);
        CHECK(std::find(on.begin(), on.end(), Access::live_extent_page(c)) != on.end());
    }
    REQUIRE(Access::strip_scroll_y(c) - s0 >= 330.0);
    CHECK(Access::strip_layout(c).row_of(Access::live_extent_page(c)) > armed_row);
}

TEST_CASE("PdfCanvas two-column: select all selects the document", "[ui][canvas][selection]") {
    // Deferred: the extractor's tasks are queued and never run.
    TextRig rig(0.4f, Dispatch::Deferred);
    rig.enter_at_row_1();
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();

    const TextSelection& sel = committed(rig);
    CHECK(sel.whole);
    CHECK(sel.lo_page() == 0);
    CHECK(sel.hi_page() == 999);
}

TEST_CASE("PdfCanvas two-column: a hit paints on the right page", "[ui][canvas][selection]") {
    Rig rig;
    rig.enter_two_column_strip();
    PdfCanvas& c = rig.canvas();
    c.set_hits_source(hits_on_every_page());
    c.strip_navigate(1);
    rig.land_strip(1);
    rig.land_strip(2);

    // hit_at(2, 100): 100..200 x 100..118 pt on page 2.
    const auto r = Access::strip_page_rect(c, 2);
    const double zoom = Access::strip_layout(c).zoom_pct();
    const int x = static_cast<int>(r.x + 150.0 * zoom);
    const int y = static_cast<int>(r.y + 109.0 * zoom);
    const int below = static_cast<int>(r.y + 169.0 * zoom);
    REQUIRE(x < kWidth);
    REQUIRE(below < kHeight);
    const std::uint32_t px = Access::painted_pixel(c, x, y);
    CHECK(px != kWhite);
    CHECK(px != kChrome);
    CHECK(Access::painted_pixel(c, x, below) == kWhite);
    c.set_hits_source(nullptr);
}

// PR 4, Review Focus 3: Two-Page pressed during a selection drag.
TEST_CASE("PdfCanvas strip to strip: a live drag ends at a strip to strip switch",
          "[ui][canvas][strip]") {
    TextRig rig;
    rig.enter_strip();
    rig.canvas().strip_navigate(1);
    press(rig, line_start(rig, 1));
    move(rig, line_end(rig, 1));
    REQUIRE(Access::gesture_live(rig.canvas()));

    rig.view().set_dual_page(true);
    rig.canvas().switch_layout(LayoutKind::Strip, 2, true);
    rig.strip_kick(KickReason::Spread);
    CHECK_FALSE(Access::gesture_live(rig.canvas()));
    CHECK_FALSE(rig.view().selection().has_value());   // ended, not committed

    press(rig, line_start(rig, 1));
    CHECK(Access::gesture_live(rig.canvas()));
    move(rig, line_end(rig, 1));
    release(rig, line_end(rig, 1));
    CHECK(span_pages(committed(rig)) == std::vector<int>{1});
}
