# Two-column strip (#167) PR 1 — row model and set types, behaviour unchanged — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give `StripLayout` rows and a column count, and give the strip scheduler page sets and
an explicit travel direction, with no change a user can see: the app still builds only
one-column layouts, and every one-column number and order is bit-identical.

**Architecture:**
1. `StripLayout` is rebuilt on **rows**. One column: row *r* is page *r*, and every `top`,
   `total_height`, `visible` and `position_at` result equals today's bit for bit. Two columns
   (constructor argument, used only by the new tests in this PR): row 0 is page 0, row *r* ≥ 1 is
   pages `2r−1, 2r` (spec §4.2).
2. `ScheduleInput.visible/prefetch/retain/previous_visible` become `StripPageSet` (sorted page
   vectors), and `ScheduleInput.travel` replaces the inference inside `plan_strip_pass`. The
   viewport still produces `StripRange`s; `strip_reschedule` converts them with `to_set`, and one
   column fills `travel` with today's expression, so every plan is identical (spec §4.5 Types).

**Tech Stack:** C++17 (`cxx_std_17`, so no defaulted `operator==`), MSVC (VS 2022 BuildTools),
CMake, Catch2.

**Spec:** `docs/superpowers/specs/2026-12-12-two-column-strip-167-design.md`. This plan is §7
PR 1: §4.2 (rows), §4.5 "Types (PR 1, behaviour-neutral)", §5.1, and the PR 1 mutant of §5.6.
Nothing from §4.3 onward (horizontal model, `on_screen()`, two-column scheduling, L1 cap, fit,
current page, text, selection, mode, menu): those are PRs 2–4.

