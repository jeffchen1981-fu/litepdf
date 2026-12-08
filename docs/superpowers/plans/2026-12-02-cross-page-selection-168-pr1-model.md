# Cross-page selection (#168) PR 1 — data model and range builder — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give `TextSelection` its range shape and a pure range builder, with every selection
still on one page. A user sees no change.

**Architecture:**
1. `TextSelection` changes shape: two `(page, point)` ends and a sparse `std::map<int, PageSpan>`.
   `join_text` builds the copy text.
2. A new `src/core/SelectionRange` adds `span_ends` (which part of a page is selected) and
   `materialize_span` (snap → highlight → copy).
3. The canvas (press, drag, commit, Select All, Copy, both paint sites) moves onto them. Every
   range is still one page, because nothing in PR 1 lets the extent leave the anchor's page.

**Tech Stack:** C++17 (`cmake/CompilerFlags.cmake:5`, `cxx_std_17`), MSVC (VS 2022
BuildTools), CMake, Catch2, MuPDF 1.28.7, Win32/Direct2D.

**Spec:** `docs/superpowers/specs/2026-12-01-cross-page-selection-168-design.md` (`e2d5762`).
This plan is spec §6 item 1: §3.2, §3.3, §3.5, the §3.6 consumer updates, paint by lookup, and
§5.1.

## Global Constraints

- **Build Release only.** Tests link MuPDF's `/MT` static libs; a Debug build fails with
  LNK2038. Build:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  Run from PowerShell, from the worktree root.
- **Run the tests serially, from PowerShell, at the worktree root:**
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>"`, or with no argument for all of them.
  Never use `ctest -j`: MruList and ViewPrefs share a registry key.
- **Worktree build setup** (once, before Task 1, if `build/` is missing):
  - `third_party\mupdf` is empty here. Junction it:
    `cmd /c mklink /J third_party\mupdf C:\Users\User\projects\litepdf\third_party\mupdf`.
    Run `Remove-Item third_party\mupdf` alone first.
  - `New-Item -ItemType Directory build\_deps`, then
    `Copy-Item -Recurse C:\Users\User\projects\litepdf\build\_deps\catch2-src build\_deps\catch2-src`.
  - Configure with
    `-G "Visual Studio 17 2022" -A x64 -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFETCHCONTENT_SOURCE_DIR_CATCH2=<worktree>\build\_deps\catch2-src`.
  - If a full build fails once with MSB8066 on `mupdf_ext`, re-run `--target mupdf_ext`, then
    the full build.
  - While the junction exists, commit with `git add <paths>`, never `git commit -a`.
- **Test names are ASCII**, prefixed by subsystem: `SelectionRange ...`, `PdfCanvas ...`.
  ctest's `-R` matches the name.
- **Behaviour must not change.** Every existing test passes, and its assertions keep their
  meaning; only field names change (spec §5.3). No CHANGELOG line in this PR (spec §6: it comes
  with PR 2).
- **The raw-point rule** (spec D1): `anchor.pt` and `extent.pt` hold pointer positions, never
  snapped ones. Snap only into copies.
- **`TextSelection.hpp` stays free of MuPDF and Win32.** `SelectionRange.hpp` may include
  `core/Document.hpp`.
- **All artifacts in English**: code, comments, commits.
- **New sources are listed explicitly**:
  - `src/core/SelectionRange.cpp` goes in `add_library(litepdf_core STATIC ...)`, `CMakeLists.txt:60`;
  - test files go in `target_sources(litepdf_unit_tests PRIVATE ...)`, `tests/CMakeLists.txt:24`.
- **Fixtures:**
  - `tests/fixtures/strip-1000.pdf`: page index i holds `Strip page <i+1> of 1000.`;
  - `tests/fixtures/selection.pdf`, by index:
    - 1: `LEFTRUN` and `RIGHTRUN` on one baseline;
    - 2: no text;
    - 3: `alpha beta gamma` / `delta epsilon`;
  - `tests/fixtures/rotation-marker.pdf`: page 1 is blank.

## Review Focus

