# Two-column strip (#167) PR 2 — geometry, scheduling, current page and fit, rig only — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make a two-column strip correct in everything but text: the horizontal model, the two
page sets (`visible()` and `on_screen()`), scheduling over sets, the L1 entry cap, the current
page and its pin, navigation and search that pan to their page, the half-slot fit and paint. It is
reachable only from the canvas test rig; the app still builds one-column strips.

**Architecture:**
1. Pure two-column geometry goes in a new header, `src/ui/detail/StripColumns.hpp`: the row's
   content width `W`, the spine, a page's x, the two-column current page and End page.
   `StripLayout` gains `column_of(page)`.
2. `StripViewport` gains a column count. Every one-column path stays today's code. Two columns
   branch inside the same methods (`page_rect`, `pan_x_eff`, `pan_x_by`, `can_pan`,
   `visible_by_area`, `recompute_current`, `navigate`, `key(Home/End)`, `relayout`,
   `set_viewport`, `scroll_hit_into_view`). It also gains `on_screen()`, `bring_page_on_screen_x()`
   and `schedule_sets()`, which hands the scheduler its V, P, retain, order and travel for either
   column count.
3. The canvas stores `strip_columns`, passes it to the layout, fits a two-column strip to the half
   slot, pans a carried page on screen, and fills `ScheduleInput` from `schedule_sets()`.
   `PageCache` and `DocumentView` gain `set_l1_capacity`; `l1_capacity_for` gives 10 for
   `{Strip, 2}` and 5 otherwise.

**Tech Stack:** C++17 (`cxx_std_17`), MSVC (VS 2022 BuildTools), CMake, Catch2, Win32 + Direct2D
(canvas rig only).