**Base:** `origin/main` at `e556a7d` (#261, #258 PR 1 merged). The spec commits were rebased onto
it on `claude/issue-167-827ba9`. Neither merged PR touches this plan's files
(`git diff --stat ab2b332 e556a7d` shows only one line added to `tests/CMakeLists.txt`, which
Task 1 locates by text, not by line). Code lines below are at `e556a7d`.

## Global Constraints

- **Build Release only** (MuPDF's `/MT` static libs; Debug fails with LNK2038). From PowerShell at
  the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  (the bare `cmake` on PATH is a MinGW one: never use it). The worktree's `build/` is configured;
  if `third_party\mupdf` is empty, junction it first per memory
  `reference_litepdf_build_test_commands`, "Building in a Claude worktree", and commit with
  `git add <paths>` (not `git commit -a`) while the junction exists.
- **Every "Run" below means build first, then run.** The test exe does not compile anything: a
  "does not compile" expectation is read from the build command's output, and a PASS read from a
  stale exe proves nothing. Check the build's exit code and grep its log for ` error ` (thousands
  of C4819/C4702 warnings are normal).
- **Memory files** named below live in
  `C:\Users\User\.claude\projects\C--Users-User-projects-litepdf\memory\`.
- **Run tests serially, from PowerShell, at the worktree root:**
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>"`, or no argument for all. Never
  `ctest -j`.
- **Existing tests keep their expected values.** In `tests/unit/test_strip_*.cpp` the only edits
  allowed are in how a `ScheduleInput` is built (Task 3). Any other edit to an existing test is a
  behaviour change and a stop.
- **Test names are ASCII and prefixed** (`StripLayout rows: …`, `StripSchedule: …`); tags
  `[ui][strip]`.
- **Comments and identifiers in English.** Cite the spec by section (`spec §4.2`).
- **One-column arithmetic is today's, operation for operation:** a row's height is `h_pt * zoom`
  (the max over one page is that value), and the running sum is `y += (row_h + kStripGapDip)`,
  the parenthesised sum first (`StripLayout.hpp:86`). `(y + row_h) + G` rounds differently
  (800.1 then 120.2 at zoom 1: 944.3000000000001 against 944.3).

## Review Focus

Inputs no task's main tests exercise, most likely to bite first; each has a test in the named task.
1. **A 10,000-page document at 800 %** (tops near 6.7e7 DIP): any reordering of the sum drifts in
   the last bits. Expected: tops and total equal today's with `==`. → Task 1 probe, `strip-1000`
   sizes tiled ×10 at zoom 8.
2. **An empty document** in two columns: no rows. Expected: `total_height() == 0`,
   `row_count() == 0`, `visible()` empty, `position_at(y)` the gap above page 0. → Task 2.
3. **A one-page document** in two columns: only the cover row. Expected: one row, `row_pages(0)`
   = {0, 0}, total = 2G + h. → Task 2.
4. **A row whose pages are all zero height** (a degenerate page size): no division by zero.
   Expected: `position_at` inside that row's top names the gap after it, as today's one-column
   rule does for a zero-height page. → Task 2.
5. **A prefetch set that is not contiguous** (possible only from PR 2, but the type allows it
   now). Expected: P1 walks it in `travel` order, nearest first. → Task 3.

---

### Task 1: Rows inside `StripLayout`, one column bit-identical

**Files:**
- Modify: `src/ui/detail/StripLayout.hpp:76-177` (the class; the file comment's diagram stays,
  plus one paragraph on rows)
- Create: `tests/unit/test_strip_layout_rows.cpp`
- Modify: `tests/CMakeLists.txt` (register the new file after `unit/test_strip_layout.cpp`,
  comment `# #167 PR 1`)

**Interfaces:**
- Produces (private, used by Task 2): `std::vector<int> row_first_` (first page of each row),
  `std::vector<double> row_tops_`, `std::vector<double> row_h_`, and
  `double row_bottom(int r) const` = `row_tops_[r] + row_h_[r]`. `tops_` and the private
  `bottom(i)` are removed; `top(i)` reads `row_tops_[row_of(i)]`, where in this task
  `row_of(i) == i`.
- Public API unchanged in this task.

- [ ] **Step 1: Write the bit-identity probe (passes on today's code)**

In `test_strip_layout_rows.cpp`, an inline copy of today's constructor loop as the oracle:
```cpp
// Today's #55 formula, kept verbatim as the oracle (spec §5.1).
std::vector<double> old_tops(const std::vector<StripPageSize>& s, double zoom, double* total) {
    std::vector<double> tops;
    double y = kStripGapDip;
    for (const StripPageSize& p : s) { tops.push_back(y); y += p.h_pt * zoom + kStripGapDip; }
    *total = s.empty() ? 0.0 : y;
    return tops;
}
```
`TEST_CASE("StripLayout rows: one column is bit-identical to the #55 formula", "[ui][strip]")`
over these size lists × zooms `{0.25, 1.0 / 3.0, 1.0, 1.37, 2.0, 8.0}`:
- `{{100, 800.1}, {100, 120.2}}` (the rounding case of Global Constraints);
- `strip-1000.pdf`'s sizes read with `Document::page_size` (as `test_strip_fixtures.cpp` opens
  it), as `double`;
- the same list tiled 10 times (10,000 pages; Review Focus 1);
- `spread-unequal.pdf`'s sizes.

For each: `CHECK(l.total_height() == total)` and, with `std::mismatch` (never `CHECK(vec == vec)`
on 10,000 entries, memory `reference_litepdf_catch2_large_buffer_output`), the first index where
`l.top(i) != tops[i]` must be `page_count()`. Also, for 50 evenly spaced `y` in `[0, total)`
plus `y = -1`, `y = 0`, `y = total` and `y = total + 100` (the clamp and `nextafter` path):
`position_at(y)`'s kind, page and fraction equal the #55 algorithm's with `==`, never `Approx`
(inline copy of today's `position_at`, `StripLayout.hpp:133-159`), and
`y_of(position_at(y)) == ` today's `y_of` of it. And for the same `y` values, `visible(y, y + h)`
with `h` in `{1, 300, 2000}` equals the inline copy of today's `visible` (`:107-120`), `first` and
`last` compared.

- [ ] **Step 2: Run it on today's code**

Build, then run `build\tests\Release\litepdf_unit_tests.exe "StripLayout rows: one column*"`.
Expected: PASS (it is a regression oracle; it must pass before the refactor).

- [ ] **Step 3: Rebuild `StripLayout` on rows (one column only)**

Constructor: one row per page; `row_h_[r] = sizes_[r].h_pt * zoom_`; then
`y += row_h_[r] + kStripGapDip`. `visible`, `position_at`, `y_of` use rows and `row_bottom(r)`
with the same comparisons as today (`upper_bound`/`lower_bound` over `row_tops_`). `height(i)`
and `width(i)` stay the page's own.

- [ ] **Step 4: Run the probe and every strip suite**

Run: `build\tests\Release\litepdf_unit_tests.exe "[strip]"`
Expected: PASS, no existing test edited.

- [ ] **Step 5: Mutation — the probe must see the grouping**

Change the sum to `y = (y + row_h_[r]) + kStripGapDip`, rebuild, run the probe: it must FAIL on
the 800.1/120.2 case. Restore that one line with the Edit tool (never `git checkout --` the file:
Task 1's refactor is not committed yet), rebuild, re-run: PASS. Follow `mutation-test-hygiene`.

- [ ] **Step 6: Commit**

`git add src/ui/detail/StripLayout.hpp tests/unit/test_strip_layout_rows.cpp tests/CMakeLists.txt`
`git commit -m "refactor(strip): build StripLayout on rows, one column bit-identical (#167)"`

### Task 2: Two-column rows

**Files:**
- Modify: `src/ui/detail/StripLayout.hpp`
- Modify: `tests/unit/test_strip_layout_rows.cpp`

**Interfaces:**
- Consumes: Task 1's row vectors.
- Produces (PR 2 builds on these names):
  - `StripLayout(std::vector<StripPageSize> sizes, double zoom_pct, int columns = 1)`;
    `columns` is 1 or 2 (anything else is treated as 1). Every existing caller keeps two arguments.
  - `int columns() const noexcept`
  - `int row_count() const noexcept`
  - `int row_of(int page) const` — one column `page`; two columns `page == 0 ? 0 : (page + 1) / 2`
  - `StripRange row_pages(int row) const` — inclusive; a cover row or odd tail is `{p, p}`
  - `double row_height(int row) const` — max of `h_pt * zoom` over the row's pages, the max
    started from the row's **first page's** value (not from 0.0), so a NaN or a single page passes
    through exactly as today's sum sees it
  - `top(i)` = the top of `row_of(i)`; `height(i)`, `width(i)` = page *i*'s own;
    `anchor(i) = top(i) − G` (unchanged formula)
  - `visible(y0, y1)` = first page of the first row whose `[top, top + row_h)` meets `[y0, y1)` to
    the last page of the last such row
  - `position_at(y)`: inside row *r*'s band → `InPage{tallest page of r (ties to the lower index),
    (y − top) / row_h}`; in the gap below row *r* → `InGapAfter{last page of r, …}`; above row 0
    → `InGapAfter{-1, …}` as today
  - `y_of(pos)`: `InPage` → `top(page) + fraction × row_height(row_of(page))`; `InGapAfter` →
    `row_bottom(row_of(page)) + fraction × G`; page −1 as today

- [ ] **Step 1: Write the failing tests**

Fixture: six pages, all 100 pt wide, heights `{200, 800, 400, 300, 500, 100}`, zoom 1, two
columns → rows `[0] [1,2] [3,4] [5]`.
- `"StripLayout rows: two columns pair the pages like the spread"`: `row_count() == 4`;
  `row_pages(1)` = {1, 2}; `row_pages(3)` = {5, 5}; `row_of(0) == 0`, `row_of(2) == 1`,
  `row_of(5) == 3`; `columns() == 2`.
- `"StripLayout rows: two-column tops and total"`: `top(0) == 8`; `top(1) == 216 && top(2) == 216`;
  `top(3) == 1024 && top(4) == 1024`; `top(5) == 1532`; `total_height() == 1640`;
  `height(2) == 400`; `row_height(1) == 800`; `anchor(2) == 208`.
- `"StripLayout rows: visible keeps the tall page beside a short one"`: `visible(700, 800)` (below
  page 2's bottom at 616, inside page 1) is {1, 2}; `visible(1016, 1024)` (the gap) is empty;
  `visible(1000, 1100)` is {1, 4}.
- `"StripLayout rows: positions inside a short page's empty space"`: `position_at(700)` is
  `InPage{1, (700 − 216) / 800.0}`; `position_at(1100)` is `InPage{4, 76 / 500.0}` (right page
  tallest); `position_at(1020)` is `InGapAfter{2, 0.5}`; `y_of` of each `== Approx(y)`. And
  `y_of` of a position naming a **short** page uses the row's height:
  `y_of({StripPos::Kind::InPage, 2, 0.5}) == 616` (216 + 0.5 × 800; the page's own 400 gives
  416), and `y_of({StripPos::Kind::InPage, 3, 0.5}) == 1274` (1024 + 0.5 × 500).
- `"StripLayout rows: equal heights name the left page"`: heights `{100, 300, 300}` →
  `position_at(top(1) + 10).page == 1`.
- Review Focus 2: `StripLayout({}, 1.0, 2)` → `total_height() == 0`, `row_count() == 0`,
  `visible(0, 100).empty()`, `position_at(5)` is `InGapAfter{-1, 0}`.
- Review Focus 3: one page `{100, 200}` in two columns → `row_count() == 1`, `row_pages(0)` =
  {0, 0}, `total_height() == 216`.
- Review Focus 4: heights `{100, 0, 0, 100}` in two columns → `row_height(1) == 0`;
  `position_at(top(1))` is `InGapAfter{2, 0}`, and nothing divides by zero. `visible(115, 117)`
  is {1, 2}: `visible()` keeps today's search (`StripLayout.hpp:107-120`), which counts a
  zero-height page whose top lies inside `[y0, y1)`; today's one column gives {1, 1} on the same
  heights (assert that too). This is the search's rule, not the "intersects" wording of the spec:
  changing it would change one column.

- [ ] **Step 2: Run them to verify they fail**

Run: `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
Expected: the build FAILS in `test_strip_layout_rows.cpp` (no three-argument constructor, no
`row_count`).

- [ ] **Step 3: Implement the column count and the row API**

Rows from `columns`; the row height is the max over the row's pages, started from its first
page; everything else is Task 1's
code reading rows.

- [ ] **Step 4: Run the new tests and every strip suite**

Run: `build\tests\Release\litepdf_unit_tests.exe "[strip]"`
Expected: PASS, the Task 1 probe included.

- [ ] **Step 5: Commit**

`git add src/ui/detail/StripLayout.hpp tests/unit/test_strip_layout_rows.cpp`
`git commit -m "feat(strip): two-column rows in StripLayout, unused by the app (#167)"`

### Task 3: Page sets and explicit travel in the scheduler

**Files:**
- Modify: `src/ui/detail/StripSchedule.hpp:110-258` (`ScheduleInput`, `same_visible`,
  `plan_strip_pass`'s P1 block)
- Modify: `src/ui/PdfCanvasImpl.hpp:51` (`PageBitmapSet::previous_visible` type)
- Modify: `src/ui/PdfCanvasStrip.cpp:157` (`clear()` reset) and `:685-705` (the fill)
- Modify: `tests/unit/test_strip_schedule.cpp` (the `input()` helper at `:61-75` and every
  `previous_first_visible`/`previous_last_visible` pair) and
  `tests/unit/test_strip_schedule_engine.cpp:206-220` — input building only
- Test: new cases at the end of `tests/unit/test_strip_schedule.cpp`

**Interfaces:**
- Produces (PR 2 builds on these names), in `StripSchedule.hpp`:
  - `struct StripPageSet { std::vector<int> pages; bool empty() const noexcept;
    std::size_t size() const noexcept; bool contains(int page) const; }` — `pages` ascending,
    no duplicates; `contains` by `std::binary_search`; free `operator==`/`operator!=` comparing
    `pages`.
  - `StripPageSet to_set(StripRange r)` — every page of `r` in order; empty for an empty range.
  - `StripTravel inferred_travel(StripRange v, StripRange p) noexcept` — exactly today's
    `!v.empty() && p.last < v.first ? Up : Down` (`StripSchedule.hpp:225`).
  - `ScheduleInput`: `StripPageSet visible, prefetch, retain, previous_visible;`
    `StripTravel travel = StripTravel::Down;` — `previous_first_visible` and
    `previous_last_visible` are removed.
  - `strip_detail::same_visible(const StripPageSet& v, const StripPageSet& prev)` — both empty, or
    equal.
  - `PageBitmapSet::previous_visible` is a `StripPageSet`.
- Unchanged: `prefetch_range`, `StripViewport::visible()/prefetch()/retain()` return `StripRange`;
  `SchedulePlan` and `visible_by_area` are untouched.

- [ ] **Step 1: Write the failing tests**

- `"StripSchedule: to_set lists a range's pages"`: `to_set({2, 4}).pages == {2, 3, 4}`;
  `to_set({}).empty()`; `to_set({3, 3}).contains(3)` and `!contains(4)`.
- `"StripSchedule: inferred travel is the #55 rule"`: `({5,5},{3,4})` → Up; `({0,3},{4,5})` →
  Down; `({}, {3,4})` → Down (V empty); `({5,5}, {})` → **Up** (an empty P is `{0, -1}`, and
  `-1 < 5`: today's expression, kept as is; the pass never reads travel when P is empty).
- `"StripSchedule: a gap filled in V counts as a change"`: previous V `{2,4}`
  (`StripPageSet{{2, 4}}`), current V `{2,3,4}` → `plan.visible_changed`, and the
  `FakeSubmitter`'s `thumbnail_cancels` is 1. Same sets → not changed. Build it as
  `ScheduleInput in = input({2, 4}); in.previous_visible = StripPageSet{{2, 4}};`.
- Review Focus 5, `"StripSchedule: prefetch walks a split set in travel order"`, four cases,
  each `l1_capacity` 3 and nothing resident, built as `ScheduleInput in = input(V);` then
  `in.prefetch = StripPageSet{{...}}; in.travel = ...; in.l1_capacity = 3;`:
  | V | P | travel | `submit_p1` |
  |---|---|---|---|
  | `{4, 4}` | `{1, 3}` | Up | `{3, 1}` |
  | `{4, 4}` | `{1, 3}` | **Down** | `{1, 3}` |
  | `{0, 0}` | `{2, 5}` | Down | `{2, 5}` |
  | `{0, 0}` | `{2, 5}` | **Up** | `{5, 2}` |
  The bold rows disagree with the old inference `p.last < v.first`, so a pass that ignores
  `in.travel` (forced either way, or inferred from the sets) fails one of them.

- [ ] **Step 2: Run them to verify they fail**

Run: `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
Expected: the build FAILS in `test_strip_schedule.cpp` (`StripPageSet`, `to_set`,
`inferred_travel` undefined).

- [ ] **Step 3: Implement the types and the pass**

In `plan_strip_pass`: `contains` on sets; `v_count = v.size()`; `v_bytes` sums over `v.pages`;
the resident count loops over `p.pages`; the submit loop walks `p.pages` forward for Down and in
reverse for Up (`in.travel`), skipping pages in V as today. `visible_changed` uses the set
`same_visible` against `in.previous_visible`.

- [ ] **Step 4: Adapt the producers (input building only)**

- `strip_reschedule` (`PdfCanvasStrip.cpp:685-705`): read `sv.visible()`, `sv.prefetch()`,
  `sv.retain()` into `StripRange` locals; `in.visible = to_set(v)` (likewise prefetch, retain);
  `in.travel = inferred_travel(v, p)`; `in.previous_visible = set.previous_visible`; after the
  pass `set.previous_visible = in.visible`. `clear()` resets it to `StripPageSet{}`.
- `test_strip_schedule.cpp`'s `input(v, p, retain)`: the same `to_set` and `inferred_travel`;
  every `X.previous_first_visible = a; X.previous_last_visible = b;` pair becomes
  `X.previous_visible = to_set({a, b});`. So `"travelling up, the nearest prefetch page goes
  first"` (`:475`) passes with no edit to its body.
- `test_strip_schedule_engine.cpp`'s `make_input`: the same, with
  `in.previous_visible = to_set(previous_v)`.

- [ ] **Step 5: Run the suites**

Run: `build\tests\Release\litepdf_unit_tests.exe "[strip]"`, then the canvas rig suites
`build\tests\Release\litepdf_unit_tests.exe "[canvas]"` (218 `[ui][canvas]` cases and the
`[canvas][rotation]` ones).
Expected: PASS. Then
`git diff -U0 origin/main -- tests/unit/test_strip_schedule.cpp tests/unit/test_strip_schedule_engine.cpp`
shows only input-building lines and the new cases: no `CHECK`/`REQUIRE` line of an existing case
changed.

- [ ] **Step 6: Mutation — travel must be read**

Three mutants, one at a time, each restored with the Edit tool before the next: replace
`in.travel == StripTravel::Up` in the submit loop with (a) `false`, (b) `true`, (c)
`p.pages.back() < v.pages.front()` (the old inference on sets, guarded for empty V). Each must
make the split-set test FAIL; (a) also `"travelling up, the nearest prefetch page goes first"`.
Restore, rebuild, PASS.

- [ ] **Step 7: Commit**

`git add src/ui/detail/StripSchedule.hpp src/ui/PdfCanvasImpl.hpp src/ui/PdfCanvasStrip.cpp tests/unit/test_strip_schedule.cpp tests/unit/test_strip_schedule_engine.cpp`
`git commit -m "refactor(strip): page sets and explicit travel in the strip scheduler (#167)"`

### Task 4: Whole-suite check and the PR

**Files:** none new.

- [ ] **Step 1: Full suite, serial, from PowerShell**

`ctest -N` gave **1152** on `45a808a` (main `e556a7d` plus docs). Now run the CI command,
serially, from PowerShell:
`& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir build -C Release --output-on-failure`
(running the exe directly is not the CI path: memory `reference_litepdf_ctest_ascii_test_names`).
Expected: every test passes; the count is 1152 plus this plan's new cases.

- [ ] **Step 2: Neutrality check on the diff**

`git diff origin/main --stat` lists only `StripLayout.hpp`, `StripSchedule.hpp`,
`PdfCanvasImpl.hpp`, `PdfCanvasStrip.cpp`, the three test files and `tests/CMakeLists.txt` (plus
the spec and this plan). No production caller passes a column count (`rg "StripLayout\(" src` shows two-argument calls
only); the three-argument calls are in `test_strip_layout_rows.cpp`. No CHANGELOG line: nothing a user can
see changes (spec §7 PR 1, "No").

- [ ] **Step 3: PR**

Push the branch and open the PR "Two-column strip (#167) PR 1/4: row model and page sets,
behaviour unchanged". The body says PR 1 of 4, refers to #167 without a closing keyword (the
issue closes with PR 4), and states the signature change (spec §4.5): `ScheduleInput.visible/prefetch/retain` are now
`StripPageSet`, `previous_first_visible`/`previous_last_visible` became `previous_visible`, and
`travel` is new; tests changed only how they build the input. CI (`build-windows`: ctest + `smoke-test.ps1 -ExpectDev`) is the smoke
check: PR 1 touches no UI path a smoke row could see differently. Then the PR-merge gate (Full:
the strip scheduler is ② cache correctness).
