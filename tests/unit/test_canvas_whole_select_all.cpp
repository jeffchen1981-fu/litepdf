// Whole-document Select All in the strip (#258 PR 2), canvas side: select_all builds the
// document's range, builds the current page at once and starts the background extractor;
// drain_extraction (D12) absorbs what landed and decides the outcome. The rig runs extraction on
// a deferred dispatcher, so a test runs the tasks itself and then stands in for MainWindow by
// calling the drain (spec 5.2).
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "CanvasRig.hpp"
#include "core/SelectionRange.hpp"
#include "core/TextSelection.hpp"
#include "ui/Clipboard.hpp"
#include "search_session_test_access.hpp"
#include "ui/PendingCopy.hpp"
#include "ui/detail/ExtractionDrain.hpp"
#include "ui/detail/PostCoalescer.hpp"

using namespace canvas_rig;
using litepdf::core::PageSpan;
using litepdf::core::SearchSessionTestAccess;
using litepdf::core::TextSelection;
using litepdf::ui::ClipboardWrite;
using litepdf::ui::CopyAction;
using litepdf::ui::CopyDecision;
using litepdf::ui::CopyError;
using litepdf::ui::CopyStep;
using litepdf::ui::DrainResult;
using litepdf::ui::LandedOutcome;
using litepdf::ui::PendingCopy;
using litepdf::ui::PostCoalescer;
using litepdf::ui::begin_copy;
using litepdf::ui::drain_every_view;
using litepdf::ui::drain_extraction;
using litepdf::ui::make_coalesced_poster;
using litepdf::ui::write_clipboard_text;

namespace {

constexpr const char* kStrip1000 = "tests/fixtures/strip-1000.pdf";
// Two pages, no text.
constexpr const char* kPageSize  = "tests/fixtures/page-size.pdf";
// One US Letter page with an empty content stream (plan ruling 6).
constexpr const char* kBlank1    = "tests/fixtures/blank-1page.pdf";
// Seven pages, all text.
constexpr const char* kSearch    = "tests/fixtures/search.pdf";

// strip-1000.pdf's line on page index i - 1.
std::string T(int n) { return "Strip page " + std::to_string(n) + " of 1000."; }

DrainResult drain(Rig& rig) { return drain_extraction(rig.view(), nullptr, 0); }

std::vector<std::string> split_crlf(const std::string& s) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t next = s.find("\r\n", at);
        if (next == std::string::npos) {
            out.push_back(s.substr(at));
            return out;
        }
        out.push_back(s.substr(at, next - at));
        at = next + 2;
    }
}

// A whole [lo, hi] selection whose only span is an empty one at `built`, standing for the page
// select_all would have built.
TextSelection whole(int lo, int hi, int built) {
    TextSelection sel;
    sel.anchor = {lo, {}};
    sel.extent = {hi, {}};
    sel.mode   = litepdf::core::SelectMode::Chars;
    sel.whole  = true;
    sel.spans[built] = PageSpan{};
    return sel;
}

// Makes the extractor's build of `page` throw std::bad_alloc (the §3.3 seam).
void throw_on_page(DocumentView& view, int page) {
    SearchSession::ExtractionTestHooks hooks;
    hooks.before_build = [page](int p) {
        if (p == page) throw std::bad_alloc();
    };
    SearchSessionTestAccess::set_extraction_hooks(view.search(), hooks);
}

// A message-only window, destroyed at scope end.
struct MessageWindow {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    MessageWindow() { REQUIRE(hwnd != nullptr); }
    ~MessageWindow() {
        if (hwnd) DestroyWindow(hwnd);
    }
    MessageWindow(const MessageWindow&) = delete;
    MessageWindow& operator=(const MessageWindow&) = delete;

    int take(UINT msg) {
        int n = 0;
        MSG m;
        while (PeekMessageW(&m, hwnd, msg, msg, PM_REMOVE)) ++n;
        return n;
    }
};

}  // namespace

TEST_CASE("PdfCanvas strip select all lands the other pages later", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->spans.size() == 1);

    rig.deferred().run_all();
    const DrainResult r = drain(rig);
    CHECK(r.pages.size() == 999);
    CHECK(r.outcome == LandedOutcome::CompleteText);
    CHECK_FALSE(r.cleared);
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->complete());

    // Per line, not one vector compare: a failing print of 1,000 strings looks like a hang.
    const std::vector<std::string> lines =
        split_crlf(Access::selection_copy_text(rig.canvas()));
    REQUIRE(lines.size() == 1000);
    int mismatches = 0;
    int first_bad  = -1;
    for (int i = 0; i < 1000; ++i) {
        if (lines[static_cast<std::size_t>(i)] != T(i + 1)) {
            if (first_bad < 0) first_bad = i;
            ++mismatches;
        }
    }
    INFO("first mismatching line " << first_bad);
    CHECK(mismatches == 0);
}