1. **A drag over blank paper must commit nothing**, not an empty selection that enables Copy. The
   commit test changes from `text_utf8.empty()` to `join_text(...).empty()`; Task 3's
   "PdfCanvas a strip drag over a blank page commits no selection" pins it.
2. **Select All on a page with no text makes no selection**, as today (`full_range` false). Pinned
   by Task 3's "PdfCanvas strip select all on a text-less page makes no selection".
3. **Words/Lines press-time commit must produce the same word or line as before.** The builder's
   same-page case must equal today's direct `snap` → `highlight` → `copy`, in every mode. Pinned
   by Task 2's "SelectionRange same-page span equals the direct snap path" (core), and by Task 3's
   "PdfCanvas a strip double click commits the word under it" (canvas).
4. **A committed selection survives being copied and stored.** `DocumentView::set_selection` takes
   it by value, and a tab switch carries it. `std::map` copies deeply, and the updated
   `test_document_view` rows (Task 1) keep checking the stored span text.
5. **A page break must never double up or vanish in copied text.** That rests on MuPDF never ending
   a copy with a line break. Pinned by Task 2's premise test, so a MuPDF upgrade that changes it
   fails loudly.

---

## Task 1: `TextSelection` range shape, `join_text`, and every consumer

**Files:**
- Modify: `src/core/TextSelection.hpp` (whole struct, lines 32-47)
- Create: `src/core/SelectionRange.cpp` (only `join_text` in this task)
- Modify: `CMakeLists.txt:60` (add `src/core/SelectionRange.cpp`)
- Modify: `src/ui/PdfCanvas.hpp:571-572` (`paint_selection_quads` takes a span)
- Modify: `src/ui/PdfCanvas.cpp`:
  - `:755-762` (paint);
  - `:788-805` (`select_all`);
  - `:807-825` (copy);
  - `:873-893` (refresh, commit);
  - `:966-994` (`begin_selection`);
  - `:1024` and `:1029` (move);
  - `:2521-2525` (paged paint).
- Modify: `src/ui/PdfCanvasStrip.cpp:1019` (strip paint)
- Modify: `tests/unit/CanvasRig.hpp:137-145` (`live_anchor` and `live_extent` return `.pt`; add
  `live_anchor_page`, `live_extent_page`)
- Modify: `tests/unit/test_canvas_rotation.cpp:417-438`,
  `tests/unit/test_canvas_spread_wiring.cpp:1387-1393`,
  `tests/unit/test_document_view.cpp:418-449`
- Create: `tests/unit/test_selection_range.cpp`; register it in `tests/CMakeLists.txt:24`

**Interfaces:**
- Produces (in `litepdf::core`, `core/TextSelection.hpp`), exactly as spec §3.2:
  ```cpp
  struct SelEnd   { int page = -1; SelPoint pt{}; };
  struct PageSpan { std::vector<Quad> quads; std::string text_utf8; };
  struct TextSelection {
      SelEnd anchor{}; SelEnd extent{}; SelectMode mode = SelectMode::Chars;
      std::map<int, PageSpan> spans;
      int lo_page() const noexcept;                    // min(anchor.page, extent.page)
      int hi_page() const noexcept;                    // max(anchor.page, extent.page)
      const PageSpan* span(int page) const noexcept;   // nullptr when no entry
  };
  std::string join_text(const TextSelection& sel);     // defined in SelectionRange.cpp
  ```
  The three accessors are inline in the header. `join_text` walks `spans` in ascending key order.
  It puts `"\r\n"` between consecutive **non-empty** texts and adds nothing at either end
  (spec D6).
- Produces (`PdfCanvas`): `void paint_selection_quads(const litepdf::core::PageSpan& span, float ox, float oy, float pct);`
- Produces (`CanvasRig` Access): `int live_anchor_page(const PdfCanvas&)`,
  `int live_extent_page(const PdfCanvas&)`.

- [ ] **Step 1: Write the failing tests** in `tests/unit/test_selection_range.cpp`, tag
  `[core][selection][range]`:

