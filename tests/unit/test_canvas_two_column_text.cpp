// #167 PR 3: text prefetch in the two-column strip on a real PdfCanvas, driven
// through the rig. strip-1000.pdf, one heading line on each page. Row 1 is pages
// 1 and 2. Text messages stay queued until a test takes them.

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>

#include "CanvasRig.hpp"

using namespace canvas_rig;

namespace {

constexpr const char* kStrip1000 = "tests/fixtures/strip-1000.pdf";

struct TextRig : Rig {
    explicit TextRig(float zoom = 0.4f) : Rig(kWidth, kHeight, Layout::Spread, kStrip1000) {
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