TEST_CASE("PdfCanvas a landed page on screen repaints and one off screen does not",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    REQUIRE(Access::strip_visible(rig.canvas()).contains(0));
    REQUIRE_FALSE(Access::strip_visible(rig.canvas()).contains(900));

    CHECK(rig.canvas().on_selection_drained({0}, false));
    CHECK_FALSE(rig.canvas().on_selection_drained({900}, false));
    CHECK(rig.canvas().on_selection_drained({900}, true));
}

TEST_CASE("PdfCanvas a failure far off screen still repaints the cleared highlight",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());

    // D7 queues the visible pages other than the built one first: run those slots alone.
    const auto visible = Access::strip_visible(rig.canvas());
    REQUIRE(visible.first == 0);
    const std::size_t k = static_cast<std::size_t>(visible.last - visible.first);
    for (std::size_t i = 0; i < k; ++i) rig.deferred().run(i);
    const DrainResult first = drain(rig);
    CHECK(first.pages.size() == k);
    CHECK(first.outcome == LandedOutcome::Running);
    REQUIRE(rig.view().selection().has_value());

    throw_on_page(rig.view(), 500);
    rig.deferred().run_all();
    const DrainResult r = drain(rig);
    REQUIRE_FALSE(r.pages.empty());
    for (int p : r.pages) REQUIRE(p > visible.last);
    CHECK(r.outcome == LandedOutcome::Failed);
    CHECK(r.cleared);
    CHECK_FALSE(rig.view().selection().has_value());
    CHECK_FALSE(rig.canvas().on_selection_drained(r.pages, false));
    CHECK(rig.canvas().on_selection_drained(r.pages, r.cleared));
}

TEST_CASE("PdfCanvas a second select all on a whole document is a no-op",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().select_all();
    const std::uint64_t gen = rig.view().selection_generation();
    REQUIRE(rig.deferred().queued() == 999);

    rig.canvas().select_all();
    CHECK(rig.view().selection_generation() == gen);
    CHECK(rig.deferred().queued() == 999);
}

TEST_CASE("PdfCanvas single page select all follows the page", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    REQUIRE(rig.view().current_page() == 0);
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());
    const std::uint64_t gen = rig.view().selection_generation();

    Access::navigate(rig.canvas(), 1);
    REQUIRE(rig.view().current_page() == 1);
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->anchor.page == 1);
    CHECK(rig.view().selection_generation() != gen);
}

TEST_CASE("PdfCanvas whole document extraction survives a layout switch a zoom a rotation and a tab switch",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    DocumentView& second = rig.second_view(kMarker);
    rig.enter_strip();
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());
    const std::uint64_t gen = rig.view().selection_generation();

    rig.view().set_continuous(false);
    rig.canvas().switch_layout(LayoutKind::PagedSingle, 1, true);
    rig.view().set_zoom_pct(1.5f);
    rig.view().rotate_cw();
    rig.canvas().set_view(&second);
    rig.canvas().set_view(&rig.view());
    CHECK(rig.view().selection_generation() == gen);

    rig.deferred().run_all();
    const DrainResult r = drain(rig);
    CHECK(r.outcome == LandedOutcome::CompleteText);
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->complete());
}

TEST_CASE("ExtractionDrain a drain reaches a background view", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    DocumentView& second = rig.second_view(kStrip1000);
    second.set_selection(whole(0, 999, 0));
    second.start_extraction(0, {});
    rig.deferred().run_all();

    const auto drains = drain_every_view({&rig.view(), &second}, nullptr, 0);
    REQUIRE(drains.size() == 2);
    CHECK(drains[0].view == &rig.view());
    CHECK(drains[0].result.pages.empty());
    CHECK(drains[1].view == &second);
    CHECK(drains[1].result.pages.size() == 999);
    REQUIRE(second.selection().has_value());
    CHECK(second.selection()->complete());
}

TEST_CASE("ExtractionDrain one spans-landed message is queued for every view",
          "[ui][canvas][selection]") {
    constexpr UINT kMsg = WM_APP + 1;
    MessageWindow win;
    auto gate = std::make_shared<PostCoalescer>();

    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    DocumentView& second = rig.second_view(kStrip1000);
    rig.view().set_on_extraction_update(make_coalesced_poster(win.hwnd, kMsg, gate));
    second.set_on_extraction_update(make_coalesced_poster(win.hwnd, kMsg, gate));

    rig.enter_strip();
    rig.canvas().select_all();
    second.set_selection(whole(0, 999, 0));
    second.start_extraction(0, {});
    REQUIRE(rig.deferred().queued() == 2 * 999);

    rig.deferred().run_all();
    CHECK(win.take(kMsg) == 1);

    // MainWindow's handler: release first, then drain every view (D9). The second view's final
    // post found the gate held and posted nothing; the drain still reaches it.
    gate->release();
    drain_every_view({&rig.view(), &second}, nullptr, 0);
    REQUIRE(second.selection().has_value());
    CHECK(second.selection()->complete());
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->complete());
}