```cpp
TEST_CASE("SelectionRange join_text of an empty store is empty", "[core][selection][range]") {
    TextSelection s;
    CHECK(join_text(s).empty());
}
TEST_CASE("SelectionRange join_text of one span is that span's text", "[core][selection][range]") {
    TextSelection s;
    s.spans[9].text_utf8 = "only\r\nline two";
    CHECK(join_text(s) == "only\r\nline two");
}
TEST_CASE("SelectionRange join_text joins non-empty spans with one CRLF", "[core][selection][range]") {
    TextSelection s;
    s.spans[4].text_utf8 = "four";
    s.spans[2].text_utf8 = "two";     // inserted out of order on purpose
    s.spans[3].text_utf8 = "three";
    CHECK(join_text(s) == "two\r\nthree\r\nfour");
}
TEST_CASE("SelectionRange join_text skips empty spans between and at the ends", "[core][selection][range]") {
    TextSelection s;
    s.spans[1].text_utf8 = "";
    s.spans[2].text_utf8 = "a";
    s.spans[3].text_utf8 = "";
    s.spans[4].text_utf8 = "b";
    s.spans[5].text_utf8 = "";
    CHECK(join_text(s) == "a\r\nb");
}
TEST_CASE("SelectionRange accessors order the ends and look spans up", "[core][selection][range]") {
    TextSelection s;
    s.anchor = {7, {1.0f, 2.0f}};
    s.extent = {3, {4.0f, 5.0f}};
    s.spans[5] = PageSpan{};
    CHECK(s.lo_page() == 3);
    CHECK(s.hi_page() == 7);
    CHECK(s.span(5) != nullptr);
    CHECK(s.span(4) == nullptr);
}
```

- [ ] **Step 2: Register the file and run it to see it fail.** Add
  `unit/test_selection_range.cpp   # #168` to `tests/CMakeLists.txt`. Build.
  Expected: compile errors: `SelEnd`, `PageSpan` and `join_text` are not declared.

- [ ] **Step 3: Replace the struct in `TextSelection.hpp`** with the Interfaces shape.
  - Keep the raw-point comment (spec §2) on `anchor`/`extent`.
  - Add `#include <map>`.
  - Create `SelectionRange.cpp` with `join_text` and add it to `CMakeLists.txt:60`.

- [ ] **Step 4: Update every consumer to the new shape, with the behaviour unchanged.**
  - Each selection is one page. Wherever today's code sets `sel.page = p`, set both
    `anchor.page` and `extent.page` to `p`.
  - Today's `anchor` and `extent` points become `.pt`.
  - Today's `quads` and `text_utf8` become `spans[p].quads` / `spans[p].text_utf8`.
  - The commit's emptiness check (`:887`) becomes `join_text(sel).empty()`.
  - Copy of a committed selection (`:821`) becomes `join_text(*sel)`.
  - Both paint sites become `if (const PageSpan* s = sel->span(page)) paint_selection_quads(*s, ...)`.
  - `refresh_live_selection` and `commit_live_selection` keep calling `drag_text` directly in this
    task; Task 3 moves them onto the builder.
  - In the tests, keep each assertion's meaning:
    - `sel->text_utf8` → `join_text(*sel)`;
    - `after->page == before.page` → `after->anchor.page == before.anchor.page`;
    - `before.quads` → `before.span(before.anchor.page)->quads`.
  - `test_canvas_spread_wiring.cpp:1387-1393` builds `anchor.page = extent.page = 1` and
    `spans[1].quads = {q}`.
  - Finish with the spec §3.6 grep, which must find no old-shape use:
    `rg -n "text_utf8|\.quads\b|->quads\b|sel->page|sel\.page|live\.page" src tests`.
    - Its hits must all be `PageSpan` members, `span(...)` results, or these four unrelated
      `quads`, which stay untouched:
      - `BenchStats::quads` at `src/cli/bench_selection.cpp:205`, `src/cli/main.cpp:174` and
        `tests/unit/test_cli_bench_selection.cpp:32`;
      - MuPDF's hit buffer at `src/core/Document.cpp:928`.

