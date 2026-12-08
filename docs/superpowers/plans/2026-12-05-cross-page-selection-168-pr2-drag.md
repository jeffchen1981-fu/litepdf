# Cross-page selection (#168) PR 2 — the cross-page drag — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** In the continuous strip, one left-button drag selects text from a point on one page to a
point on another; the pages between are selected whole, and Copy copies them in page order.

**Architecture:**
1. The live drag's one text handle (`Impl::drag_text`) becomes a gesture-scoped `DragText`: a
   handle cache of at most three pages (anchor, extent, previous extent), a never-trimmed
   failed-pages set, and the last pointer position (spec D8, §3.4).
2. A strip move maps the pointer to the nearest visible page (D9) at the layout's zoom (D10), then
   updates the range: pages leaving lose their span, pages entering get one, the old extent becomes
   a full interior span (§3.4 move steps 1-4).
3. Every `strip_after_change` re-maps the extent from the last pointer position and marks the
   gesture moved when it changed (D11). Home and End are ignored mid-drag (D15), in the same task,
   because D11 is what would make End extend.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, MuPDF 1.28.7, Win32/Direct2D,
Python 3 (fixture generator).

**Spec:** `docs/superpowers/specs/2026-12-01-cross-page-selection-168-design.md` (gated). This
plan is spec §6 item 2: D7-D11, D15, §3.4 move steps 1-4, `has_live_selection()` on the cache,
the sync text-build counter, the damaged fixture's text variant, §5.2 minus the auto-scroll rows
(PR 3) and the Select All row (PR 1), and the CHANGELOG line. D12 (auto-scroll, the Impl clock,
the timer) is **not** in this PR.

**Base:** PR #253's head, `2419cd7` (`claude/issue-168-9b7641`), still open when this plan was
written. Spec §6 asks for each plan after the previous PR merges; this one was written early, so
every line number below is at `2419cd7`. **Before Task 1:** if #253 has merged or moved, rebase
this branch on the new head and re-check each cited line with `git grep -n`; the code is what the
plan describes, the numbers are only pointers.

## Global Constraints

- **Build Release only.** Tests link MuPDF's `/MT` static libs; a Debug build fails with
  LNK2038. Build:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  Run from PowerShell, from the worktree root.
- **Run the tests serially, from PowerShell, at the worktree root:**
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>"`, or with no argument for all of them.
  Never use `ctest -j`: MruList and ViewPrefs share a registry key.
- **Worktree build setup** (once, before Task 1, if `build/` is missing):
  - `third_party\mupdf` is empty here. Run `Remove-Item third_party\mupdf` alone, then
    `cmd /c mklink /J third_party\mupdf C:\Users\User\projects\litepdf\third_party\mupdf`.
  - `New-Item -ItemType Directory build\_deps`, then
    `Copy-Item -Recurse C:\Users\User\projects\litepdf\build\_deps\catch2-src build\_deps\catch2-src`.
  - Configure with
    `-G "Visual Studio 17 2022" -A x64 -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFETCHCONTENT_SOURCE_DIR_CATCH2=<worktree>\build\_deps\catch2-src`.
  - If a full build fails once with MSB8066 on `mupdf_ext`, re-run `--target mupdf_ext`, then
    the full build.
  - While the junction exists, commit with `git add <paths>`, never `git commit -a`, and run
    `git diff` path-limited (`git diff -- <file>`): a whole-tree diff can die on the junction.
- **Test names are ASCII**, prefixed by subsystem: `PdfCanvas ...`, `StripViewport ...`,
  `GestureState ...`, `SelectionRange ...`, `DocumentView ...`. ctest's `-R` matches the name.
- **The raw-point rule** (spec D1): `anchor.pt` and `extent.pt` hold pointer positions, never
  snapped ones. Snap only into copies (`materialize_span` already does).
- **No new source files.** Everything goes into existing `.cpp`/`.hpp` files, so no CMake list
  changes. The one new file is the fixture `tests/fixtures/damaged-pages-text.pdf`.
- **No timer, no clock, no auto-scroll** in this PR (spec D12 is PR 3). A drag past the canvas
  edge selects to the edge of what is on screen (D9) and does not scroll.
- **The paint path stays MuPDF-free** (text-selection §3.3): paint reads `PageSpan`s only.
- **All artifacts in English**: code, comments, commits, the CHANGELOG.
- **Fixtures:**
  - `tests/fixtures/strip-1000.pdf`: page index i holds `Strip page <i+1> of 1000.`, Helvetica 12,
    baseline 72 pt from the top, from x = 72 pt. Letter portrait (612 x 792 pt), except every
    index i with `i % 10 == 9`, which is landscape (792 x 612). Every row's named pages are
    portrait (indices 0-8); only Task 5 row 8's wheel run passes index 9.
  - `tests/fixtures/rotation-marker.pdf` (`kMarker`): page 0 `Rotation marker text`; page 1 blank;
    page 2 the word `ZENITH` near the top-right corner; A4 pages.
  - `tests/fixtures/damaged-pages.pdf` (`kDamaged`): pages 2, 3, 5 and 6 cannot be looked up;
    good pages are solid colour.
  - New `tests/fixtures/damaged-pages-text.pdf` (Task 3): the same pages, each good page also
    carrying one line of text.

## Plan rulings (decisions the spec leaves open)

- **PR-R1, D9's candidates are the visible pages.** Spec D9 says "nearest page among all pages",
  and also "the extent never lands on a page off screen". The two disagree in one case: the
  clamped pointer sits exactly on a page boundary at the viewport edge. Example: the viewport top
  is at page p's anchor (`top(p) - 8`), which is page p-1's bottom; a pointer above the canvas
  clamps there, and "all pages, tie to the earlier" picks p-1, which is off screen. The plan picks
  among `visible()` pages only, which keeps the second promise and bounds the search to what is
  on screen. Spec D9 is amended to say so in the same commit as this ruling (plan gate, all three
  Codex runs). The user accepted the amendment on 2026-12-07. Pinned by Task 1's viewport row and
  Task 2's "above the canvas" row.
- **PR-R2, `kExtentMoveTolPt` is a Euclidean distance**: "more than 1 pt away" means
  `dx² + dy² > 1`. Exactly 1 pt is not a move.