TEST_CASE("ExtractionDrain a failure reaches the copy before the clear",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().select_all();
    REQUIRE(rig.view().selection().has_value());
    throw_on_page(rig.view(), 5);

    PendingCopy pc;
    const std::uint64_t gen = rig.view().selection_generation();
    REQUIRE_FALSE(pc.start({&rig.view(), gen}, false, {1, 1000}, 0).empty());
    REQUIRE(pc.active());

    rig.deferred().run_all();
    const DrainResult r = drain_extraction(rig.view(), &pc, 0);
    CHECK(r.outcome == LandedOutcome::Failed);
    REQUIRE_FALSE(r.steps.empty());
    CHECK(r.steps.back() == CopyStep{CopyAction::ShowError, CopyError::NoMemory});
    CHECK(r.cleared);
    CHECK_FALSE(rig.view().selection().has_value());
    CHECK_FALSE(pc.active());
}

TEST_CASE("ExtractionDrain a document with no text is cleared on completion",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kPageSize, Dispatch::Deferred);
    rig.enter_strip();
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();
    // Copy's enable state reads the selection's presence.
    REQUIRE(rig.view().selection().has_value());

    rig.deferred().run_all();
    const DrainResult r = drain(rig);
    CHECK(r.outcome == LandedOutcome::CompleteEmpty);
    CHECK(r.cleared);
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas strip select all completes at build time", "[ui][canvas][selection]") {
    // D6, plan ruling 6: one page means no extraction task and no observer call, so only
    // select_all's own drain can clear the empty selection.
    Rig rig(kWidth, kHeight, Layout::Single, kBlank1);
    rig.enter_strip();
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("ExtractionDrain a one-page whole selection completes with no task",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kBlank1, Dispatch::Deferred);
    rig.view().set_selection(whole(0, 0, 0));
    rig.view().start_extraction(0, {});
    CHECK(rig.deferred().queued() == 0);

    const DrainResult r = drain(rig);
    CHECK(r.outcome == LandedOutcome::CompleteEmpty);
    CHECK(r.cleared);
    CHECK_FALSE(rig.view().selection().has_value());
}

TEST_CASE("PdfCanvas single page select all is unchanged", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kMarker);
    Access::navigate(rig.canvas(), 1);
    REQUIRE(rig.view().current_page() == 1);
    REQUIRE(rig.canvas().can_select_all());
    rig.canvas().select_all();
    CHECK_FALSE(rig.view().selection().has_value());
}

// ---- begin_copy (#258 D13/D15, spec 3.5) ----

TEST_CASE("ExtractionDrain begin_copy waits for an incomplete selection then copies once",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kSearch, Dispatch::Deferred);
    rig.enter_strip();

    // A whole [0, 1] selection holding page 0's span only.
    TextSelection sel;
    sel.anchor = {0, {}};
    sel.extent = {1, {}};
    sel.mode   = litepdf::core::SelectMode::Chars;
    sel.whole  = true;
    const auto text0 = rig.view().text_for(0);
    litepdf::core::SpanEnds ends;
    REQUIRE(litepdf::core::span_ends(sel, 0, text0, ends));
    sel.spans[0] = litepdf::core::materialize_span(text0, ends, sel.mode, true);
    rig.view().set_selection(std::move(sel));
    rig.view().start_extraction(0, {});   // exactly page 1 is queued

    PendingCopy pc;
    const auto start = begin_copy(rig.view(), pc, false, std::nullopt, 0);
    CHECK(start.decision == CopyDecision::Wait);
    CHECK(start.steps == litepdf::ui::CopySteps{{CopyAction::BeginWait}, {CopyAction::StartTimer}});
    CHECK(pc.active());

    rig.deferred().run_all();
    const DrainResult r = drain_extraction(rig.view(), &pc, 10);
    int writes = 0;
    for (const CopyStep& st : r.steps) {
        if (st.action == CopyAction::WriteClipboard) ++writes;
    }
    CHECK(writes == 1);
    REQUIRE(rig.view().selection().has_value());
    CHECK(rig.view().selection()->complete());
    const std::string joined = litepdf::core::join_text(*rig.view().selection());
    const std::string t0     = rig.view().selection()->span(0)->text_utf8;
    const std::string t1     = rig.view().selection()->span(1)->text_utf8;
    CHECK_FALSE(t1.empty());
    CHECK(joined == t0 + "\r\n" + t1);
}