- [ ] **Step 5: Build and run everything.**
  - Run `build\tests\Release\litepdf_unit_tests.exe`. Expected: all pass, including the five new
    tests. The count is the previous count + 5.
  - Also build the two app targets, which the test binary does not cover. Use the same `cmake.exe`
    as the Global Constraints build line, with
    `--build build --target litepdf litepdf-cli --config Release`. Expected: both link.

- [ ] **Step 6: Commit**
```powershell
git add src/core/TextSelection.hpp src/core/SelectionRange.cpp CMakeLists.txt src/ui/PdfCanvas.hpp src/ui/PdfCanvas.cpp src/ui/PdfCanvasStrip.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_rotation.cpp tests/unit/test_canvas_spread_wiring.cpp tests/unit/test_document_view.cpp tests/unit/test_selection_range.cpp tests/CMakeLists.txt
git commit -m "refactor(core): TextSelection holds two page ends and per-page spans (#168)"
```

## Task 2: `span_ends` and `materialize_span`

**Files:**
- Create: `src/core/SelectionRange.hpp`
- Modify: `src/core/SelectionRange.cpp`
- Test: `tests/unit/test_selection_range.cpp` (append)

**Interfaces:**
- Consumes: Task 1's `TextSelection`, `SelEnd`, `PageSpan`, `join_text`.
- Produces (`litepdf::core`, `core/SelectionRange.hpp`), exactly as spec §3.3:
  ```cpp
  struct SpanEnds { SelPoint a, b; };
  bool span_ends(const TextSelection& sel, int page, const Document::TextPage& text,
                 SpanEnds& out) noexcept;
  PageSpan materialize_span(const Document::TextPage& text, SpanEnds e, SelectMode mode,
                            bool with_text);
  ```
  - `span_ends` follows spec D5:
    - same page → `(anchor.pt, extent.pt)`, with no `full_range` needed, so it returns true even
      on a page with no text;
    - forward (anchor page < extent page) → anchor page `(anchor.pt, last)`, extent page
      `(first, extent.pt)`, a page between them `(first, last)`;
    - backward → anchor page `(first, anchor.pt)`, extent page `(extent.pt, last)`, a page
      between them `(first, last)`.

    `first` and `last` come from `text.full_range`. It returns false when the case needs them
    and `full_range` fails. A `page` outside `[sel.lo_page(), sel.hi_page()]` returns false.
  - `materialize_span` calls `text.snap(e.a, e.b, mode)`, then `highlight(s.a, s.b)`, then, iff
    `with_text`, `copy(s.a, s.b)`. An empty handle gives an empty span: the `TextPage` methods
    already return empty on one.