**Spec:** `docs/superpowers/specs/2026-12-12-two-column-strip-167-design.md`. This plan is §7
PR 2: §4.3, §4.4, §4.5 "Behaviour (PR 2)" and "L1 entry cap", §4.6, §4.7, §4.9, the
`switch_layout` signature of §4.1, §4.12 (rotation needs nothing new beyond §4.9's turned edges),
§5.2 and the PR 2 mutants of §5.6. Not in this PR: the text slot, selection and `two_column()`
(§4.10, §4.11, PR 3), and the mode, menu, preference and strip → strip carry (§4.1, §4.8, PR 4).
The two Light-review commits `bb42171` and `c6361b5` change §4.10 and its tests (PR 3), and
also add two PR 2 tests to §5.2 (End by vertical overlap; a resize that ends the pin) and their
two §5.6 mutants. Task 4 carries both.

**Base and branch.** Written against PR 1's head `c6361b5` (code at `5873e06`), whose PR #264 is
not merged yet. Execution starts after #264 merges: branch `claude/issue-167-pr2` off
`origin/main`, then re-check every `file:line` below with `git grep` (#264 changing before it
merges, or any other commit landing on `main` first, can move them). The spec says each PR's plan follows
the previous merge; this plan was written early at the user's request.

## Global Constraints

- **Build Release only.** From PowerShell at the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  (never the bare `cmake`, a MinGW one). If `third_party\mupdf` is empty, junction it per memory
  `reference_litepdf_build_test_commands`, and commit with `git add <paths>` while it exists.
- **Every "Run" means build first, then run**, and read the build's exit code and ` error ` lines.
  A PASS from a stale exe proves nothing; a "does not compile" result is read from the build log.
- **Tests run serially from PowerShell:** `build\tests\Release\litepdf_unit_tests.exe "<filter>"`.
  A comma inside a test name must be escaped as `\,` in the filter. Never `ctest -j`.
- **One column is unchanged.** Every existing test keeps its expected values. New test cases
  may be added to existing test files (Tasks 1, 3, 5 do); the only edits allowed inside existing
  test cases are the `switch_layout` call sites gaining a `1` (Task 6). Anything
  else failing in an existing test is a behaviour change and a stop. A changed signature keeps
  its old form callable where existing tests call it (Task 5's three-argument
  `scroll_hit_into_view`, Task 2's two-argument `build`).
- **One-column code paths are today's code, not a re-derivation.** Each new two-column behaviour
  sits behind `columns_ == 2` (viewport) or `impl_->strip_columns == 2` (canvas).
- **Constants:** gap and gutter `G = kStripGapDip` (8 DIP); `kStripFitTolDip` (1e-3);
  `kStripTieDip` (1e-6); hit margin `kStripHitMarginDip` (24 DIP); L1 caps 10 for `{Strip, 2}`,
  5 otherwise; the byte budget stays `kDefaultL1BudgetBytes` (1 GiB).
- **Test names are ASCII, prefixed** (`StripColumns: …`, `StripSchedule: …`,
  `PageCache L1 …`, `PdfCanvas two-column: …`). Tags: `[ui][strip]`, `[core][cache][l1]`,
  `[core][view][strip]`, `[ui][canvas]`.
- **Comments and identifiers in English**; cite the spec by section (`spec §4.7`).
- **Mutants** follow `mutation-test-hygiene`: apply with the Edit tool, rebuild, run the named
  test, see it FAIL, restore with the Edit tool, rebuild, see it PASS.

## Review Focus

1. **A row much wider than the viewport, read from the right column.** A reader panned to a right
   page at 400 % must see the status bar, Home/End and the scheduler agree on that page, not on
   the off-screen left one. Pinned in Task 4 ("current page follows the pan") and Task 3
   ("V is the on-screen set").
2. **A window resize or zoom while a page is pinned.** The pinned page stays on screen, or the pin
   ends; it never stays pinned to an invisible page. Task 4.
3. **Search landing on the off-screen column.** The hit ends horizontally on screen, rotated too.
   Task 5.
4. **A cover row or an odd tail beside an empty right column.** The cover keeps the spine where the
   pair rows put it and paint leaves the right column empty. Task 2 ("a cover row does not move
   the spine") and Task 6 ("paint").
5. **A tab that shrinks its L1 cap with pages still cached.** Eviction from the LRU tail, never a
   crash or a cache above the cap. Task 1.

---

### Task 1: L1 entry cap

**Files:**
- Modify: `src/core/PageCache.hpp` (declaration beside `l1_contains`), `src/core/PageCache.cpp`
- Modify: `src/core/DocumentView.hpp:395` area, `src/core/DocumentView.cpp` (beside `l1_capacity()`)
- Modify: `src/ui/detail/EffectiveLayout.hpp` (below `LayoutKind`, line 13)
- Test: `tests/unit/test_page_cache_l1.cpp`, `tests/unit/test_document_view_l1_limits.cpp`,
  `tests/unit/test_effective_layout.cpp`

**Interfaces:**
- Produces: `void PageCache::set_l1_capacity(std::size_t n);`
  `void DocumentView::set_l1_capacity(std::size_t n);`
  `struct EffectiveLayout { LayoutKind kind; int columns; };`
  `inline constexpr std::size_t kTwoColumnL1Capacity = 10;`
  `inline constexpr std::size_t kOneColumnL1Capacity = 5;`
  `std::size_t l1_capacity_for(const EffectiveLayout& e) noexcept;`
  `effective_layout` keeps returning `LayoutKind` until PR 4.

- [ ] **Step 1: Write the failing tests**

In `test_page_cache_l1.cpp`, with the file's existing pixmap helper and `l1_size()`:
- `PageCache L1 set_l1_capacity shrinks from the LRU tail (#167)`: capacity 5; put pages 0..4 in
  order; `get_pixmap(0, …)` (promotes 0); `set_l1_capacity(2)` → `l1_size() == 2`,
  `l1_contains(0)` and `l1_contains(4)` true, 1, 2 and 3 false.
- `PageCache L1 set_l1_capacity grows (#167)`: capacity 2; `set_l1_capacity(4)`; put 4 pages →
  `l1_size() == 4`.
- `PageCache L1 set_l1_capacity zero caches nothing (#167)`: put 2 pages; `set_l1_capacity(0)` →
  `l1_size() == 0`; one more put → `l1_size() == 0`.

In `test_document_view_l1_limits.cpp`: `DocumentView: set_l1_capacity changes the reported cap`
(defaults view; `set_l1_capacity(10)` → `l1_capacity() == 10`; `set_l1_capacity(5)` → 5).

In `test_effective_layout.cpp`: `l1_capacity_for: ten for a two-column strip, five otherwise` —
`{Strip, 2}` → 10; `{Strip, 1}`, `{PagedSpread, 1}`, `{PagedSingle, 1}` → 5.

- [ ] **Step 2: Build; expect a compile failure** (`set_l1_capacity`, `l1_capacity_for` unknown).

- [ ] **Step 3: Implement**

`PageCache::set_l1_capacity`: under `mtx`, store `n` in `l1_capacity`, then `evict_oldest_l1()`
while `l1_map.size() > n`. The #159 pin and the byte budget are untouched. Update the class
comment (#49 paragraph) to say the count cap can change. `DocumentView::set_l1_capacity`: stores
`n` in `impl_->l1_capacity` (what `l1_capacity()` reports and the scheduler reads) and forwards to
the cache. `l1_capacity_for` returns `kTwoColumnL1Capacity` for `kind == Strip && columns == 2`,
else `kOneColumnL1Capacity` (spec §4.5, D5). `EffectiveLayout.hpp` stays free of Win32 and
MuPDF (its header comment): it does not include `core/DocumentView.hpp`. The tie to
`DocumentView::kDefaultL1Capacity` is a `static_assert(kOneColumnL1Capacity ==
DocumentView::kDefaultL1Capacity)` in `test_document_view_l1_limits.cpp`, which already
includes `DocumentView.hpp`.

- [ ] **Step 4: Run** `"[cache]"`, `"[core][view][strip]"`, `"l1_capacity_for*"`: PASS.

- [ ] **Step 5: Commit**
`feat(core): settable L1 entry cap and l1_capacity_for (#167)`.

---

### Task 2: Two-column horizontal model and `on_screen()`

**Files:**
- Create: `src/ui/detail/StripColumns.hpp`
- Modify: `src/ui/detail/StripLayout.hpp` (add `column_of`), `src/ui/detail/StripViewport.hpp`
- Create: `tests/unit/test_strip_columns.cpp`; Modify: `tests/CMakeLists.txt` (add it after
  `unit/test_strip_layout_rows.cpp`, located by text)

**Interfaces:**
- Produces (`StripLayout`): `int column_of(int page) const;` 0 = left, 1 = right; always 0 in one
  column; 0 for the cover and an odd tail.
- Produces (`StripColumns.hpp`, namespace `litepdf::ui`):
  - `double two_column_content_width(const StripLayout& l, StripRange v);` →
    `W = 2·(G/2 + max width over the pages of v)` (max over none is 0, so `W = G`).
  - `double two_column_spine_x(double content_w, double pan_x_eff, double vp_w);` →
    `vp_w / 2` when `content_w <= vp_w + kStripFitTolDip`, else `pan_x_eff + content_w / 2`.
  - `double two_column_page_x(int column, double page_w, double spine_x);` → left
    `spine_x − G/2 − page_w`, right `spine_x + G/2`.
  - `StripPageRect` moves here from `StripViewport.hpp` unchanged (that header includes this one).
- Produces (`StripViewport`):
  - `void build(std::vector<StripPageSize> sizes, double zoom_pct, int columns = 1);` stores
    `columns_` (1 unless 2); `reset()` sets it to 1; `relayout` rebuilds with it.
    `int columns() const noexcept;`
  - private `double content_width() const;` — one column `layout_.widest(visible())` (today's),
    two columns `two_column_content_width(layout_, visible())`. `pan_x_by`, `pan_x_eff` and
    `can_pan` read it instead of `widest(visible())`; `effective_pan_x` and `apply_pan_x_delta`
    are reused unchanged with it.
  - `page_rect`: two columns → `x = two_column_page_x(layout_.column_of(page), w,
    two_column_spine_x(content_width(), pan_x_eff(), vp_w_))`; y, w, h as today.
  - `std::vector<int> on_screen() const;` — one column: the pages of `visible()`. Two columns: the
    pages of `visible()` whose `page_rect` satisfies `x < vp_w && x + w > 0 && y < vp_h && y + h > 0`,
    ascending.

- [ ] **Step 1: Write the failing tests** (`test_strip_columns.cpp`; sizes in pt at zoom 1, so pt
  = DIP; `set_viewport` before `build`)

- `StripColumns: the spine is centred while the row fits` — cover 300×400, pages 1, 2 300×400,
  viewport 1000×2000: `pan_x_eff() == 0`, `page_rect(1).x == 196`, `page_rect(2).x == 504`,
  `page_rect(0).x == 196`, `can_pan()` false.
- `StripColumns: the pan runs from vp_w - W to 0` — pages 0..2 600×400, viewport 1000×400:
  `pan_x_by(-1e9)` → `pan_x_eff() == -208`, `page_rect(2).x + 600 == 1000`; `pan_x_by(1e9)` →
  `pan_x_eff() == 0`, `page_rect(1).x == 0`.
- `StripColumns: Fit Width makes W the viewport width` — cover and pages 1, 2 496×300,
  viewport 1000×2000 (the strip shorter than the viewport): `can_pan()` false,
  `page_rect(1).x == 0`, `page_rect(2).x + 496 == 1000`.
- `StripColumns: a wider neighbouring row widens W` — cover 500 pt wide, row 1 pages 1000 pt
  wide, all 300 pt tall, zoom `0.992` (the cover at `(1000 - 8) / 2`), viewport 1000×300. At
  scroll 0 row 1 starts at 8 + 297.6 + 8 = 313.6, outside `visible()`: `pan_x_by(-1e9)` gives
  `pan_x_eff() == Approx(0)` (W fits). Then `scroll_to(100)` (row 1 now in `visible()`):
  `pan_x_by(-1e9)` gives `pan_x_eff() == Approx(1000 - 2 * (4 + 992))` (spec §4.3: the fit is of
  the current row only). `can_pan()` is not asserted (the strip is taller than the viewport,
  so it is true for a vertical reason).
- `StripColumns: a cover row does not move the spine` — cover 300×2000, pages 1, 2 300×400,
  viewport 1000×1000, scroll 0 (only the cover in `visible()`): `page_rect(0).x == 500 - 4 - 300`
  (against the spine; a centred cover would be at 350).
- `StripColumns: an odd tail sits in the left column` — cover and pages 1, 2, 3 all 300×400,
  viewport 1000×2000: `column_of(3) == 0`, `page_rect(3).x == 196` (against the spine, like the
  cover), and `column_of(1) == 0`, `column_of(2) == 1`.
- `StripColumns: on_screen drops a column panned off and a short page scrolled past` —
  (a) pages 600×400, viewport 500×400, `scroll_to(top(1))`: pan 0 → `on_screen() == {1}`;
  `pan_x_by(-1e9)` → `{2}`, while `visible()` is `{1, 2}` both times. (b) row 1 = (300×1600,
  300×400), viewport 1000×300, `scroll_to(top(1) + 500)` → `on_screen() == {1}`.
- `StripColumns: one column on_screen is visible even panned off` — one column, page 0 5000×100,
  page 1 1100×100, viewport 1000×500, desired pan 0: `page_rect(1).x >= 1000` and
  `on_screen() == {0, 1}`.
- `StripColumns: the pan clamp reads visible not on_screen` — row 1 = (2000×300, 1000×300),
  viewport 1000×300, `scroll_to(top(1))`, `pan_x_by(-1e9)`: page 1 is not in `on_screen()`, and
  `pan_x_eff() == 1000 - 2 * (4 + 2000)`.

- [ ] **Step 2: Build; expect a compile failure** (`StripColumns.hpp`, `on_screen`, the
  three-argument `build` unknown).

- [ ] **Step 3: Implement** the interfaces above. Update `StripViewport.hpp`'s file comment: the
  horizontal model has a two-column branch (spec §4.3).

- [ ] **Step 4: Run** `"StripColumns:*"` and `"[strip]"`: PASS, every existing case unedited.

- [ ] **Step 5: Mutant** — the pan clamp fed from `on_screen()` instead of `visible()` (spec
  §5.6). Applied literally it recurses (`on_screen` → `page_rect` → `content_width`), so apply
  it as: in `pan_x_eff()` and `pan_x_by` only, replace `content_width()` with
  `2 · (G/2 + the max width over the pages that pass on_screen()'s rect test)` (a maximum over
  those pages themselves, not over their enclosing `StripRange`, which would bring back the
  pages between) against rects
  computed with the unmutated `content_width()` (a local copy of the test, not a call to
  `pan_x_eff()`). The pan-clamp test FAILS (at the right end no page is on screen, so the
  mutant's W is G and the pan snaps to 0). Restore; PASS.

- [ ] **Step 6: Commit** `feat(strip): two-column horizontal model and on_screen (#167)`.

---

### Task 3: Two-column page sets for the scheduler

**Files:**
- Modify: `src/ui/detail/StripViewport.hpp`
- Test: `tests/unit/test_strip_columns.cpp`, `tests/unit/test_strip_schedule.cpp`

**Interfaces:**
- Consumes: Task 2's `on_screen()`, `page_rect`, `columns()`.
- Produces (`StripViewport.hpp`):
  ```cpp
  struct StripScheduleSets {
      StripPageSet visible, prefetch, retain;
      std::vector<int> visible_by_area;
      StripTravel travel = StripTravel::Down;
  };
  StripScheduleSets StripViewport::schedule_sets() const;
  StripTravel StripViewport::travel() const noexcept;
  ```
  One column: `to_set(visible())`, `to_set(prefetch())`, `to_set(retain())`, `visible_by_area()`,
  `inferred_travel(visible(), prefetch())` — exactly what `strip_reschedule` builds today
  (`PdfCanvasStrip.cpp:687-694`). Two columns (spec §4.4, §4.5):
  - `visible` = `on_screen()`;
  - `prefetch` = the pages of `layout_.visible(band)` whose **own** y-extent `[top, top + height)`
    intersects the band (`[y0 + vp_h, y0 + 2·vp_h)` for Down, `[y0 − vp_h, y0)` for Up, from
    `travel_`) and whose `page_rect` x-extent intersects `[0, vp_w)`, minus `on_screen()`;
  - `retain` = the pages of `layout_.visible(y0 − vp_h, y0 + 2·vp_h)` whose x-extent intersects
    `[−vp_w, 2·vp_w)`;
  - `visible_by_area` = `on_screen()` by visible area (x overlap × y overlap with the viewport),
    largest first, ties within `kStripTieDip` to the lower index, the current page first when it is
    on screen; `visible_by_area()` returns the same in two columns;
  - `travel` = `travel_`.

- [ ] **Step 1: Write the failing tests**

`test_strip_columns.cpp`:
- `StripColumns: one column schedule_sets is today's input` — one column, the strip-1000 sizes
  used by `test_strip_layout_rows.cpp`, viewport 1000×800, at scroll 0, mid-strip after a downward
  and after an upward `scroll_to`, and at the end: each field equals the one-column expression
  above.
- `StripColumns: V is the on-screen set` — Task 2 test (a)'s geometry at pan 0:
  `schedule_sets().visible == StripPageSet{{1}}` (`visible()` holds `{1, 2}`).
- `StripColumns: prefetch is tested per page` — cover 300×300, row 1 = (300×1600, 300×400),
  row 2 = (300×300, 300×300), viewport 1000×300, `scroll_to(top(1) + 500)` from 0 (travel Down):
  `!prefetch.contains(2)` and `visible == {1}`.
- `StripColumns: retain keeps the far column within one viewport width` — pages 600×400,
  viewport 500×400, pan 0: `retain.contains(2)`; pages 2000×400 instead: `!retain.contains(2)`,
  `retain.contains(1)`.
- `StripColumns: visible_by_area orders on-screen pages by area` — cover 300×300, row 1 =
  (300×400, 300×200), viewport 1000×1000, scroll 0, unpinned: `visible_by_area() == {1, 0, 2}`
  (areas 120,000, 90,000, 60,000); after `navigate(2)` (pinned, on screen): `{2, 1, 0}`.
- `StripColumns: the background trim keeps on-screen pages only` — pages 600×400, viewport
  500×400, pan 0, `scroll_to(top(1))`: `retained_for_background(10) == {1}` (spec §4.4: the
  background trim reads `on_screen()` through `visible_by_area`).
- `StripColumns: P walks up in descending order` — cover 300×300, row 1 = (300×1600, 300×200),
  viewport 1000×500, `scroll_to(end)` then `scroll_to(716)` (travel Up): `visible == {1}`,
  `prefetch == {0, 2}` (page 2, the short page of the row straddling the viewport top, lies in
  the band above), `travel == Up`; then `plan_strip_pass({}, in)` (no slots yet) on an input
  filled from these sets (cap 10, budget 1 GiB, 1 MiB a page) gives `submit_p1 == {2, 0}`.
  (`inferred_travel` on these sets says Down, since 2 < 1 is false, and would give `{0, 2}`.)

`test_strip_schedule.cpp` (the file's `input()` helper and `FakeSubmitter`; `input()` takes
ranges, so every split V below is set after the call: `in.visible = StripPageSet{{2, 4}}` and
`in.visible_by_area = {2, 4}`, and a split retain likewise `in.retain = StripPageSet{{2, 4}}`):
- `StripSchedule: a split V does not count the page between` — page 3 Pending at P1 from a first
  pass (V `{2}`, P `{3}`); second pass V `{2, 4}`:
  (a) retain contains 3, P `{}` → 3 in `cancel`, not in `release`, not in `submit_p0`;
  (b) retain `{2, 4}` → 3 in `release`;
  (c) P `{3}` → 3 in neither.
  And with cap 3, V `{2, 4}`, P `{5}` (nothing Pending) → `submit_p1 == {5}` (a range V of three
  pages would leave no room); and with cap 10, budget 3 MiB, 1 MiB a page, V `{2, 4}`, P `{5}` →
  `submit_p1 == {5}` (`v_bytes` over the set is 2 MiB; counting page 3 leaves no bytes).
- `StripSchedule: the two-column L1 table at cap 10` — budget `kGiB`, cap 10, every page the
  given bytes, travel Down; V `{1, 2}`, P `{3, 4}`: 489, 275, 191, 122 MiB → `submit_p1.size()`
  0, 1, 2, 2; V `{1, 2, 3, 4}`, P `{5, 6}`: 0, 0, 1, 2 (spec §4.5 table). If a row disagrees, stop
  and report it: the spec's table is the claim under test.
- The gap-filled V case (previous `{2, 4}`, V `{2, 3, 4}` → `visible_changed`, one
  `cancel_thumbnails`) is already PR 1's `StripSchedule: a gap filled in V counts as a change`
  (`test_strip_schedule.cpp:577-596`); no new test.

- [ ] **Step 2: Build; expect a compile failure** (`schedule_sets` unknown).

- [ ] **Step 3: Implement** the interfaces above. Leave `prefetch_range`, `prefetch()`,
  `retain()` and `visible()` unchanged (one column).

- [ ] **Step 4: Run** `"StripColumns:*"`, `"StripSchedule:*"`, `"[strip]"`: PASS. If the cap-10 table
  fails, stop (Step 1).

- [ ] **Step 5: Mutants** — (a) two-column `visible` = the pages of `visible()` (spec §5.6
  "`on_screen()` replaced by `visible()` in scheduling"): "V is the on-screen set" FAILS;
  (b) prefetch tested per row instead of per page: "prefetch is tested per page" FAILS;
  (c) `same_visible` comparing first and last only (spec §5.6 "previous V kept as a range"):
  PR 1's "a gap filled in V counts as a change" FAILS. Restore each; PASS.

- [ ] **Step 6: Commit** `feat(strip): two-column V, P and retain for the scheduler (#167)`.

---

### Task 4: Current page, pin and navigation in two columns

**Files:**
- Modify: `src/ui/detail/StripColumns.hpp`, `src/ui/detail/StripScroll.hpp`
  (`CurrentPageTracker`), `src/ui/detail/StripViewport.hpp`
- Test: `tests/unit/test_strip_columns.cpp`

**Interfaces:**
- Consumes: Task 2, Task 3's area computation.
- Produces (`StripColumns.hpp`):
  - `struct OnScreenArea { int page; double area; };`
  - `int derive_current_page_two_column(const StripLayout& l, double scroll_y, double vp_h,
    const std::vector<OnScreenArea>& on_screen);` (ascending pages). Rules, in order (spec §4.7):
    with `tall = total − vp_h >= 1`: **bottom** (`tall && scroll_y >= max − 0.5`): among
    `on_screen` pages of the last row, the largest area (ties lower index); none → area rule.
    **Top** (`tall && scroll_y <= 0.5` and page 0 in `on_screen`): 0. **Area**: the largest area,
    ties within `kStripTieDip` to the lower index. **Empty** `on_screen`:
    `clamp(position_at(scroll_y).page, 0, n − 1)`. No pages → −1.
  - `int end_page_two_column(const StripLayout& l, double scroll_y, double vp_h);` → the page of
    the last row with the largest vertical overlap with `[scroll_y, scroll_y + vp_h)`, ties to the
    higher index (x not consulted).
- Produces (`StripScroll.hpp`): `int CurrentPageTracker::recompute_to(int derived);` — keeps the
  pinned page, else stores `derived`; returns the page.
- Produces (`StripViewport`):
  - `recompute_current()`: two columns → `tracker_.recompute_to(derive_current_page_two_column(…))`
    from `on_screen()` and each page's area; one column unchanged.
  - `void bring_page_on_screen_x(int page);` — no-op unless two columns with a layout. After the
    vertical position is set: `page_rect` wholly inside `[0, vp_w)` → keep; else if
    `w <= vp_w` → the smallest pan change that puts it wholly inside; else its left edge at x = 0.
    Then store the clamped pan (`effective_pan_x(…, content_width(), vp_w)`) as the desired pan.
  - `navigate(page)`: after `tracker_.navigate(page)`, `bring_page_on_screen_x(page)`.
  - `key(Home)`: two columns → as today, then `bring_page_on_screen_x(0)`. `key(End)`: two
    columns → `move_to(total_height())`, pin `end_page_two_column(layout_, scroll_y_, vp_h_)`, then
    `bring_page_on_screen_x` of it. Return true when the scroll, the pan, the pin or the page moved.
  - `pan_x_by`: two columns, pinned, and the current page not in `on_screen()` after the pan →
    `tracker_.scroll_input()` (the pin ends).
  - `relayout` (when it returns true) and `set_viewport` (with a layout): two columns and pinned →
    if the current page is not in `on_screen()`, `bring_page_on_screen_x` of it; if still not on
    screen, end the pin.
  - Update the "INPUT vs CURRENT PAGE" comment: in two columns a horizontal input that takes the
    pinned page off screen ends the pin (spec §4.7, amending #55 §4.6).

- [ ] **Step 1: Write the failing tests** (`test_strip_columns.cpp`). `pan_x_by`, `scroll_to`
  and `set_viewport` do not derive the current page (the viewport's "INPUT vs CURRENT PAGE"
  contract, `StripViewport.hpp:12`): every test calls `recompute_current()` after each input and
  before reading `current_page()`, as the canvas does.

- `StripColumns: the current page follows the pan` — cover and rows 1, 2 of 600×400, viewport
  500×400, `scroll_to(top(1))`, `recompute_current()`: pan 0 → 1; `pan_x_by(-1e9)` → 2;
  viewport 1300 wide (both fully visible) → 1.
- `StripColumns: the top rule needs page 0 on screen` — cover and rows 1–3 of 600×300, viewport
  500×400, scroll 0, `pan_x_by(-1e9)`: `on_screen() == {2}` and the current page is 2.
- `StripColumns: the bottom rule takes the last row's on-screen page` — the same strip, `scroll_to`
  the end, pan 0 → the last row's left page. And one where the area rule disagrees: cover
  600×500, row 1 = (200×40, 600×40), viewport 500×400, `scroll_to` the end (164), pan 0: the
  cover's visible area is 172,000 and page 1's 4,000, and the current page is 1.
- `StripColumns: the current page is by area, not height` — cover 100×100, row 1 = (200×280,
  750×200), row 2 = (100×100, 100×100), viewport 1000×300, `scroll_to(top(1))` (116, away from
  both ends), `pan_x_by(-1e9)`: left visible height 280 against right 200, areas 56,000 against
  150,000, and the current page is 2.
- `StripColumns: Home brings the cover on screen` — cover and rows 1, 2 of 600×400, viewport
  500×400, `scroll_to(top(2))`, `pan_x_by(-1e9)` (the cover's column off screen), `key(Home)` →
  `current_page() == 0`, `pinned()`, 0 in `on_screen()`.
- `StripColumns: End pins by vertical overlap` — (a) last row of equal heights, pages 950 wide,
  viewport 1000 → pins `n − 1`, `pinned()`, its `page_rect` inside `[0, 1000)`; (b) last row =
  (300×1600, 300×400), viewport 1000×300 → pins the left page, which is in `on_screen()`;
  (c) rows above, last row = (200×280, 750×200), viewport 1000×300, `scroll_to` the end and
  `pan_x_by(-1e9)` (the right end: the right page wholly on screen,
  area 150,000 against the left page's at most 56,000), then `key(End)` → pins the left page
  (an area rule picks the right; at pan 0 the right page is mostly off screen and an area rule
  would pick the left too).
- `StripColumns: navigation brings its page on screen` — rows of 950-wide pages, viewport 1000,
  pan 0: `navigate(2)` → 2 in `on_screen()` and `page_rect(2)` inside `[0, 1000)`; rows of
  1500-wide pages: `navigate(2)` → `page_rect(2).x == 0`.
- `StripColumns: a pinned page survives zoom and resize` — pages 496 wide (Fit Width at 1000):
  (a) `navigate(2)`, `relayout(4.0)` → `pinned()`, 2 in `on_screen()`; (b) separately,
  `navigate(2)` at zoom 1, then `set_viewport(400, h)` (page 2 at x = 504 before the repair, so
  the resize itself must pan) → `pinned()`, `page_rect(2).x == 0`.
- `StripColumns: a resize that leaves the pinned page below ends the pin` — cover 300×400,
  row 1 = (300×200, 300×200), viewport 1000×600: `key(End)` (scroll 24, the last row at
  viewport y 392), then `set_viewport(1000, 300)` (the top point kept) → `pinned()` false.
- `StripColumns: a horizontal pan ends the pin only off screen` — pages 600 wide, viewport 500,
  `navigate(1)`: `pan_x_by(-50)` → `pinned()`; `pan_x_by(-1e9)` → not pinned.
- `StripColumns: one column keeps the pin on a horizontal pan` — one column, page 1 5000 wide,
  `navigate(1)`, `pan_x_by(-1e9)` → `pinned()` (today's rule).

- [ ] **Step 2: Build; expect a compile failure** (`end_page_two_column`, `recompute_to`,
  `bring_page_on_screen_x` unknown).

- [ ] **Step 3: Implement** the interfaces above.

- [ ] **Step 4: Run** `"StripColumns:*"`, `"[strip]"`: PASS; every `test_strip_viewport*.cpp` and
  `test_strip_scroll.cpp` case unedited.

- [ ] **Step 5: Mutants** (spec §5.6): (a) `navigate` without `bring_page_on_screen_x` →
  "navigation brings its page on screen" FAILS; (b) `pan_x_by` never ending the pin → "a
  horizontal pan ends the pin only off screen" FAILS; (c) `end_page_two_column` by area →
  "End pins by vertical overlap" (c) FAILS; (d) the resize path keeping the pin → "a resize that
  leaves the pinned page below ends the pin" FAILS; (e) the top rule without its on-screen test →
  "the top rule needs page 0 on screen" FAILS. Restore each; PASS.

- [ ] **Step 6: Commit** `feat(strip): two-column current page, pin and navigation (#167)`.

---

### Task 5: Search hit into view, both axes

**Files:**
- Modify: `src/ui/detail/PageAnchor.hpp:110-118`, `src/ui/detail/StripViewport.hpp`,
  `src/ui/PdfCanvas.cpp:519-532` (`scroll_into_view`'s strip branch),
  `src/ui/PdfCanvasStrip.cpp:274-284` (`switch_layout`'s `landing_hit`)
- Test: `tests/unit/test_page_anchor.cpp`, `tests/unit/test_strip_columns.cpp`

**Interfaces:**
- Produces: `float hit_left_pt(const Hit&, Rotation, float view_w_pt, float view_h_pt) noexcept;`
  and `hit_right_pt(…)` beside `hit_top_pt`, from `hit_view_rect` (`x` and `x + w`).
- Produces: `bool StripViewport::scroll_hit_into_view(int page, double q_top_pt,
  double q_bottom_pt, double q_left_pt, double q_right_pt);` beside today's three-argument form,
  which stays as it is (y only; `test_strip_viewport.cpp:85`, `:90`, `:95` call it unedited) —
  the y step as today; then, in two columns only, the quad's viewport x-extent (`page_rect(page).x + q_left_pt · zoom` to
  `… + q_right_pt · zoom`) is kept if inside `[24, vp_w − 24]`, else the pan centres it; then the
  clamp. Returns whether y or the pan moved. Both callers pass the four edges.

- [ ] **Step 1: Write the failing tests**
- `PageAnchor hit_left_pt and hit_right_pt give the drawn edges` (`[ui][anchor]`): a quad
  x 100..160, y 200..212 on a 600×800 pt page: rotation 0 → 100 and 160; rotation 90 → the turned
  rect's `x` and `x + w` from `hit_view_rect`.
- `StripColumns: a hit in the off-screen column is panned on screen` — pages 600×400, viewport
  500×400, pan 0, a hit on page 2 at x 100..160 pt → after the call the quad's viewport x-extent
  lies inside `[24, 476]` and `current_page() == 2`, pinned.

- `PdfCanvas two-column: a rotated hit is panned on screen by its turned edges`
  (`test_canvas_rotation.cpp`, beside the strip section of the existing `marker_hit` test, same
  `kMarker` fixture and `marker_hit`): `set_zoom_pct(2.0f)`, `enter_two_column_strip()`,
  `strip_navigate(kMarkWordPage)`, land it, `rig.rotate(true)`, then pan to whichever end puts
  the word's page out of `strip_on_screen` (REQUIRE it), then `scroll_into_view(h)`. With
  `turned_x0 = page_rect(p).x + hit_left_pt(h, R90, …) · zoom` and `turned_x1` likewise: REQUIRE
  the pan strictly inside its clamp range, then `(turned_x0 + turned_x1) / 2 ==
  Approx(vp_w / 2).margin(1)` (centred by the turned edges; raw x edges would centre a different
  span). This also covers the canvas caller passing the four edges.

- [ ] **Step 2: Build; expect a compile failure.**
- [ ] **Step 3: Implement**; the one-column behaviour of `scroll_hit_into_view` is today's (the
  x edges are ignored).
- [ ] **Step 4: Run** `"[anchor]"`, `"StripColumns:*"`, `"[strip]"`, `"[canvas]"`: PASS.
- [ ] **Step 5: Commit** `feat(strip): search hits pan into view in two columns (#167)`.

---

### Task 6: Canvas wiring and the rig

**Files:**
- Modify: `src/ui/PdfCanvas.hpp:227` (`switch_layout`), add `int strip_columns() const noexcept;`
- Modify: `src/ui/PdfCanvasImpl.hpp` (`int strip_columns = 1;` beside `strip`)
- Modify: `src/ui/PdfCanvasStrip.cpp`: `switch_layout` (:190-286), `strip_build_layout`
  (:293-301), `apply_layout_carry` (:456-462), `strip_reschedule` (:684-705)
- Modify: `src/ui/PdfCanvas.cpp:331-342` (`apply_viewport`)
- Modify (call sites gain `1`): `src/ui/MainWindow.cpp:1100`, `tests/unit/CanvasRig.hpp:395`,
  `:549`, `:555`, `tests/unit/test_canvas_cross_page_selection.cpp:713`, `:731`, `:1351`,
  `tests/unit/test_canvas_spread_wiring.cpp:1543`, `:1552`, `:2550`
- Modify: `tests/unit/CanvasRig.hpp` (helper and `PdfCanvasTestAccess` readers)
- Create: `tests/unit/test_canvas_two_column_strip.cpp`; Modify: `tests/CMakeLists.txt`

**Interfaces:**
- Consumes: Tasks 1–5.
- Produces: `void PdfCanvas::switch_layout(LayoutKind next, int columns, bool carry_position);`
  stores `impl_->strip_columns = (next == LayoutKind::Strip && columns == 2) ? 2 : 1` on the line
  that sets `impl_->strip`, before the strip view is rebuilt (spec §4.1).
  `int PdfCanvas::strip_columns() const noexcept;`
- `strip_build_layout` passes `impl_->strip_columns` to `build`.
- `apply_layout_carry`'s Strip case: after `sv.set_desired_pan_x(pan)`,
  `sv.bring_page_on_screen_x(c.page)` (a no-op in one column; spec §4.7, after line 461).
- `apply_viewport`: a branch ahead of `if (!impl_->dual_page)`, taken when `impl_->strip &&
  impl_->strip_columns == 2`: `left = dual_page_compute_left(cur, total)`,
  `right = dual_page_compute_right(left, total)`, `pair = cur == left ? right : left` (−1 for the
  cover row and an odd tail); `slot_px = max(0, (cw_px − 8·dpi/96) / 2)`;
  `view->set_viewport(slot_px, ch_px, dpi_f, pair)`. No `change_current_page`, no bitmap reset
  (spec §4.6).
- `strip_reschedule`: `in.visible`, `visible_by_area`, `prefetch`, `retain` and `travel` from
  `sv.schedule_sets()`; the rest unchanged.
- Rig: `void Rig::enter_two_column_strip();` — `view_.set_dual_page(true)`,
  `view_.set_continuous(true)`, `view_.set_l1_capacity(l1_capacity_for({LayoutKind::Strip, 2}))`,
  `canvas_->switch_layout(LayoutKind::Strip, 2, true)`, `strip_kick(KickReason::Layout)`.
  Access readers as needed: `strip_columns`, `strip_on_screen`, `strip_viewport_w`,
  `strip_viewport_h`, `strip_current_page`. The view's `dual_page` is true in this rig, so its
  text prefetch stays off until PR 3 (`wants_text_prefetch`); no PR 2 test reads text.

- [ ] **Step 1: Write the failing tests** (`test_canvas_two_column_strip.cpp`, `[ui][canvas]`,
  fixture `kPairs`: cover 420×595, (1) 420×400, (2) 420×1600, (3) 420×1600, (4) 420×400)

- `PdfCanvas two-column: switch_layout stores the column count before the kick` — after
  `switch_layout(Strip, 2, true)` and before any kick, `strip_columns() == 2`; after the kick,
  `page_rect(2).x == page_rect(1).x + page_rect(1).w + 8` and both `y` are equal.
- `PdfCanvas two-column: Fit Width and Fit Page fit the half slot without a snap` — Fit Width
  (`set_zoom_mode_fit_width()`, `apply_viewport()`, `strip_kick(KickReason::Zoom)`) with the
  current page 2 (via `Access::navigate`): `view().current_page() == 2` right after
  `apply_viewport()` and before the kick (a snap there would be written back by the kick's
  `strip_after_change`), then `page_rect(2).w == Approx((vp_w - 8) / 2)` and the current page
  stays 2 (kPairs' equal widths cannot show whether Fit Width read the pair; Fit Page below
  does); the same from the cover row (current 0): `page_rect(0).w` equal to it.
  Fit Page with current page **1** (the short page, so a fit from the current page alone would
  overflow page 2): `page_rect(2).h == Approx(min((vp_w - 8) / 2 * 1600 / 420, vp_h))`, current
  page 1. Fit Page from the cover row (current 0, pair −1, a pair of one):
  `page_rect(0).h == Approx(min((vp_w - 8) / 2 * 595 / 420, vp_h))` and the current page stays 0.
  (kPairs' pages are all 420 pt wide, so only Fit Page tells a pair fit from a one-page fit;
  `spread-unequal.pdf`, which spec §5.2 names for the pair case, has only a cover and an odd
  tail and never pairs, so the pair cases use kPairs.)
- `PdfCanvas two-column: a carry from the spread keeps a right page on screen` —
  `view().set_zoom_pct(2.0f)` (Custom 200 %, spec §5.2), `enter_spread_from(rig, 2, 0.0)` (the
  spread holds page 2), then `enter_two_column_strip()`: current page 2, `strip_pinned`, and
  `page_rect(2)` wholly inside `[0, strip_viewport_w)` (at pan 0 it would sit at x = 848..1688,
  half off screen, so only the carry's horizontal step passes this).
- `PdfCanvas two-column: paint draws both pages of a row and leaves the cover row's right column`
  — at scroll 0, land the cover; at y = `page_rect(0).y + 40` (REQUIRE it below `kHeight`),
  `painted_pixel` at x = `page_rect(0).x + page_rect(0).w / 2` is `kWhite` and at
  x = `page_rect(2).x + 50` (the right column's start; `page_rect(2).x` does not depend on y) is
  `kChrome`. Then `Access::strip_scroll_to(*canvas, {1, 0.0})` and land pages 1 and 2: at
  y = `page_rect(1).y + 40` (REQUIRE it inside `[0, kHeight)`), the pixel at each page's
  horizontal centre is `kWhite`. `painted_pixel` has no bounds check, so every probe is
  REQUIREd inside the target first.
- `PdfCanvas two-column: the cap of ten keeps more than five pages` — `kLarge`, two columns, a
  zoom at which `strip_on_screen` holds 6 to 10 pages (REQUIRE it); land each; every one answers
  `view().l1_contains(p)`; `view().set_l1_capacity(5)` → exactly 5 of them do.

- [ ] **Step 2: Build; expect a compile failure** (three-argument `switch_layout`, the helper).

- [ ] **Step 3: Implement** the interfaces above and update the ten call sites (each gains `1`
  as its second argument; nothing else in those files changes).

- [ ] **Step 4: Run** `"PdfCanvas two-column:*"`, then `"[canvas]"` and `"[strip]"`: PASS.

- [ ] **Step 5: Commit** `feat(canvas): two-column strip wiring, fit and rig helper (#167)`.

---

### Task 7: Full run, neutrality check, push and PR

- [ ] **Step 1:** `ctest -N` on the branch base gives the baseline count (1165 on PR 1's head).
  Run the CI command, serial:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir build -C Release --output-on-failure`.
  Expected: every test passes; the count is the baseline plus this PR's new cases.
- [ ] **Step 2: Neutrality.** `git diff origin/main -- tests/unit` shows no edited line in an
  existing test other than the ten `switch_layout` call sites (and the new helper and readers in
  `CanvasRig.hpp`). `git grep -n "switch_layout(" -- src` lists the production calls, and each
  passes a literal `1` as `columns` (the app never asks for two columns in this PR).
- [ ] **Step 3: Push and open the PR** (skill `github-outward-actions`), title
  `Two-column strip (#167) PR 2/4: geometry, scheduling, current page and fit, rig only`. The body
  says PR 2 of 4, refers to #167 with no closing keyword, states the signature changes
  (`switch_layout(next, columns, carry)`, `scroll_hit_into_view` gains the x edges,
  `StripViewport::build` gains `columns` defaulting to 1), that the app still builds one column
  (D9), and the test counts. Then `ccd_pr` `get_status` / `bind_pr`.