- **PR-R3, the paint lookup is observed through a recorded list.** No overlay-count accessor
  exists for the selection, so `Impl::painted_selection_pages` records, per paint, the pages whose
  span was painted with at least one quad (the #135 `painted_hits` pattern). Test observability
  only; nothing reads it in production.
- **PR-R4, a stale gesture is made in tests by a silent capture loss**: the rig swaps the canvas's
  window procedure for one that drops `WM_CAPTURECHANGED`, calls `ReleaseCapture()`, and restores
  the procedure. The gesture is then live without the capture, as after a capture `SetCapture` did
  not take (`PdfCanvas.cpp:878-889`).
- **PR-R5, the text variant is a second file** from the same generator. Existing tests pin
  `damaged-pages.pdf`'s pages and colours, so it must regenerate byte-identical.

## Review Focus

1. **A drag that flips across the anchor in one move** (forward to backward, or back). Every page
   of the old side must lose its span, and the anchor's span must switch from `(anchor, last)` to
   `(first, anchor)`; a leftover interior span would paste a page the reader never selected.
   Pinned by Task 2's "a drag that flips across the anchor keeps only the new side".
2. **A drag that comes back onto the anchor page.** The range is one page again: exactly one span,
   bracketed `(anchor, extent)` as in PR 1. Pinned by Task 2's "a drag back onto the anchor page
   is a one-page selection again".
3. **A text-less anchor page inside a cross-page range** (PR 1 gate ruling). Its span is empty
   (`span_ends` false), the drag still selects the other pages, and the commit keeps them. Pinned
   by Task 1's core row and Task 2's canvas row.
4. **The anchor handle is the #98 slot's share, and the strip's current page moves on mid-drag.**
   A strip scroll changes the current page, which empties the slot (`DocumentView.cpp:318-320`).
   The cache's share must keep the anchor's text alive to the commit. Pinned by Task 2's "a drag
   keeps its anchor text after the current page moves on".
5. **The failed-pages set dies with the gesture.** A page that failed in one drag is tried again
   in the next (a transient failure must not stick for the tab's life). Pinned by Task 3's "a new
   drag tries a page that failed in the last one again".

Also carried from the PR 1 gate: **Copy of a multi-page live selection** materialises only the
two end pages, from the cache, and builds nothing (spec R1's cost). Pinned by Task 2's stale-copy
row, which asserts zero builds.

---

## Task 1: Pure pieces — nearest visible page, extent tolerance, `mark_moved`

**Files:**
- Modify: `src/ui/detail/StripViewport.hpp` (add `extent_page_at` after `page_at`, `:218-230`)
- Modify: `src/ui/detail/SelectionDrag.hpp` (`GestureState`, `:126-235`; a free function and a
  constant after the class)
- Test: `tests/unit/test_strip_viewport.cpp`, `tests/unit/test_selection_drag.cpp`,
  `tests/unit/test_selection_range.cpp` (append to each)

**Interfaces:**
- Produces (`litepdf::ui`, `StripViewport`):
  ```cpp
  // spec D9 + PR-R1: viewport-relative y, clamped to [0, viewport_h()], mapped to the
  // nearest page of visible() by vertical distance (0 inside [top, bottom]); on a tie,
  // the earlier page. Nullopt with no layout or nothing visible.
  std::optional<int> extent_page_at(double y) const;
  ```
- Produces (`litepdf::ui`, `SelectionDrag.hpp`):
  ```cpp
  // GestureState: sets moved_ iff a Selecting gesture is live (spec D11).
  void mark_moved() noexcept;
  inline constexpr float kExtentMoveTolPt = 1.0f;   // spec D11
  // Another page, or the same page with the point more than kExtentMoveTolPt away (PR-R2).
  bool extent_moved(const core::SelEnd& before, const core::SelEnd& after) noexcept;
  ```

- [ ] **Step 1: Write the failing tests.**
  - `test_strip_viewport.cpp`, layout B (`sizes_b()`: ten 100 x 100 pages, tops `8 + 108k`),
    `make(sizes_b(), 200, 250)`:
    ```cpp
    TEST_CASE("StripViewport: extent_page_at maps to the nearest visible page") {
        auto v = make(sizes_b(), 200, 250);              // visible: pages 0..2
        CHECK(v.extent_page_at(50)  == 0);               // inside page 0
        CHECK(v.extent_page_at(110) == 0);               // gap: 2 below 0, 6 above 1
        CHECK(v.extent_page_at(114) == 1);               // gap: 6 below 0, 2 above 1
        CHECK(v.extent_page_at(112) == 0);               // gap midpoint: the earlier page
        CHECK(v.extent_page_at(-30) == 0);               // above the canvas: clamped to 0
        CHECK(v.extent_page_at(400) == 2);               // below: clamped to 250, never page 3
        REQUIRE(v.scroll_to(108));                       // the top is page 1's anchor
        CHECK(v.extent_page_at(-5) == 1);                // PR-R1: not page 0, off screen
    }
    TEST_CASE("StripViewport: extent_page_at has nothing without a layout") {
        StripViewport v;
        v.set_viewport(200, 250);
        CHECK_FALSE(v.extent_page_at(50).has_value());
    }
    ```
  - `test_selection_drag.cpp`:
    - `"GestureState mark_moved makes a still selection press a drag"`: `begin_select(Chars, 10, 10)`,
      `mark_moved()`, `CHECK(moved())`, `CHECK(release(Left) == ReleaseAction::CommitSelection)`.
    - `"GestureState mark_moved does nothing outside a selection"`: idle `mark_moved()`, then
      `CHECK_FALSE(moved())` at once (`begin_select` resets the flag, so a later check could not
      fail); and `begin_pan(Middle, 0, 0)`, `mark_moved()`, `CHECK_FALSE(moved())`.
    - `"GestureState extent_moved uses a 1 pt distance"`, with `SelEnd{3, {10, 10}}` as `before`:
      another page at the same point → true; `{3, {10.9f, 10}}` → false; `{3, {11.1f, 10}}` →
      true; `{3, {10.8f, 10.8f}}` (1.13 pt) → true; `{3, {10.7f, 10.7f}}` (0.99 pt) → false;
      `{3, {11, 10}}` (exactly 1 pt) → false.
  - `test_selection_range.cpp` (PR 1 gate ruling, Review Focus 3),
    `"SelectionRange a text-less anchor page has no part of a cross-page range"`:
    - `selection.pdf`; forward `anchor = {kBlank, {100, 100}}`, `extent = {kWords, centre("beta")}`.
    - `span_ends(sel, kBlank, blank, e)` is false. `span_ends(sel, kWords, words, e)` is true,
      with `e.a` = `full_range_of(words).first` and `e.b` = the extent point (`check_point`).
    - `build_spans(doc, sel, true)`: `sel.spans.at(kBlank)` has no quads and no text;
      `join_text(sel) == sel.spans.at(kWords).text_utf8`, and that text is non-empty.
    - The backward mirror (`anchor = {kBlank, ...}`, `extent = {kWideGap, centre("RIGHTRUN")}`):
      `span_ends` on `kBlank` is false, and `join_text` equals the `kWideGap` span's text.

- [ ] **Step 2: Build and see them fail.** Expected: compile errors for `extent_page_at`,
  `mark_moved` and `extent_moved`. The `SelectionRange` row compiles and passes at once: it pins
  PR 1's builder, which already behaves so. Record that, and leave it.

- [ ] **Step 3: Implement** the three pieces.   `extent_page_at` walks `visible()` and uses
  `layout_.top(p)` and `layout_.top(p) + layout_.height(p)` in document coordinates
  (`scroll_y_ + clamped y`); `StripLayout::bottom` is private.
  `extent_moved` compares squared distance with `kExtentMoveTolPt * kExtentMoveTolPt`.

- [ ] **Step 4: Run** the whole binary (`test_strip_viewport.cpp`'s rows carry no tags). Expected:
  all pass; the count is the previous count + 6.

- [ ] **Step 5: Commit**
```powershell
git add src/ui/detail/StripViewport.hpp src/ui/detail/SelectionDrag.hpp tests/unit/test_strip_viewport.cpp tests/unit/test_selection_drag.cpp tests/unit/test_selection_range.cpp
git commit -m "feat(ui): nearest visible page, extent tolerance and mark_moved for the cross-page drag (#168)"
```

## Task 2: The handle cache and the cross-page move

**Files:**
- Modify: `src/core/DocumentView.hpp:329-333`, `src/core/DocumentView.cpp:699-711` (the sync
  build counter)
- Modify: `src/ui/PdfCanvasImpl.hpp:173-182` (`drag_text` → `DragText drag`)
- Modify: `src/ui/PdfCanvas.hpp` (private declarations beside `:585-623`)
- Modify: `src/ui/PdfCanvas.cpp`:
  - `:46-55` (`anchor_page_span` → `page_span`, any page);
  - `:800-817` (`select_all`: calls `page_span(sel, page, text, true)`);
  - `:819-847` (`selection_copy_text`, `has_live_selection`);
  - `:849-865` (`page_point_at` → a DIP overload with the layout zoom, D10);
  - `:867-876` (`cancel_gesture`), `:891-910` (refresh, commit);
  - `:945-966`, `:981-1008` (press, `begin_selection`);
  - `:1010-1046` (`on_mouse_move`), `:1075-1076` (`on_left_button_up`'s reset).
- Modify: `tests/unit/CanvasRig.hpp` (Access, `:86-161`; a free helper in `canvas_rig`)
- Test: `tests/unit/test_document_view.cpp`, `tests/unit/test_canvas_cross_page_selection.cpp`

**Interfaces:**
- Consumes: Task 1's `StripViewport::extent_page_at`; PR 1's `span_ends`, `materialize_span`,
  `join_text`, `TextSelection::{lo_page, hi_page, span}`.
- Produces (`DocumentView`):
  `[[nodiscard]] std::size_t sync_text_builds() const noexcept;` — `text_for` calls that reached
  `Document::text_page` (a build, successful or not), counted immediately before the call. A share
  of the slot does not count. UI thread only, test observability.
- Produces (`PdfCanvasImpl.hpp`, replacing `drag_text`; the comment on escrow safety moves with
  it):
  ```cpp
  struct DragText {
      // spec D8: anchor, extent and previous extent; at most three handles.
      std::map<int, litepdf::core::Document::TextPage> handles;
      // spec D8: every page whose build failed in this gesture; never trimmed (Task 3).
      std::set<int> failed;
      int prev_extent = -1;
      // spec §3.4 last_pointer_px: the last press or move the drag received, client px.
      int last_x_px = 0;
      int last_y_px = 0;
  };
  DragText drag;
  ```
  `cancel_gesture` and `on_left_button_up` reset it with `impl_->drag = DragText{};`.
  Execution finding (PR gate): `prev_extent` was dropped. The trim's local `old_e` is the
  previous extent by construction (the update returns early on an unchanged extent page), so the
  field was written and never read; spec §3.4's gesture state never listed it.
- Produces (`PdfCanvas`, private):
  - `litepdf::core::SelPoint page_point_at_dip(float x_dip, float y_dip, const Placement& page) const;`
    `page_point_at(int, int, const Placement&)` converts and calls it. The zoom: in the strip with
    a layout, `strip_view.layout().zoom_pct()` (D10); otherwise `shown_page_pct(current)` as today.
    `shown_page_pct` itself does not change (its other strip callers keep the view zoom).
  - in the anonymous namespace, replacing `anchor_page_span`:
    `litepdf::core::PageSpan page_span(const litepdf::core::TextSelection& sel, int page, const litepdf::core::Document::TextPage& text, bool with_text);`
    — `span_ends(sel, page, ...)`, then `materialize_span`; an empty span when `span_ends` refuses.
  - `litepdf::core::Document::TextPage acquire_text(int page);` — a share of the cached handle, or
    `view->text_for(page)`. Task 3 adds the failed set to it.
  - `const litepdf::core::Document::TextPage& drag_handle(int page) const noexcept;` — the cached
    handle, or a function-local static empty one.
  - `void extend_live_selection(int page, litepdf::core::SelPoint pt);` — spec §3.4 move step 2.
  - `void strip_extend_to(int x_px, int y_px);` — strip move steps 1-4 from a client position.
  - `litepdf::core::TextSelection live_with_end_text() const;` — a copy of the live selection with
    its anchor and extent pages materialised with text from the cache.
  - `refresh_live_selection()` becomes step 3: the anchor and extent pages re-materialised without
    text (one page when they are the same).
  - `commit_live_selection()`: `live_with_end_text()`, then `join_text` empty → `clear_selection()`,
    else `set_selection`.
  - `selection_copy_text()`'s live branch: `join_text(live_with_end_text())`.
  - `has_live_selection()`: `live_selection` is set and `drag_handle(anchor.page).valid()`.
- Produces (rig, `CanvasRigAccess`):
  - `static const litepdf::core::TextSelection& live_selection(const PdfCanvas&)` (REQUIREs one);
  - `static std::size_t drag_cache_size(const PdfCanvas&)`;
  - in `canvas_rig`: `inline void lose_capture_silently(PdfCanvas& c)` (PR-R4). It REQUIREs
    `GetCapture() == c.hwnd()` before and `GetCapture() != c.hwnd()` and `gesture_live(c)` after.

The range update is the one algorithm the tests do not pin line by line, so here it is.
`old_e` is the extent page before the move, `a` the anchor page:

```cpp
void PdfCanvas::extend_live_selection(int page, litepdf::core::SelPoint pt) {
    auto& sel = *impl_->live_selection;
    auto& d   = impl_->drag;
    const int a = sel.anchor.page, old_e = sel.extent.page;
    sel.extent.pt = pt;                                // RAW (D1)
    if (page == old_e) return;
    const int old_lo = sel.lo_page(), old_hi = sel.hi_page();
    sel.extent.page = page;
    const int lo = sel.lo_page(), hi = sel.hi_page();
    // Pages that left [lo, hi] lose their entry.
    for (int p = old_lo; p <= old_hi; ++p) if (p < lo || p > hi) sel.spans.erase(p);
    // Trim to anchor, extent and previous extent (D8) BEFORE acquiring, so the cache never
    // holds a fourth handle, even for a moment.
    d.prev_extent = old_e;
    for (auto it = d.handles.begin(); it != d.handles.end();) {
        const int k = it->first;
        it = (k == a || k == page || k == old_e) ? std::next(it) : d.handles.erase(it);
    }
    // The new extent keeps a handle: cached, or built now (a shrink rebuilds a dropped one, R8).
    if (d.handles.find(page) == d.handles.end()) {
        if (auto t = acquire_text(page); t.valid()) d.handles.emplace(page, std::move(t));
    }
    // The old extent, now interior: a full span with text from its handle.
    if (old_e > lo && old_e < hi) sel.spans[old_e] = page_span(sel, old_e, drag_handle(old_e), true);
    // Pages entering as interior: built, materialised with text, the handle dropped at once.
    for (int p = lo + 1; p < hi; ++p) {
        if (p >= old_lo && p <= old_hi) continue;      // already in range
        const auto t = acquire_text(p);
        sel.spans[p] = page_span(sel, p, t, true);
    }
}
```

`strip_extend_to(x, y)`: return unless `strip_active()` and a live selection; `y_dip` from
`client_px_to_dip`; `page = strip_view.extent_page_at(y_dip)`, return on nullopt; clamp `y_dip`
to `[0, viewport_h()]`; `pt = page_point_at_dip(x_dip, y_clamped, strip_drawn_rect(*page))`;
`extend_live_selection(*page, pt)`; `refresh_live_selection()`; invalidate.

`on_mouse_move` (Selecting): after `gesture.move`, store `drag.last_x_px/last_y_px`; in the strip
call `strip_extend_to(x, y)` and return; the paged branch is unchanged (it maps `extent.pt` on the
anchor page and calls `refresh_live_selection()`). `begin_selection` stores the press position the
same way, puts its handle in `drag.handles[page]`, and calls `refresh_live_selection()` for
**every** mode, so the anchor page has its span from the press (spec §3.4 Press: a text-less
anchor page "starts the gesture with an empty span"). A Chars press's span is the degenerate
`(pt, pt)` range: no quads, nothing painted, as today.

- [ ] **Step 1: Write the failing tests.**
  - `test_document_view.cpp`, `"DocumentView sync_text_builds counts builds, not shares"`
    (`[core][view]`), on `strip-1000.pdf` with the current page 0: `text_for(5)` twice → +2;
    `text_for(0)` → +1 (it fills the slot); `text_for(0)` again → +0 (a share).
  - `test_canvas_cross_page_selection.cpp`. Update the file's header comment: PR 2's rows drag
    across pages. Change the helper `on_strip_page` to scale by the layout zoom,
    `r.x + px * zoom`, `zoom = Access::strip_layout(c).zoom_pct()` (PR 1's rows run at zoom 1.0,
    so they are unchanged). Add these helpers:
    - `void strip1000_at(Rig&, float zoom, int page)`: `set_zoom_pct(zoom)`, `enter_strip()`,
      `strip_navigate(page)`. At zoom 0.4 a page is 316.8 DIP and the gap 8, so after
      `strip_navigate(p)` pages p, p+1 and p+2 are on screen (p+2 from y ≈ 658), lines included.
    - `Px line_start(Rig&, int page)`: 4 pt left of `Strip`'s hit quad, at its mid-line.
    - `Px line_end(Rig&, int page)`: 2 DIP inside the page's right edge, at the same mid-line.
    - `std::vector<int> span_pages(const TextSelection&)`: the keys of `spans`.
    - `void require_usual_wheel()`: reads `SPI_GETWHEELSCROLLLINES` and `SKIP`s the row unless it
      is 1-20 or `WHEEL_PAGESCROLL`. Every row that sends `Access::wheel` calls it first: at 0 the
      wheel does nothing, and near 21 lines a still pointer can land in a gap.

    Rows, tag `[ui][canvas][selection]`, all on `kStrip1000` at zoom 0.4 with `strip1000_at(rig,
    0.4f, 3)` unless stated. `T(n)` is `"Strip page n of 1000."`; page index 3 holds `T(4)`:
    1. `"PdfCanvas a strip drag selects across three pages"` — press `line_start(3)`, move to
       `line_end(5)`. Live: `span_pages == {3, 4, 5}`, the span of 4 has text `T(5)`, the ends
       have quads. Release there. `join_text(*selection()) == T(4) + "\r\n" + T(5) + "\r\n" + T(6)`
       and `Access::selection_copy_text` equals it.
    2. `"PdfCanvas a backward strip drag selects the same three pages"` — press `line_end(5)`,
       move to `line_start(3)`, release. Same text as row 1; `anchor.page == 5`, `extent.page == 3`.
    3. `"PdfCanvas a strip drag that shrinks drops the far page"` — press `line_start(3)`, one
       move to `line_end(5)`, record `sync_text_builds()`, move to `line_end(4)`: `span_pages ==
       {3, 4}` and the counter grew by exactly 1 (page 4 entered as interior, so its handle was
       dropped). Release: `join_text == T(4) + "\r\n" + T(5)`.
    4. `"PdfCanvas a strip drag back over one page boundary builds nothing"` (D8, A → B → C → B) —
       press `line_start(3)`, move to `line_end(4)`, then `line_end(5)`, record the counter, move
       back to `line_end(4)`: the counter is unchanged and `span_pages == {3, 4}`.
    5. `"PdfCanvas a strip drag holds at most three text handles"` — `strip1000_at(rig, 0.25f, 3)`
       (0.25 is `set_zoom_pct`'s floor, `ZoomMath.hpp:23`; pages 3-6 are whole on screen and page
       7 shows its top 18 DIP); press mid-page on 3, then move mid-page onto 4, 5 and 6, then to
       y = `kHeight - 5` (page 7). After every move `drag_cache_size <= 3`; after the last, `== 3`
       and `live_extent_page == 7`.
    6. `"PdfCanvas a strip drag maps a gap to the nearer page"` — press `line_start(3)`. Page 3's
       bottom `b` and page 4's top `t` from `strip_page_rect`. Move to y = `floor(b) + 2`:
       `live_extent_page == 3` and `live_extent.y == Approx(792)` (clamped to the page). Move to
       y = `ceil(t) - 2`: `live_extent_page == 4`, `live_extent.y == Approx(0)`.
    7. `"PdfCanvas a strip drag below the canvas stops at the screen's last page"` — press
       `line_start(3)`, move to y = `kHeight + 200`: `live_extent_page == 5` (the page under the
       viewport's bottom edge, never 6), and `live_extent.y` equals the mapping of y = viewport
       height through page 5's drawn rect, within 0.5 pt. Page 6 has no span.
    8. `"PdfCanvas a strip drag above the canvas stops at the screen's first page"` (PR-R1) —
       `strip1000_at(rig, 0.4f, 3)` puts the viewport top at page 3's anchor; press
       `line_start(4)`, move to y = -50: `live_extent_page == 3`, `live_extent.y == Approx(0)`,
       and page 2 has no span. Then `strip1000_at` on page 0 in a fresh rig, press on page 1,
       move to y = -50: `live_extent_page == 0`.
    9. `"PdfCanvas a strip press maps through the layout zoom"` (D10) — zoom 0.4; then
       `rig.view().set_zoom_pct(0.8f)` with no relayout; `REQUIRE(layout zoom == Approx(0.4))`.
       Press at `line_start(3)`: `live_anchor.x == Approx((x - d.x) / 0.4).margin(0.05)`, with
       `d = Access::strip_drawn_rect(c, 3)`; likewise y.
    10. `"PdfCanvas a words drag across a page break snaps each end on its own page"` — at the
        centre of `page` on page 3: `left_down`, `left_up`, `left_double` (Words), then move to the
        centre of `of` on page 4, release: `join_text == "page 4 of 1000.\r\nStrip page 5 of"`.
        If the first end's text differs only in its trailing word (R14's line-boundary snap),
        stop and report the actual string.
    11. `"PdfCanvas a drag that flips across the anchor keeps only the new side"` (Review
        Focus 1) — press `line_end(4)`, move to `line_end(5)`, then to `line_start(3)` in one
        move: `span_pages == {3, 4}`. Release: `join_text == T(4) + "\r\n" + T(5)`.
    12. `"PdfCanvas a drag back onto the anchor page is a one-page selection again"` (Review
        Focus 2) — press at `line_start(3)`, move to `line_end(5)`, then to `line_end(3)`:
        `span_pages == {3}`. Release: `join_text == T(4)`.
    13. `"PdfCanvas a drag from a text-less page selects the next page's text"` (Review Focus 3) —
        `kMarker` at zoom 0.4, `strip_navigate(1)`; press 20 DIP inside page 1's top-left corner
        (blank page): `REQUIRE(gesture_live)`, `live_selection(c).spans.count(1) == 1`, and
        that span has no quads (the press made it; before Task 2 the press makes no entry). Move to page 2,
        2 DIP inside its right edge, 10 pt below `ZENITH`'s quad. Release:
        `join_text == "ZENITH"`, and `spans.at(1)` is empty.
    14. `"PdfCanvas a drag keeps its anchor text after the current page moves on"` (Review
        Focus 4) — zoom 0.4 on page 3; `REQUIRE(rig.view().current_page() == 3)`; press
        `line_start(3)` (its handle is the #98 slot's share); `Access::wheel(c, -120)` until
        `current_page() > 3` (at most 60 notches: at one line a notch is 16 DIP and a page 324.8;
        REQUIRE it got there); move to
        `line_end(rig.view().current_page())`; release. `join_text` starts with `T(4) + "\r\n"`.
    15. `"PdfCanvas copy during a stale cross-page drag is the live range and builds nothing"` —
        press `line_start(3)`, move to `line_end(5)`, `lose_capture_silently(c)`, record the
        counter: `Access::selection_copy_text(c) == T(4) + "\r\n" + T(5) + "\r\n" + T(6)` and the
        counter is unchanged (R1: Copy materialises the two ends from the cache). Then a move
        cancels the stale gesture: `CHECK_FALSE(gesture_live)` after `mouse_move`.

- [ ] **Step 2: Build and run** `"[ui][canvas][selection]"` and the `DocumentView` row. Expected:
  compile errors for `sync_text_builds`, `live_selection`, `drag_cache_size`. Add the three as
  stubs (`return 0;`, the live selection, `0`), build, run. Expected: every canvas row fails except
  row 12 (the extent stays on the anchor page; row 9 FAILS because today's press maps at the view
  zoom, 0.8); row 12 passes,
  because it pins the one-page end state that the new code must return to. The `DocumentView`
  row fails. Record the result.

- [ ] **Step 3: Implement** the Interfaces block: the counter, `DragText`, the private functions,
  and the press, move, release and cancel changes. `page_span` (renamed `anchor_page_span`, now
  given the page) keeps its contract: an empty span when `span_ends` refuses.

- [ ] **Step 4: Run** `"[ui][canvas][selection]"`, then `"[canvas]"`, then the whole binary, as
  separate invocations. Expected: all pass. Then build `litepdf` and `litepdf-cli` with the same
  `cmake.exe`: `--build build --target litepdf litepdf-cli --config Release`. Expected: both link.

- [ ] **Step 5: Commit**
```powershell
git add src/core/DocumentView.hpp src/core/DocumentView.cpp src/ui/PdfCanvasImpl.hpp src/ui/PdfCanvas.hpp src/ui/PdfCanvas.cpp tests/unit/CanvasRig.hpp tests/unit/test_document_view.cpp tests/unit/test_canvas_cross_page_selection.cpp
git commit -m "feat(ui): a strip selection drag crosses pages through a three-handle cache (#168)"
```

## Task 3: The failed-pages set and the damaged fixture's text variant

**Files:**
- Modify: `scripts/generate-damaged-pages-fixture.py`
- Create: `tests/fixtures/damaged-pages-text.pdf` (generated)
- Modify: `src/ui/PdfCanvas.cpp` (`acquire_text`)
- Modify: `tests/unit/CanvasRig.hpp` (`kDamagedText` beside `kDamaged`)
- Test: `tests/unit/test_canvas_cross_page_selection.cpp`

**Interfaces:**
- Consumes: Task 2's `DragText::failed`, `acquire_text`, `sync_text_builds`, the helpers.
- Produces: `acquire_text(page)` returns `{}` without building when `page` is in `drag.failed`;
  a build that returns an invalid handle inserts `page` into `drag.failed`. The set is cleared only
  with the whole `DragText` (end of gesture).
- Produces (generator): `build(with_text: bool) -> bytes`; `main()` writes both
  `damaged-pages.pdf` (`with_text=False`, unchanged bytes) and `damaged-pages-text.pdf`. With text,
  each good page's content stream also draws, after its fill, one line in black Helvetica 12 at
  x = 40, 60 pt below the top: `Damaged fixture page <index + 1>.` (about 131 pt wide, so it fits
  page 4's 300 pt); its resources gain
  `/Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >>`. Update the docstring.
- Produces (rig): `inline constexpr const char* kDamagedText = "tests/fixtures/damaged-pages-text.pdf";`
  with a one-line comment: pages 0, 1, 4, 7 readable with text; 2, 3, 5, 6 fail.

- [ ] **Step 1: Generate the fixture.** Change the generator, run
  `python scripts/generate-damaged-pages-fixture.py`, then `git status --short tests/fixtures`:
  `damaged-pages.pdf` must not appear (byte-identical, PR-R5); `damaged-pages-text.pdf` is new.

- [ ] **Step 2: Write the failing tests** (same tag). Helper `void damaged_strip(Rig&)`:
  `kDamagedText`, `set_zoom_pct(0.25f)` (the floor), `enter_strip()`;
  `REQUIRE(rig.canvas().layout() == LayoutKind::Strip)` — if the strip refuses this document,
  stop and report — and `REQUIRE(current_page() == 0)`. Unreadable pages stand in at page 0's
  size (`PageSizeFill.hpp:49`), so the tops are 8, 164.75, 272.75, 429.5, 586.25 and 794.25 DIP
  for pages 0-5: pages 0-4 are whole on screen. REQUIRE page 4's rect ends above `kHeight`. Positions: `corner_tl(p)` = 1 DIP inside page p's top-left; `corner_br(p)` =
  1 DIP inside its bottom-right. `D(n)` is `"Damaged fixture page n."`.
  1. `"PdfCanvas a strip drag onto a page that cannot be read goes on"` — press `corner_tl(1)`,
     record the counter `c0`. Move to the middle of page 2, then four more moves inside page 2:
     the counter is `c0 + 1`, `gesture_live`, the live span of 2 is empty. Move to `corner_br(4)`,
     release: `join_text == D(2) + "\r\n" + D(5)`; `spans` has entries 2 and 3, both empty.
  2. `"PdfCanvas a strip drag across unreadable pages joins their neighbours"` — press
     `corner_tl(1)`, one move to `corner_br(4)`: counter `c0 + 3` (pages 2, 3 and 4). Move about
     inside page 4 three times: still `c0 + 3`. Move back into page 1 (pages 2 and 3 leave the
     range), then to `corner_br(4)` again (they re-enter as interior; page 4 is still cached as
     the previous extent): still `c0 + 3`. Release: `join_text == D(2) + "\r\n" + D(5)`.
  3. `"PdfCanvas a strip drag does not retry a failed page it comes back to"` — press
     `corner_tl(1)`, move to page 2 (fails), then `corner_br(4)`, then `corner_tl(0)` (the range
     flips past the anchor: pages 2-4 leave it), record the counter, move back to the middle of
     page 2: the counter is unchanged and `gesture_live`.
  4. `"PdfCanvas a strip press on a page that cannot be read starts nothing"` (R10) — press the
     middle of page 2: `CHECK_FALSE(gesture_live)`.
  5. `"PdfCanvas a new drag tries a page that failed in the last one again"` (Review Focus 5) —
     drag `corner_tl(1)` → middle of 2 → release; press `corner_tl(1)` again (page 1 is not the
     current page, so this press builds it); record the counter; move to the middle of 2: the
     counter grew by 1.
  6. Added at execution (Task 2 review: Review Focus 1's "or back" was unpinned), on
     `kStrip1000`: `"PdfCanvas a drag that flips back across the anchor drops the old side's
     interior page"` — `strip1000_at(rig, 0.25f, 3)`; press `line_end(5)`, move to
     `line_start(3)` (`span_pages == {3, 4, 5}`), then in one move to `line_end(6)`:
     `span_pages == {5, 6}`. Release: `join_text == T(7)` (the anchor at page 5's line end gives
     page 5 nothing going forward). Control: an erase loop that clears only `p > hi` fails it.

- [ ] **Step 3: Run them.** Expected: rows 2 and 3 fail on the counter (a page re-entering the
  range is built again). Rows 1, 4 and 5 pass: a move within one page never rebuilds (the range
  update returns early when the extent page is unchanged), R10 is PR 1's press rule, and a new
  gesture starts with an empty set today. Row 5's control is the mutant in Task 5's sweep that
  keeps `drag.failed` across gestures.

- [ ] **Step 4: Implement** the failed set in `acquire_text`.

- [ ] **Step 5: Run** `"[ui][canvas][selection]"`, then the whole binary. Expected: all pass.

- [ ] **Step 6: Commit**
```powershell
git add scripts/generate-damaged-pages-fixture.py tests/fixtures/damaged-pages-text.pdf src/ui/PdfCanvas.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp
git commit -m "feat(ui): a page that fails to build is not retried within a selection drag (#168)"
```

## Task 4: Paint by span across pages, and a strip selection carried to the paged layouts (D14)

**Files:**
- Modify: `src/ui/PdfCanvasImpl.hpp` (`std::vector<int> painted_selection_pages;` beside
  `painted_hits`)
- Modify: `src/ui/PdfCanvasStrip.cpp:942` (clear at the start of `strip_paint`) and `:1019-1021`
  (record)
- Modify: `src/ui/PdfCanvas.cpp:2336` (clear at the start of `on_paint`) and `:2539-2541` (record)
- Modify: `tests/unit/CanvasRig.hpp` (Access)
- Test: `tests/unit/test_canvas_cross_page_selection.cpp`

**Interfaces:**
- Consumes: Task 2's cross-page drag.
- Produces (PR-R3): `painted_selection_pages` — cleared at the start of every paint, appended with
  `page` wherever a paint site calls `paint_selection_quads` on a span with at least one quad.
- Produces (rig): `static std::vector<int> paint_selection_pages(PdfCanvas& c)` — sends `WM_PAINT`
  (as `painted_pixel` does), then returns the list.

- [ ] **Step 1: Write the tests** (same tag), on `kStrip1000` at zoom 0.4 from page 3:
  1. `"PdfCanvas a strip selection paints each visible page's part"` — drag `line_start(3)` →
     `line_end(5)`, release: `paint_selection_pages == {3, 4, 5}`. `strip_navigate(5)`: the
     viewport top is now page 4's bottom, so pages 3 and 4 are off screen and the list is `{5}`.
  2. `"PdfCanvas a strip selection carried to single page paints the shown page"` (D14, R7) —
     the same drag, released; `strip_navigate(4)`; then MainWindow's single-page toggle as the
     rig does for spread at `test_canvas_spread_wiring.cpp:1550-1552`:
     `set_continuous(false)`, `switch_layout(LayoutKind::PagedSingle, true)`, `rig.kick(4)`,
     `rig.land_left()`. `REQUIRE(current_page() == 4)`: `paint_selection_pages == {4}`, and
     `selection_copy_text` is all three pages' text.
  3. `"PdfCanvas a strip selection carried to the spread paints nothing"` (D14, R7) — the same,
     then `set_dual_page(true)`, `switch_layout(LayoutKind::PagedSpread, true)`, kick and land
     both: `paint_selection_pages` is empty; `selection_copy_text` is still all three pages.

- [ ] **Step 2: Build and run.** Expected: compile error for `paint_selection_pages`. Add the
  member and the accessor, not the recording; rows 1 and 2 fail, row 3 passes (nothing records).

- [ ] **Step 3: Implement** the recording at both paint sites.

- [ ] **Step 4: Run** `"[ui][canvas][selection]"`, then the whole binary. Expected: all pass.

- [ ] **Step 5: Commit**
```powershell
git add src/ui/PdfCanvasImpl.hpp src/ui/PdfCanvasStrip.cpp src/ui/PdfCanvas.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp
git commit -m "test(ui): a cross-page selection paints each shown page's part (#168)"
```

- [ ] **Step 6: Control** (per `mutation-test-hygiene`). These rows characterise PR 1's
  paint-by-lookup across pages, so their control is a mutant: change the strip paint site's
  `sel->span(page)` to `sel->span(sel->anchor.page)`. Row 1 must fail. Check
  `git diff -- src/ui/PdfCanvasStrip.cpp` shows only the mutant, restore with
  `git checkout -- src/ui/PdfCanvasStrip.cpp`, rebuild, all pass.

## Task 5: Re-map after every strip change (D11), Home and End ignored mid-drag (D15), CHANGELOG

**Files:**
- Modify: `src/ui/PdfCanvas.hpp` (private `void strip_remap_live_selection();` beside
  `strip_after_change`, `:676`)
- Modify: `src/ui/PdfCanvasStrip.cpp:561-588` (`strip_after_change` calls it last) and
  `:695-712` (`strip_on_key`'s guard)
- Modify: `tests/unit/CanvasRig.hpp` (`static bool gesture_moved(const PdfCanvas&)`)
- Modify: `CHANGELOG.md` (`## [Unreleased]`, a new `### Added` above `### Fixed`)
- Test: `tests/unit/test_canvas_cross_page_selection.cpp`

**Interfaces:**
- Consumes: Task 1's `extent_moved`, `GestureState::mark_moved`; Task 2's `strip_extend_to`,
  `DragText::last_x_px/last_y_px`.
- Produces:
  ```cpp
  void PdfCanvas::strip_remap_live_selection() {
      // spec D11: only a live drag that holds the capture; a stale one is left to
      // cancel_stale_gesture.
      if (impl_->gesture.gesture() != Gesture::Selecting || !impl_->live_selection
          || !hwnd_ || GetCapture() != hwnd_) return;
      const litepdf::core::SelEnd before = impl_->live_selection->extent;
      strip_extend_to(impl_->drag.last_x_px, impl_->drag.last_y_px);
      if (extent_moved(before, impl_->live_selection->extent)) impl_->gesture.mark_moved();
  }
  ```
  `strip_after_change` calls it as its last statement, after `refresh_cursor()`.
- Produces (D15): `strip_on_key` returns 0 at once, before `strip_view.key` and
  `strip_after_change`, for `VK_HOME` and `VK_END` when
  `impl_->gesture.gesture() == Gesture::Selecting && GetCapture() == hwnd_`.
- Produces (CHANGELOG), under `## [Unreleased]`:
  ```markdown
  ### Added

  - In continuous scroll, a text selection can now run across pages: drag from a
    point on one page onto another, and the pages between are selected whole.
    Edit > Copy copies the pages' text in page order, one line break between
    pages. Scrolling with the wheel or the keyboard while dragging carries the
    selection along. While a selection is being dragged, Home and End do nothing
    (#168).
  ```

- [ ] **Step 1: Write the failing tests** (same tag; `kStrip1000` at zoom 0.4 from page 3 unless
  stated):
  1. `"PdfCanvas a wheel mid-drag extends the selection without a move"` (D11/F1) — press
     `line_start(3)`, move to page 4's bottom minus 4 DIP (`live_extent_page == 4`). Record
     `strip_scroll_y`; `Access::wheel(c, -120)`; `REQUIRE` the scroll grew. The pointer now lies in
     some page `q` (find it from `strip_page_rect` over the layout's pages; `REQUIRE` it is inside
     one): `live_extent_page == q`, `q >= 5`, `live_extent == strip_page_point_at(c, q, x, y)`
     within 0.05 pt, and the live selection has a span for every page in `[3, q]`.
  2. `"PdfCanvas press wheel and release with no motion commits the pages scrolled across"` —
     press 4 DIP above page 4's bottom, at the page's horizontal middle, and nothing else; three
     wheel notches down (`Access::wheel(c, -120)` three times: at least 48 DIP even with a
     one-line wheel setting, so the pointer ends past page 5's line); release at the same pixel.
     `selection()` has a value, `anchor.page == 4`, `extent.page >= 5`, and `join_text` is not
     empty.
  3. `"PdfCanvas a zoom mid-drag re-maps the extent through the new layout"` — press
     `line_start(3)`, move to `line_end(4)`. `rig.view().set_zoom_pct(0.5f)`;
     `Access::resubmit(c)` (a `CanvasRigAccess` seam over the private
     `resubmit_current_page()`, the Ctrl+wheel path D11 names; its strip branch relayouts and
     ends in `strip_after_change`). With `q` the page now under the pointer (as in row 1):
     `live_extent_page == q` and `live_extent == strip_page_point_at(c, q, x, y)` within 0.05 pt.
     Release at the same pixel: `selection()` has a value.
  4. `"PdfCanvas an input that moves nothing leaves a still press a click"` — `strip1000_at(rig,
     0.4f, 0)`, `REQUIRE(strip_scroll_y == 0)`; press `line_start(0)`; `Access::wheel(c, 120)` (up,
     at the top); `live_extent` equals the press point exactly, `CHECK_FALSE(gesture_moved)`;
     release at the same pixel: `CHECK_FALSE(selection().has_value())`.
  5. `"PdfCanvas a rotated page's landing bitmap does not make a still press a drag"` (D11
     tolerance) — `kMarker` at zoom 1.0, `enter_strip`, `rig.rotate(false)` (270°), and page 0
     NOT landed yet, so it is drawn through its layout rect: `REQUIRE_FALSE(strip_slot_fresh(0))`
     and the drawn rect equals the layout rect. (A turn alone does not stale a landed bitmap: the
     view turns it with a D2D transform, #53. Measured at execution; the first draft landed page 0
     before the turn and the extent never moved.) Press as `test_canvas_rotation.cpp:551-555`
     does (`x0 = r.x + 200`, `y0 = r.y + 596 - 100`). `rig.land_strip(0)` (drawn rect: layout →
     natural, 0.72 DIP).
     `Access::key(c, VK_LEFT)` (the page fits: a no-move `strip_after_change`). The extent moved
     by more than 0.3 pt and at most 1 pt from the press point (non-vacuous), and
     `CHECK_FALSE(gesture_moved)`. Release at the same pixel: no selection.
  6. `"PdfCanvas End and Home do nothing during a strip selection drag"` (D15) — press
     `line_start(3)`, move to `line_end(4)`; record `strip_scroll_y`, `current_page`,
     `live_extent_page`. `Access::key(c, VK_END)`: all three unchanged. The same for `VK_HOME`.
     Release, then `VK_END`: `strip_scroll_y` grew and `current_page() == 999`.
  7. `"PdfCanvas End scrolls during a stale selection drag"` (D15, capture condition) — press,
     move, `lose_capture_silently(c)`; `VK_END`: `strip_scroll_y` grew, and the live extent page
     and point are unchanged (the re-map's capture clause; added at the task review).
  8. `"PdfCanvas fifty wheel notches mid-drag add a viewport of pages at a time"` (D15, R1) —
     press `line_start(3)`, move to `line_end(4)`; 50 × `Access::wheel(c, -120)`. After each, the
     extent page grew by at most `ceil(viewport_h / (316.8 + 8)) + 1` (= 4) over the previous one;
     at the end, the gesture is live and `extent.page >= 6`.

- [ ] **Step 2: Run them.** Expected: rows 1, 2, 3 and 6 fail (no re-map; End scrolls and a later
  re-map would extend), rows 4 and 7 pass, row 5 fails on its own non-vacuity check (with no
  re-map nothing moves the extent, so `d > 0.3` cannot hold), row 8 fails (the extent never
  moves). Record which. Row 4 and 7's controls, and row 5's `gesture_moved` half, are the
  mutants in Step 6.

- [ ] **Step 3: Implement** `strip_remap_live_selection`, its call, and the D15 guard. Add the
  CHANGELOG entry.

- [ ] **Step 4: Run everything.** `"[ui][canvas][selection]"`, `"[canvas]"`, then the whole
  binary, separately. Expected: all pass. Build `litepdf` and `litepdf-cli`: both link. Run the
  spec §3.6 grep on the tree:
  `rg -n "drag_text" src tests` — expected: no hits.

- [ ] **Step 5: Commit** before any mutant:
```powershell
git add src/ui/PdfCanvas.hpp src/ui/PdfCanvasStrip.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp CHANGELOG.md
git commit -m "feat(ui): the cross-page drag follows a scroll or zoom, and ignores Home and End (#168)"
```

- [ ] **Step 6: Mutation sweep** (per `mutation-test-hygiene`; spec §5.5's PR 2 share plus this
  plan's own). One mutant at a time; run `"[ui][canvas][selection]"`; for a mutant whose table
  row names a Task 1 row, also run the whole binary (the `StripViewport` rows carry no tags, and
  the tolerance and `mark_moved` rows sit outside the canvas tag); after each: `git diff -- <file>` shows only the mutant, restore with
  `git checkout -- <file>`, rebuild, all pass.
  | Mutant | File | Must fail |
  |---|---|---|
  | drop the `strip_remap_live_selection()` call | `PdfCanvasStrip.cpp` | Task 5 rows 1, 2, 3, 8 |
  | drop `mark_moved()` in the re-map | `PdfCanvasStrip.cpp` | Task 5 row 2 |
  | call `mark_moved()` unconditionally | `PdfCanvasStrip.cpp` | Task 5 rows 4 and 5 |
  | `kExtentMoveTolPt = 0.0f` | `SelectionDrag.hpp` | Task 5 row 5 (and Task 1's tolerance row) |
  | drop D15's guard | `PdfCanvasStrip.cpp` | Task 5 row 6 |
  | D15's guard without `GetCapture() == hwnd_` | `PdfCanvasStrip.cpp` | Task 5 row 7 |
  | trim the cache to anchor and extent only | `PdfCanvas.cpp` | Task 2 row 4 |
  | never insert into `drag.failed` | `PdfCanvas.cpp` | Task 3 rows 2 and 3 |
  | swap the backward bracket in `span_ends` | `SelectionRange.cpp` | Task 2 row 2 |
  | `extent_page_at` over all pages (tie → earlier) | `StripViewport.hpp` | Task 1 viewport row, Task 2 row 8 |
  | `page_point_at_dip` with the view zoom in the strip | `PdfCanvas.cpp` | Task 2 row 9 |
  | `selection_copy_text`'s live branch reads the committed selection | `PdfCanvas.cpp` | Task 2 row 15 |
  | keep `drag.failed` across gestures (save it before the reset in `on_left_button_up`, put it back after) | `PdfCanvas.cpp` | Task 3 row 5 |
  Report each mutant's result. Nothing to commit.