- [ ] **Step 1: Write the failing tests** (append; same tag). Open the documents with the
  `open_fixture` pattern from `test_document_selection.cpp:30-38`. Take word centres from
  `page_hits` (`test_document_selection.cpp:55-64`'s `center_of_word`; copy that helper in).
  1. `"SelectionRange copy never ends in a line break"` (premise pin, spec D6).
     - `strip-1000.pdf` page 0: `copy(first, last)` from `full_range` equals
       `"Strip page 1 of 1000."` exactly.
     - `selection.pdf` page 0 (two columns, many lines): the full-range copy does not end with
       `"\r\n"` or `"\n"`.
     - `selection.pdf` page 3: `copy(first, centre("beta"))` does not end with `"\r\n"`.
     - Test 2 also checks that a `page` outside `[lo, hi]` returns false.
  2. `"SelectionRange span_ends covers same page forward backward and interior"`, on
     `strip-1000.pdf`. Build `sel` with:
     - same page: `anchor = {3, p}`, `extent = {3, q}` → `(p, q)`;
     - forward: `anchor = {3, p}`, `extent = {5, q}` → page 3 `(p, last3)`, page 4
       `(first4, last4)`, page 5 `(first5, q)`;
     - backward: `anchor = {5, q}`, `extent = {3, p}` → page 5 `(first5, q)`, page 3 `(p, last3)`.

     Compare points with `Catch::Approx`.
  3. `"SelectionRange span_ends on a text-less page needs full_range"` (`selection.pdf` page 2):
     - interior of a forward range from 1 to 3 → false;
     - same page with `anchor = extent = {2, {100, 100}}` → true.
  4. `"SelectionRange same-page span equals the direct snap path"` (Review Focus 3). On
     `selection.pdf` page 3, with anchor `centre("beta")` and extent `centre("epsilon")`, for each
     of Chars, Words and Lines: `materialize_span(text, ends, mode, true)` has `quads` and
     `text_utf8` equal to `highlight(snap(a, b, mode))` and `copy(snap(a, b, mode))`, computed
     directly on the same handle.
  5. `"SelectionRange words snap each end on its own page"` (`selection.pdf`).
     - Forward: `anchor = {1, centre("RIGHTRUN")}`, `extent = {3, centre("beta")}`, mode Words.
     - Build `spans` for pages 1..3 with `span_ends` + `materialize_span(..., true)`. Store an
       empty `PageSpan` when `span_ends` is false.
     - Expect: page 1 text `"RIGHTRUN"`, page 2 an empty span, page 3 text `"alpha beta"`, and
       `join_text == "RIGHTRUN\r\nalpha beta"`.
     - The same, swapped (backward), gives the same `join_text`.
  6. `"SelectionRange with_text false leaves the text empty"`: page 3, Chars, a non-empty range.
     `quads` is non-empty and `text_utf8` is empty.
  7. `"SelectionRange a three-page forward range joins the pages in order"` (`strip-1000.pdf`).
     - `anchor = {3, first3}`, `extent = {5, last5}`, Chars.
     - Build pages 3..5 as in test 5.
     - Expect `join_text == "Strip page 4 of 1000.\r\nStrip page 5 of 1000.\r\nStrip page 6 of 1000."`.

- [ ] **Step 2: Run and see them fail.** Build. Expected: compile errors, because
  `SelectionRange.hpp` does not exist.

- [ ] **Step 3: Implement** `SelectionRange.hpp` (the Interfaces block) and the two functions in
  `SelectionRange.cpp`. Pure functions, no state; `span_ends` is `noexcept`. `materialize_span`
  may throw `std::bad_alloc`, as `highlight` and `copy` do.

- [ ] **Step 4: Run** `build\tests\Release\litepdf_unit_tests.exe "[core][selection][range]"`,
  then the whole binary with no argument. Expected: all pass.
  - If test 1's exact string fails because of a trailing space or a different glyph run, stop and
    report it. It is the spec's D6 premise: do not adjust the expectation to match.
  - If test 5's page-1 text comes out as more than `RIGHTRUN`, that is MuPDF's R14 line-boundary
    snap (text-selection spec). Report it with the actual string rather than moving the point.

- [ ] **Step 5: Commit**
```powershell
git add src/core/SelectionRange.hpp src/core/SelectionRange.cpp tests/unit/test_selection_range.cpp
git commit -m "feat(core): span_ends and materialize_span build a page's part of a selection (#168)"
```

## Task 3: The canvas builds every selection through the builder

**Files:**
- Modify: `src/ui/PdfCanvas.cpp`:
  - `:788-805` (`select_all`, spec §3.5);
  - `:807-825` (Copy; it now calls `selection_copy_text`);
  - `:873-893` (`refresh_live_selection`, `commit_live_selection`).
- Modify: `src/ui/PdfCanvas.hpp`. Add a private
  `std::string selection_copy_text() const;` beside `copy_selection_to_clipboard` (`:381`).
- Modify: `tests/unit/CanvasRig.hpp` (Access). Add:
  - `static std::string selection_copy_text(const PdfCanvas& c)`, which calls
    `c.selection_copy_text()`;
  - `static void left_double(PdfCanvas& c, int x, int y)`, which calls
    `c.on_left_button_down(true, x, y)`. It is a press whose message is `WM_LBUTTONDBLCLK`.
- Create: `tests/unit/test_canvas_cross_page_selection.cpp`; register it in `tests/CMakeLists.txt`.
  PR 2 extends this file.

**Interfaces:**
- Consumes: Task 2's `span_ends` and `materialize_span`; Task 1's shape and `join_text`.
- Produces:
  - `PdfCanvas::selection_copy_text() const` returns the text Copy would put on the clipboard. With
    a live selection (`has_live_selection()`), it materialises the live selection's page with
    text into a copy of the live selection, then calls `join_text`. Otherwise it returns
    `join_text(*view->selection())`, or `""` when there is no selection.
  - `copy_selection_to_clipboard()` becomes: `text = selection_copy_text()`, then return if empty,
    then `set_clipboard_text(hwnd_, text)`.
  - This moves spec §3.4's `selection_copy_text`, assigned to PR 2 by spec §6, into PR 1, so the
    live-copy branch Task 3 reroutes can be tested without touching the user's real clipboard
    (`Clipboard.hpp`). The spec's §6 is amended in the same commit as this plan.
  - The other three functions keep their behaviour, now routed through the builder:
    - `select_all`: anchor `{p, first}`, extent `{p, last}`, Chars, one span with text (spec D13).
    - `refresh_live_selection`: the anchor page's span from `span_ends`, then
      `materialize_span(drag_text, ends, mode, false)`. When `span_ends` is false, an empty span.
    - `commit_live_selection`: the same with `with_text = true`. Then
      `join_text(sel).empty()` → `clear_selection()`, else `set_selection`.

- [ ] **Step 1: Write the canvas tests** (tag `[ui][canvas][selection]`). They use `CanvasRig.hpp`
  (`Rig`, `Access`), as `test_canvas_rotation.cpp` does.
  - The rig is not DPI aware, so a DIP is a pixel (`CanvasRig.hpp:6-7`).
  - At `set_zoom_pct(1.0f)`, one PDF point is one DIP. A point `(px, py)` on strip page p is
    therefore at client `(r.x + px, r.y + py)` with `r = Access::strip_page_rect(c, p)`.
  - Take word positions from a separate `Document` opened on the same fixture (`page_hits`, as
    `test_document_selection.cpp:55-64`'s `center_of_word` does).

  1. `"PdfCanvas strip select all selects the current page"` (Row 19's unit twin, spec §5.2):
     - `Rig rig(kWidth, kHeight, Layout::Single, "tests/fixtures/strip-1000.pdf"); rig.enter_strip();`
     - `REQUIRE(rig.canvas().can_select_all()); rig.canvas().select_all();`
     - The selection has `anchor.page == 0` and `extent.page == 0`, `spans.size() == 1`, and
       `join_text == "Strip page 1 of 1000."`.
  2. `"PdfCanvas strip select all on a text-less page makes no selection"` (Review Focus 2):
     - `Rig(..., Layout::Single, kMarker)`, then `enter_strip()` and
       `rig.canvas().strip_navigate(1)`.
     - `REQUIRE(rig.view().current_page() == 1)` and `REQUIRE(rig.canvas().can_select_all())`,
       so the test cannot pass through a refused `select_all`.
     - `select_all()`. Then `selection()` has no value.
  3. `"PdfCanvas a strip drag over a blank page commits no selection"` (Review Focus 1). Set up as
     `test_canvas_rotation.cpp:106-110` does: `set_zoom_pct(1.0f)`, `enter_strip()`,
     `strip_navigate(1)`, `land_strip(1)`.
     - Press 50 DIP in from page 1's left and top.
     - `REQUIRE(Access::gesture_live(rig.canvas()))`: the press must start a gesture, or the test
       is vacuous.
     - Move 100 px right, then release at the same point.
     - `selection()` has no value.
  4. `"PdfCanvas a strip double click commits the word under it"` (Review Focus 3, canvas side).
     - `kMarker` at zoom 1.0 in the strip, page 0 navigated and landed.
     - At the centre of `marker` in `Rotation marker text`, run Win32's real order: `left_down`,
       `left_up`, `left_double`, `left_up`. A second press while the first gesture is still live
       is refused (`PdfCanvas.cpp:903-910`), so the first `left_up` is required.
     - `REQUIRE(selection().has_value())`, then `join_text(*selection()) == "marker"`.
  5. `"PdfCanvas copy text during a live drag is the live range"` (the rerouted live-copy branch).
     - Same setup as test 4.
     - Press at the left edge of `Rotation`'s quad plus 1 pt, then move 3 pt past the right edge
       of `text`'s quad. The line ends there, and inside the last glyph the integer pixel can
       truncate past its midpoint. Do not release.
     - `REQUIRE(rig.canvas().has_live_selection())`.
     - `Access::selection_copy_text(c) == "Rotation marker text"`.
     - Release at the last move point. `Access::selection_copy_text(c)` still returns the same
       string, now from the committed selection.

- [ ] **Step 2: Run them before the refactor.** First extract `selection_copy_text` alone, with
  no builder yet, splitting today's `copy_selection_to_clipboard` (`PdfCanvas.cpp:807-825`) like
  this:
  - `selection_copy_text` gets the text computation, unchanged: the live branch (`snap` + `copy`
    on `drag_text`) and the committed branch. It returns `""` where the guard returned
    (`!impl_ || !impl_->view`).
  - `copy_selection_to_clipboard` keeps its guard, calls it, returns on an empty string, and calls
    `set_clipboard_text`.
  - Declare it after `private:` (`PdfCanvas.hpp:387`).

  Then run the five tests and the whole binary.
  - Expected: all pass. They characterise today's behaviour, and this task must not change it.
  - Record the count.
  - If test 4's word or test 5's range differ from the expectation, stop and report the actual
    strings. They are today's behaviour, and the test is wrong, not the code.

- [ ] **Step 3: Route `select_all`, `refresh_live_selection`, `commit_live_selection` and the
  live-copy branch of `selection_copy_text` through `span_ends` + `materialize_span`** as in
  Interfaces.
  - Remove the direct `drag_text.snap` / `highlight` / `copy` calls from those four sites.
  - `drag_text` itself stays: PR 2 replaces it with the handle cache.

- [ ] **Step 4: Run everything.**
  - `build\tests\Release\litepdf_unit_tests.exe`. Expected: all pass, with the same count as
    Step 2.
  - Build the app targets with the same `cmake.exe` as the Global Constraints build line, with
    `--build build --target litepdf litepdf-cli --config Release`. Expected: both link.

- [ ] **Step 5: Commit** before any mutant, so restoring a mutant cannot discard this task's
  refactor:
```powershell
git add src/ui/PdfCanvas.cpp src/ui/PdfCanvas.hpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp tests/CMakeLists.txt
git commit -m "refactor(ui): selections are built through span_ends and materialize_span (#168)"
```

- [ ] **Step 6: Non-vacuity check** (per `mutation-test-hygiene`). Every file is committed, so
  `git checkout -- <file>` restores the committed refactor.
  - **Mutant A.** Make `span_ends`'s same-page case return `(anchor.pt, anchor.pt)`.
    - Run `"[canvas]"`, then `"[core][selection]"`, as two separate invocations. Catch2 ANDs
      filters given in one invocation, and the rotation row's tags are `[canvas][rotation]`, with
      no `[ui]`.
    - Expected: at least the rotation drag-select row (`test_canvas_rotation.cpp:407`) and tests
      1 and 5 above fail. Test 4 passes under this mutant: a double click has `extent == anchor`.
  - **Mutant D.** In `materialize_span`, snap with `SelectMode::Chars` whatever `mode` is. Run
    `"[canvas]"`. Expected: test 4 fails, because a stationary Chars range selects nothing. This
    is test 4's control.
  - **Mutant B.** In `commit_live_selection`, store the selection even when `join_text` is empty.
    Run `"[canvas]"`. Expected: test 3 fails.
  - **Mutant C.** In `selection_copy_text`, ignore the live selection and always return the
    committed one. Run `"[canvas]"`. Expected: test 5 fails.
  - **After each mutant.**
    - Check `git diff -- <file>` (path-limited: while the MuPDF junction exists, a whole-tree
      `git diff` can die on the junctioned submodule). It must show only the mutant.
    - Restore with `git checkout -- <file>`.
    - Rebuild, and confirm all pass again.
  - Report each mutant's result. Nothing to commit.