TEST_CASE("ExtractionDrain begin_copy does nothing while printing", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000, Dispatch::Deferred);
    rig.enter_strip();
    rig.canvas().select_all();   // incomplete: 1 of 1000 pages
    REQUIRE(rig.view().selection().has_value());
    REQUIRE_FALSE(rig.view().selection()->complete());

    PendingCopy pc;
    auto r = begin_copy(rig.view(), pc, true, std::nullopt, 0);
    CHECK(r.decision == CopyDecision::Nothing);
    CHECK(r.steps.empty());
    CHECK_FALSE(pc.active());

    rig.deferred().run_all();
    drain(rig);
    REQUIRE(rig.view().selection()->complete());
    r = begin_copy(rig.view(), pc, true, std::nullopt, 0);
    CHECK(r.decision == CopyDecision::Nothing);
    CHECK(r.steps.empty());
    CHECK_FALSE(pc.active());

    // D15 holds for the live drag's text too.
    r = begin_copy(rig.view(), pc, true, std::string("live"), 0);
    CHECK(r.decision == CopyDecision::Nothing);
}

TEST_CASE("ExtractionDrain begin_copy copies a complete selection at once",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    rig.enter_strip();
    const auto text = rig.view().text_for(0);
    litepdf::core::SelPoint first, last;
    REQUIRE(text.full_range(first, last));
    TextSelection sel;   // drag-shaped: one page, the page's own ends
    sel.anchor = {0, first};
    sel.extent = {0, last};
    sel.mode   = litepdf::core::SelectMode::Chars;
    litepdf::core::SpanEnds ends;
    REQUIRE(litepdf::core::span_ends(sel, 0, text, ends));
    sel.spans[0] = litepdf::core::materialize_span(text, ends, sel.mode, true);
    rig.view().set_selection(std::move(sel));
    REQUIRE(rig.view().selection()->complete());

    PendingCopy pc;
    const auto r = begin_copy(rig.view(), pc, false, std::nullopt, 0);
    CHECK(r.decision == CopyDecision::CopyNow);
    CHECK(r.text == litepdf::core::join_text(*rig.view().selection()));
    CHECK(r.text == T(1));
    CHECK(r.steps.empty());
    CHECK_FALSE(pc.active());
}

TEST_CASE("ExtractionDrain begin_copy copies a stale gesture's live text",
          "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    rig.view().set_zoom_pct(0.4f);
    rig.enter_strip();
    rig.canvas().strip_navigate(3);

    auto box_mid = [&](std::size_t page, const char* word) {
        const Document doc = open_fixture(kStrip1000);
        Document::SearchFlags flags;
        flags.match_case = true;
        flags.whole_word = true;
        const auto hits = doc.page_hits(page, word, flags);
        REQUIRE(hits.size() == 1);
        const auto r = Access::strip_page_rect(rig.canvas(), static_cast<int>(page));
        const double zoom = Access::strip_layout(rig.canvas()).zoom_pct();
        const float px = (hits[0].ul_x + hits[0].ur_x) * 0.5f;
        const float py = (hits[0].ul_y + hits[0].ll_y) * 0.5f;
        return std::pair<int, int>{static_cast<int>(r.x + px * zoom),
                                   static_cast<int>(r.y + py * zoom)};
    };
    const auto at = box_mid(3, "page");
    const auto to = box_mid(4, "of");

    Access::left_down(rig.canvas(), at.first, at.second);
    Access::left_up(rig.canvas(), at.first, at.second);
    Access::left_double(rig.canvas(), at.first, at.second);   // Words: commits the word
    Access::mouse_move(rig.canvas(), to.first, to.second);
    lose_capture_silently(rig.canvas());
    REQUIRE(rig.canvas().has_live_selection());
    REQUIRE(rig.view().selection().has_value());

    PendingCopy pc;
    const auto live = rig.canvas().live_copy_text();
    REQUIRE(live.has_value());
    const auto r = begin_copy(rig.view(), pc, false, live, 0);
    CHECK(r.decision == CopyDecision::CopyNow);
    CHECK(r.text == *live);
    CHECK_FALSE(r.text.empty());
    CHECK(r.text != litepdf::core::join_text(*rig.view().selection()));
}

TEST_CASE("ExtractionDrain begin_copy with no selection does nothing", "[ui][canvas][selection]") {
    Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);
    rig.enter_strip();
    REQUIRE_FALSE(rig.view().selection().has_value());
    CHECK_FALSE(rig.canvas().live_copy_text().has_value());

    PendingCopy pc;
    const auto r = begin_copy(rig.view(), pc, false, std::nullopt, 0);
    CHECK(r.decision == CopyDecision::Nothing);
    CHECK(r.steps.empty());
    CHECK_FALSE(pc.active());
}

TEST_CASE("Clipboard empty text touches nothing", "[ui][clipboard]") {
    CHECK(write_clipboard_text(nullptr, "") == ClipboardWrite::Empty);
}
