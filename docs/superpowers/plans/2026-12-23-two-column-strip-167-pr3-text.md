# Two-column strip (#167) PR 3 — text slot and selection, rig only — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give the two-column strip every text feature the one-column strip has: prefetched text for
both pages of the current row, and selection whose extent follows the pointer across both columns.

**Architecture:** `DocumentView`'s one-page text slot holds up to the current row's two pages while
`two_column()` is true. The render worker compares `text_wanted` with a row key and reports a
skipped text build back to the canvas, which asks again. `StripViewport` gains an extent rule that
picks a row by y and then a page by x among the pages on screen. One column keeps today's paths.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, Win32 + Direct2D (canvas rig only).

**Spec:** `docs/superpowers/specs/2026-12-12-two-column-strip-167-design.md` §4.10, §4.11, §5.3 and
the PR 3 mutants of §5.6, **as amended with this plan** (see "Spec amendments"). Not here: the
mode, menu, preference and strip → strip carry (§4.1, §4.8, PR 4).

**Base:** `origin/main` at `5b51556`. Anchors below are that commit's.

## Spec amendments made with this plan

§4.10's drop rules (`bb42171`, `c6361b5`) had no review after they were written. Checked against
the code for this plan, they needed the first change below.

- **A1 — a drop means "skipped", never "failed".** The spec called `on_text_dropped` for a build that
  yields no text and for a refused gate too, and had the handler ask again at once. A page whose
  text never builds would then be rebuilt at message speed for as long as its row is current. Now
  only skips drop: the cancel exits and skip rules 2–4, before or after the build. A failed render,
  a refused gate and a build that yields no text send nothing: the page stays pending until its row
  changes, as in one column today, and a press builds it synchronously.
- **A2 — one column attaches no drop callback**, so it posts no new message.
- **A3 — Select All follows #258**: the whole document, in two columns as in one.
- **A4 — only a current-row page can carry text in two columns.** The view refuses the text part of a
  request for any other page, so nothing overwrites the row key.
- **A5 — accepted cost.** Turning Two-Page on in a strip tab calls `set_dual_page(true)` before
  `set_continuous(false)`, so `two_column()` is true between the two calls and the slot empties. In
  the app today that is one text rebuild on the way back from the spread.
- **A6 — accepted cost.** A page's text can be built twice in two columns: a press builds it while
  its request is still in flight and the other page keeps the key wanted, or a zoom step submits the
  page's P0 again. The second handle is dropped or never replaces the first; the state stays right.
- **A7 — an epoch bump forgets the row's requests.** `set_view` and `switch_layout` bump
  `view_epoch`, so texts and drops still queued are ignored, but the view would keep their pages
  pending. A right page that comes back only through a P1 would then get no text until its row
  changed. In two columns both now forget the incoming view's requests; the slot is kept.
- **A8 — accepted residuals.** A press builds the text synchronously in each. (a) A text or drop whose
  `PostMessageW` fails on a live window leaves its page pending until the row changes; the strip's
  render completions are lost the same way today. (b) A drop handled after its page left L1 asks for
  nothing (`request_text` needs L1), as in one column.
- **A9 — in two columns only `request_page_render` carries text.** `request_render_with_prefetch` is
  the paged layouts' call and has no drop callback, so there it submits without text; otherwise a
  skipped build would stay pending with nothing to clear it.

## Global Constraints

- **Build Release only**, from PowerShell at the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`.
  Commit with `git add <paths>`: `third_party/mupdf` is a junction.
- **Every "Run" builds first**, and the build's exit code is read before the test's.
- **Run tests from PowerShell:** `build\tests\Release\litepdf_unit_tests.exe "<filter>"`. A comma in
  a test name is escaped `\,`.
- **One column is unchanged.** Existing tests keep their expected values. The only edits allowed in
  existing test cases are `pending_text_page() == p` → `text_pending_for(p)`,
  `pending_text_page() == -1` → `text_wanted_key() == -1`, and
  `text_on_p0 == 3` / `== -1` → `std::vector<int>{3}` / `.empty()`. Anything else failing is a stop.
- **The app still builds one column.** `git grep -n "switch_layout(" -- src` keeps its literal `1`.
- The worker reads `text_wanted` only; the slots and `text_pending` are UI thread only.
- Never store text in L2, never replace a handle in the slot, never cancel a P0 for its text (#98).
- Test names are ASCII with a subsystem prefix. Comments and identifiers are English.
- Mutants follow skill `mutation-test-hygiene`; restore with a fresh mtime or MSBuild skips the
  rebuild.

## Review Focus

1. **A page whose text never builds.** The app must not loop. Task 1 ("a build without text sends no
   drop").
2. **Scrolling fast through rows while text is in flight.** A late text or drop from the old row
   changes nothing in the new one. Task 2 ("a row change forgets the row's requests").
3. **A press on the right-hand page.** It shares the prefetched text, with no pause. Task 4.
4. **A drag past the left edge while the left column is scrolled off.** The extent stays on a page
   the reader can see. Task 5.
5. **Leaving two columns, or switching tabs, with a text or drop still queued.** Its epoch is old, so
   it is ignored, and the page is asked for again on return. Task 4.

---

### Task 1: The worker's row key and drop notice

**Files:**
- Modify: `src/core/RenderEngine.hpp` (`RenderRequest`, after `text_wanted`)
- Modify: `src/core/RenderEngine.cpp` (`maybe_deliver_text`, `worker_loop`)
- Test: `tests/unit/test_text_prefetch_engine.cpp`, `tests/unit/test_shared_document.cpp`

**Interfaces — produces**, in `RenderRequest`:
- `int text_key = -1;` — what `text_wanted` must hold; -1 means `page_num`.
- `std::uint64_t text_serial = 0;`
- `std::function<void(std::uint64_t)> on_text_dropped;` — called on the worker with `text_serial`,
  after `on_complete`, at most once, and never when `on_text` was called. It is not synchronised with
  `begin_shutdown()`: like `on_text`, one that passed the `stopping` check may still start just after
  that returns. The engine's join bounds it, and it posts two scalars.

- [ ] **Step 1: Write the failing tests.** Give `Probe` a `drops` vector guarded by a mutex and an
  `on_text_dropped()` factory. All use one worker and the file's latch and P1-sentinel harness.
  - `RenderEngine builds text for either page of the wanted row`: pages 3 and 4, both
    `text_key = 3`, `wanted = 3`, submitted one after the other's text arrives → both deliver, with
    `page()` 3 and 4, and no drops.
  - `RenderEngine reports a skipped text build once`, one SECTION per exit, each expecting
    `drops == {7}` for `text_serial = 7` and `text_calls == 0`: cancelled before submit; cancelled
    while parked; `wanted` set to -1 while parked; a newer P0 queued while parked; an L1 hit
    (warmed `PageCache`) parked in `on_complete` and then cancelled.
  - `RenderEngine a build without text sends no drop`: put a pixmap in a `PageCache` under a page
    number past the end, request that page, scale and polarity with text → the L1 hit delivers it,
    `text_builds_started() == 1`, `text_calls == 0`, `drops` empty.
  - `RenderEngine a failed render sends no drop`: a page past the end, no cache → `completions == 1`,
    `text_builds_started() == 0`, `drops` empty.
  - `SharedDocument: a cancel past the gate drops the text once`, in `test_shared_document.cpp` with
    its `Parker` (`:241-284`; FB2, one worker, no cache): park 1 is after the display list, park 2
    after the text build. SECTIONs: cancel at park 1 (checkpoint B) → `drops == {7}`, no text, null
    pixmap; cancel at park 2, and `wanted = -1` at park 2 (the check after the build) →
    `drops == {7}`, no text, non-null pixmap.
  - `RenderEngine sends no drop once shutdown has begun`: the parked request A and a queued
    cancelled request B, both with text; `begin_shutdown()`; release → both `drops` empty.
  - `RenderEngine sends no drop with delivered text`: → `text_calls == 1`, `drops` empty.

  Checkpoint C and the L1 path's late cancel have no seam to park at: they are covered by reading
  only. The late cancel calls no `on_complete` today, and still does not.
- [ ] **Step 2: Build; expect a compile failure** on the three new members.
- [ ] **Step 3: Implement.** `maybe_deliver_text` returns `bool`: true when a skip rule (2, 3 or 4)
  ended it, before or after the build; false when it delivered, when `stopping`, when the gate
  refused, or when the built text is invalid. Rule 2 compares with
  `req.text_key >= 0 ? req.text_key : req.page_num`. Add
  `static void notify_text_dropped(Impl*, const RenderRequest&)`: returns unless both `on_text` and
  `on_text_dropped` are set; reads `stopping` under `mtx` and returns if set; calls the callback
  outside the lock. Call it at checkpoints A, B and C after `on_complete`, at the L1 path's late
  cancel, and wherever `maybe_deliver_text` returns true. Document the skip/failure split (A1) at
  the member.
- [ ] **Step 4: Run** `"[text_prefetch]"`, `"[core][shared]"`: PASS.
- [ ] **Step 5: Mutants**, one at a time: true for an invalid build → "a build without text"; a drop
  after a null pixmap → "a failed render"; no notice at checkpoint B, and false from the check after
  the build → their sections of "a cancel past the gate".
- [ ] **Step 6: Commit** `feat(render): row key and drop notice for prefetched text (#167)`.

---

### Task 2: The row-wide text slot

**Files:**
- Modify: `src/core/DocumentView.hpp`, `src/core/DocumentView.cpp`
- Modify: `src/ui/PdfCanvasStrip.cpp:584`, `:968` (`pending_text_page() == p` → `text_pending_for(p)`)
- Test: `tests/unit/test_text_prefetch_view.cpp`

**Interfaces:**
- Consumes: Task 1's three members.
- Produces, on `DocumentView`:
  - `bool two_column() const noexcept;` — `dual_page && continuous`.
  - `std::vector<int> current_row() const;` — two columns: the current page's row, ascending, one or
    two pages; one column: the current page alone.
  - `bool text_pending_for(int page) const noexcept;` — replaces `pending_text_page()`.
  - `int text_wanted_key() const noexcept;` — test observability.
  - `std::optional<int> text_dropped(std::uint64_t serial);` — forgets the pending page this serial
    entered and returns it; `nullopt`, and no change, for any other serial.
  - `void forget_row_text_requests();` — two columns: `forget_text_requests()` (A7), the slot kept;
    one column: nothing.
  - `using TextDroppedCb = std::function<void(std::uint64_t)>;` and a last parameter
    `TextDroppedCb on_text_dropped = {}` on `request_page_render`.

- [ ] **Step 1: Write the failing tests** on `selection.pdf` (8 pages: rows (0), (1,2), (3,4), (5,6),
  (7)), with a `two_column_view` helper that sets the viewport, `set_dual_page(true)`,
  `set_continuous(true)` and a page. A request whose text must not arrive passes an already-set
  cancel flag. Every request with text goes through `request_page_render` and passes both a `TextCb`
  and a drop callback (A9), one-column cases included. Texts come from `view.document().text_page(p)`.
  - `DocumentView two-column: the slot holds both pages of the row`: at page 1, request 1 then 2;
    key is 1; `offer_text(1)` → key still 1, `has_text_for(1)`, `text_pending_for(1)` false and
    `(2)` true; `offer_text(2)` → key -1, both held; `text_for(1)` and `text_for(2)` leave
    `sync_text_builds()` unchanged.
  - `DocumentView two-column: text_for fills the row and keeps the other page wanted`: request 1 and
    2; `text_for(2)` builds once → `(2)` held, key 1, `text_pending_for(1)` true.
  - `DocumentView two-column: crossing the spine keeps the text`: both held at page 1;
    `set_current_page(2)` → both held; `set_current_page(3)` → neither.
  - `DocumentView two-column: a row change forgets the row's requests`: request 2 at page 1, keep its
    serial; `set_current_page(3)` → `text_pending_for(2)` false, key -1; `text_dropped(serial)` is
    `nullopt`; `offer_text(2)` is not kept.
  - `DocumentView two-column: a drop forgets only its own request`: request 2 twice, serials s1, s2;
    `text_dropped(s1)` → `nullopt`, still pending; `text_dropped(s2)` → 2, not pending; a second
    `text_dropped(s2)` → `nullopt`.
  - `DocumentView two-column: a page outside the row carries no text`: at page 1, request 5 with
    text → key -1, `text_pending_for(5)` false.
  - `DocumentView two-column: leaving empties the slot`: SECTIONs `set_dual_page(false)` and
    `set_continuous(false)`: with 1 held and 2 pending → neither held, neither pending, key -1.
  - `DocumentView two-column: a row of one page completes alone`: pages 0 and 7: one `offer_text` →
    key -1; `current_row()` is `{0}` / `{7}`.
  - `DocumentView two-column: forgetting the row's requests keeps the slot`: 1 held, 2 pending;
    `forget_row_text_requests()` → 1 held, `text_pending_for(2)` false, key -1. In one column with
    page 0 pending it changes nothing.
  - `DocumentView one column: the last text request is the pending one` (a view with
    `num_workers = 1`, so the sentinel orders after both requests): request 0 then 1 at page 0 →
    `text_pending_for(0)` false, `(1)` true; `text_dropped(n)` for n in 0..3 → `nullopt`, `(1)` still
    true; the engine never calls the drop callback (A2: both requests cancelled, a P1 sentinel
    rendered, the callback's counter 0).
  - `DocumentView two-column: setting two-page again keeps the requests`: 1 held, 2 pending;
    `set_dual_page(true)` → 1 held, `text_pending_for(2)` true, key 1.
  - `DocumentView two-column: the paged submit carries no text`: `request_render_with_prefetch(1, ...)`
    with a text callback → `text_pending_for(1)` false, key -1.
  - `DocumentView two-column: the prefetch gate is open`: `wants_text_prefetch(1)` true in two
    columns, false in the paged spread.
  Convert the `pending_text_page()` assertions per Global Constraints.
- [ ] **Step 2: Build; expect a compile failure.**
- [ ] **Step 3: Implement.** In `Impl`: `std::array<Document::TextPage, 2> text_slots`,
  `std::map<int, std::uint64_t> text_pending`, `std::uint64_t next_text_serial = 0`, and helpers:
  - `row_key(page)` = `dual_page_compute_left` in two columns, else `page`;
  - `forget_text_requests()` = key -1 and `text_pending.clear()`; `drop_text()` = that plus both slots
    emptied;
  - `keep_text(TextPage)` = store in the empty slot, erase the page from `text_pending`, and
    `forget_text_requests()` once every page of `current_row()` is held;
  - `attach_text(RenderRequest&, page, TextCb, TextDroppedCb)`, used by both submit paths: one column
    is today's code (store `page`, no `text_key`, serial or drop callback); two columns return
    if there is no drop callback (A9) or the page is not in `current_row()`; else they store the row
    key, set `text_key`, take `++next_text_serial`, record it for the page and attach the drop callback.

  `set_current_page` calls `drop_text()` when `row_key` changes (one column: whenever the page
  changes, as today). `set_dual_page` and `set_continuous` compare `two_column()` before and after
  and call `drop_text()` on a change; `set_dual_page(true)` keeps its
  `forget_text_requests()`, except when `two_column()` was already true: nothing changed then, and
  forgetting would strand the row's text. `offer_text` and the filling branch of `text_for` accept
  any page of `current_row()` not already held. `wants_text_prefetch` is
  `(!dual_page || two_column()) && !has_text_for(page)`. Update the "at most one text page"
  comments.
- [ ] **Step 4: Run** `"[text_prefetch]"`, `"[core][view]"`, `"[canvas]"`: PASS.
- [ ] **Step 5: Mutants**, each killed by the named test: the slot emptied on every page change
  (crossing the spine); key reset after one page (the slot holds both pages); the pending check by
  row key (the slot holds both pages); `text_pending` not cleared on a row change (a row change
  forgets); requests forgotten when two-page is set again (setting two-page again); the slot kept on
  leaving (leaving empties); the set used in one column (one column: the
  last text request).
- [ ] **Step 6: Commit** `feat(core): row-wide text slot for the two-column strip (#167)`.

---

### Task 3: Scheduler text pages and per-page text requests

**Files:**
- Modify: `src/ui/detail/StripSchedule.hpp` (`ScheduleInput`, `SchedulePlan`, `run_pass`,
  `request_text`, `clear`, `text_flag_`)
- Test: `tests/unit/test_strip_schedule.cpp`

**Interfaces — produces:**
- `std::vector<int> ScheduleInput::text_row;` — two columns: the current row's pages; empty in one.
- `std::vector<int> SchedulePlan::text_on_p0;` — was `int`. The pages of `submit_p0`, in its order,
  that are in `text_row`; with `text_row` empty, `visible_by_area.front()` if it is in `submit_p0`.
- `bool request_text(int page, bool slot_has_text, bool text_pending, bool l1_contains, Submitter& out, const std::vector<int>& row = {});`
  — cancels the page's own earlier text-only request and those of pages not in `row`.
- `bool has_text_request(int page) const;` — a text-only request is on record. Test observability.

- [ ] **Step 1: Write the failing tests.**
  - `StripSchedule: both pages of the row carry text`: V {1,2,3,4}, `visible_by_area` {2,1,3,4},
    `text_row` {1,2} → `text_on_p0 == {2,1}`; `with_text` on those two only.
  - `StripSchedule: a row page that needs no render carries no text`: page 1 Ready, `text_row` {1,2} →
    `text_on_p0 == {2}`.
  - `StripSchedule: text requests of one row do not cancel each other`: row {1,2}: request 1, then
    2 → neither flag set; request 2 again → 2's first flag set, 1's not; row {3,4}: request 3 →
    1's and 2's flags set; `clear()` → 3's flag set and `has_text_request(3)` false.
- [ ] **Step 2: Build; expect a compile failure.**
- [ ] **Step 3: Implement**, with `std::map<int, std::shared_ptr<std::atomic<bool>>> text_flags_`
  replacing `text_flag_`. A cancelled entry is erased. An empty `row` cancels every earlier request,
  which is today's rule.
- [ ] **Step 4: Run** `"[strip]"`: PASS, `StripSchedule: a text request goes out only for a page still
  in L1` unedited.
- [ ] **Step 5: Commit** `feat(strip): text for every page of the current row (#167)`.

---

### Task 4: Canvas wiring

**Files:**
- Modify: `src/ui/PdfCanvas.hpp` (message constant beside `WM_USER_STRIP_DONE`, private helper, and
  the reserved range in the comment at `:52`),
  `src/ui/PdfCanvas.cpp` (window procedure, beside `WM_USER_TEXT_READY`; `set_view`)
- Modify: `src/ui/PdfCanvasStrip.cpp` (`Submitter::submit`, `strip_after_change`, `strip_reschedule`,
  `strip_on_done`, `switch_layout`)
- Modify: `src/ui/MainWindow.cpp:68-69` (reserved range is now +3 to +7), `:1121` (comment: PR 4
  wires 2)
- Modify: `tests/unit/CanvasRig.hpp`; Create: `tests/unit/test_canvas_two_column_text.cpp`, added to
  `tests/CMakeLists.txt` after `test_canvas_two_column_strip.cpp`

**Interfaces:**
- Consumes: Tasks 1–3.
- Produces: `inline constexpr UINT WM_USER_TEXT_DROPPED = WM_USER + 7;` — WPARAM = the serial,
  LPARAM = the epoch, no heap payload (`static_assert(sizeof(WPARAM) >= sizeof(std::uint64_t))`).
  `void PdfCanvas::strip_request_text(int page);` — `request_text` for one page with the view's
  answers and, in two columns, `current_row()` as `row`.
  Rig: `land_text(std::vector<int> pages)` dispatches the canvas's strip-done, text-ready and
  text-dropped messages until the view holds every page's text (20 s bound, like
  `land_strip_until`); `Access::strip_text_requested(c, page)`.

- [ ] **Step 1: Write the failing tests** (tags `[ui][canvas][strip]`, `strip-1000.pdf`, zoom 0.4).
  Unless stated, call `view().set_current_page(1)` **before** `enter_two_column_strip()`, so row 1 is
  current in the first pass and both its P0s carry text. Entering at page 0 and navigating to 1
  sends row 1's P0s without text, and the completion hook then makes the text-only requests.
  - `PdfCanvas two-column: a press on either page of the row builds nothing`: `land_text({1, 2})`;
    press and release on page 2's middle, then page 1's → `sync_text_builds()` unchanged.
  - `PdfCanvas two-column: a dropped text is asked for again at once`: `land_strip(1)` and
    `land_strip(2)` (text messages stay queued); REQUIRE `!strip_text_requested(c, 2)` and
    `l1_contains(2)`. Submit page 2 through `view().request_page_render` with a set cancel flag, a
    no-op `TextCb` (without one the request carries no text and never drops) and a drop callback that
    fulfils a promise with the serial; wait for it at most 10 s. `SendMessageW(WM_USER_TEXT_DROPPED,
    serial, render_epoch())` → `strip_text_requested(c, 2)` and `text_pending_for(2)`.
  - `PdfCanvas two-column: a stale drop asks for nothing`: the same set-up, SECTIONs `serial + 1000`
    and `render_epoch() - 1` → `strip_text_requested(c, 2)` false, `text_pending_for(2)` true.
  - `PdfCanvas two-column: a row reached after its renders were sent still gets its text`: enter at
    page 0, `strip_navigate(1)` → `land_text({1, 2})` succeeds and a press on page 2 builds nothing.
  - `PdfCanvas two-column: crossing the spine keeps the row's text`: zoom 2.0; `land_text({1})`;
    `Access::pan_by(c, -1e6f, 0)` → REQUIRE the view's current page is 2; `has_text_for(1)`;
    `land_text({1, 2})`.
  - `PdfCanvas two-column: leaving for one column asks for the current page's text once`:
    `land_text({1, 2})`; `view().set_dual_page(false)`; `switch_layout(LayoutKind::Strip, 1, true)`;
    neither page held; `strip_kick(KickReason::Layout)` → `text_pending_for(1)` true and
    `text_pending_for(2)` false; `has_text_for(2)` false. Do not wait for page 1's text: at this zoom
    three pages are visible, rule 3 may skip it, and one column does not ask again.
  - `PdfCanvas two-column: a tab switch forgets the row's requests`: `land_strip(1)`, `land_strip(2)`
    (texts stay queued), REQUIRE `text_pending_for(2)`; `set_view(&second_view(...))`, then
    `set_view(&view())` → `text_pending_for(1)` and `(2)` false; `strip_kick(KickReason::TabSwitch)` →
    `land_text({1, 2})`.
  - `PdfCanvas one column: a text drop message changes nothing`: `enter_strip()`; send serial 1 with
    the live epoch → `text_pending_for(current)` unchanged, `strip_text_requested` false.
- [ ] **Step 2: Build; expect a compile failure.**
- [ ] **Step 3: Implement.** `Submitter::submit` passes a drop callback that posts
  `WM_USER_TEXT_DROPPED` whenever `with_text`. The window procedure ignores a drop whose epoch is not
  `view_epoch` or with no view or no active strip; else, if `text_dropped(serial)` names a page, it
  calls `strip_request_text(page)`. `strip_reschedule` sets `in.text_row = current_row()` in two
  columns only. `strip_after_change`, on a page change, calls `strip_request_text` for the current
  page first, then the row's other page. The completion hook in `strip_on_done` fires when `id.page`
  is in `current_row()`. Where `set_view` (a non-null incoming view, never the outgoing one, which may
  be destroyed) and `switch_layout` bump `view_epoch`, call `forget_row_text_requests()`. The rig
  destructor drains through `WM_USER_TEXT_DROPPED`; its `enter_two_column_strip` comment loses "text prefetch off".
- [ ] **Step 4: Run** `"PdfCanvas two-column:*"`, then `"[canvas]"`: PASS.
- [ ] **Step 5: Mutants:** the drop message ignored; the handler dropping the page without asking
  again → both killed by "a dropped text is asked for again at once". The epoch test removed →
  killed by "a stale drop asks for nothing". `set_view` not forgetting → "a tab switch forgets".
- [ ] **Step 6: Commit** `feat(canvas): prefetch and re-request text for both pages of a row (#167)`.

---

### Task 5: Selection across two columns

**Files:**
- Modify: `src/ui/detail/StripViewport.hpp` (`extent_page_at`; the comment above `visible()`:
  "The pages of the rows on screen vertically; V in one column only")
- Modify: `src/ui/PdfCanvas.cpp:1081` (`strip_extend_to` passes `x_dip`)
- Test: `tests/unit/test_strip_columns.cpp`, `tests/unit/test_canvas_two_column_text.cpp`,
  `tests/unit/test_canvas_two_column_strip.cpp`

**Interfaces — produces:** `std::optional<int> StripViewport::extent_page_at(double x, double y) const;`
One column returns `extent_page_at(y)`, which stays. Two columns, all in viewport DIP (a row's band is
its layout top minus `scroll_y`): clamp x to `[0, vp_w]` and y to
`[0, vp_h]`; among the rows of `on_screen()`, take the one whose band `[top, top + row_height]` is
nearest y, ties to the lower row; among that row's on-screen pages take the one whose
`[r.x, r.x + r.w]` is nearest x, ties to the lower page; `nullopt` when `on_screen()` is empty.

- [ ] **Step 1: Write the failing viewport tests** (`make2`, `[ui][strip]`).
  - `StripColumns: the extent picks the row then the column`: 5 pages 400 x 300, viewport 1000 x 700,
    scroll 0 (spine at 500; row 0 [8, 308], row 1 [316, 616], row 2 [624, 924]): (300, 400) → 1;
    (700, 400) → 2; the spine (499, 400) → 1 and (501, 400) → 2, exactly (500, 400) → 1; the cover
    row's empty column (700, 100) → 0; the gap midpoint (300, 312) → 0; (300, 5000) → 3;
    (-500, 400) → 1. Then `scroll_to(200)` (bands [-192, 108], [116, 416], [424, 724]):
    (300, 450) → 3 and (300, 50) → 0, which document coordinates would get wrong (1 for the first).
  - `StripColumns: the extent never leaves the screen`: 5 pages 1000 wide, heights 600, 1600, 400,
    600, 600, viewport 1000 x 1300, `scroll_to(top(1) + 500)`, `pan_x_by(-1e9)`: REQUIRE
    `on_screen() == {4}`; (500, 0) → 4; (-500, 0) → 4.
  - `StripColumns: the extent has nothing with nothing on screen`: a zero-size viewport → `nullopt`.
  - `StripColumns: one column ignores the extent's x`: for x in {-500, 0, 5000} and y in
    {-30, 50, 112, 400}, `extent_page_at(x, y) == extent_page_at(y)`.
  - `StripColumns: the spine and an empty column are gaps`: the first test's layout:
    `page_at(500, 400)` and `page_at(700, 100)` are `nullopt`; `page_at(700, 400) == 2`.
- [ ] **Step 2: Build; expect a compile failure.** Implement `extent_page_at` and the call site.
- [ ] **Step 3: Write the canvas tests** in `test_canvas_two_column_text.cpp` (`strip-1000.pdf`, zoom
  0.4, tag `[ui][canvas][selection]`). Copy `test_canvas_cross_page_selection.cpp`'s line and press
  helpers into the file's unnamed namespace.
  - `PdfCanvas two-column: a drag down the left column takes the right pages between`: from page 1's
    line start to page 5's line end → committed spans are pages 1..5 and `selection_copy_text()`
    holds the five page lines in page order, joined by CRLF as in the one-column three-page drag
    test. A second drag from page 1's line start to page 4's line end → spans 1..4, extent page 4.
  - `PdfCanvas two-column: a press in the spine or an empty column clears the selection`: commit a
    selection, then press in the spine beside row 1 → no live gesture and no selection; the same in
    the cover row's empty column.
  - `PdfCanvas two-column: auto-scroll carries the extent to a lower row`: press on page 2, hold at
    client height + 40, step the clock 100 ms at a time until the scroll has grown by 330 DIP (at
    most 40 steps, REQUIRE it got there) → after each step the live extent page is in
    `strip_on_screen`, and at the end its row is below the row held right after the arming move,
    which already reaches a lower row. (Task 5's review: "below row 1" passes with a frozen extent.)
  - `PdfCanvas two-column: select all selects the document`: 1000 pages, `whole`, `lo_page() == 0`,
    `hi_page() == 999` (A3).
  - `PdfCanvas two-column: a hit paints on the right page`: `kPairs`, `hits_on_every_page()`,
    navigate to 1, land 1 and 2: the pixel at `hit_at(2, 100)`'s centre in page 2's rect is neither
    `kWhite` nor `kChrome`; 60 pt below it is `kWhite`.
- [ ] **Step 4: Add the owed clockwise test** to `test_canvas_two_column_strip.cpp`:
  `PdfCanvas two-column: a clockwise hit is centred by its turned edges`: `kMarker`, zoom 2.0, two
  columns, navigate to page 1, `rotate(true)`, pan to the right end, REQUIRE page 1 off screen,
  `scroll_into_view(hit_at(1, 300.0f))`. With `Rotation{1}` the turned quad's centre is at
  `vp_w / 2` within 1 DIP, and REQUIRE the pan strictly inside its clamp range. (300 puts the turned
  centre 533 pt from the page's left edge, 309 pt if turned the other way; the unturned edges would
  centre x = 150 pt instead. The first draft's 412 sits at the page's middle, where both turns agree.)
- [ ] **Step 5: Run** `"[strip]"`, `"[canvas]"`: PASS.
- [ ] **Step 6: Mutants:** candidate rows from `visible()` → "the extent never leaves the screen";
  the row's last page always taken → "the extent picks the row then the column"; `strip_extend_to`
  passing 0 for x → the drag test's second drag.
- [ ] **Step 7: Commit** `feat(strip): selection extent across two columns (#167)`.

---

### Task 6: Full run, neutrality and PR

- [ ] **Step 1:** Build all targets, then `ctest --test-dir build -C Release --output-on-failure` from
  PowerShell (serial, or the four strides of memory `project_litepdf_two_column_strip_167` with
  `version_script_selftest` in the foreground). Expected: all pass; the count is the base's plus this
  PR's new cases.
- [ ] **Step 2: Neutrality.** `git diff origin/main -- tests/unit` shows no edit inside an existing
  case beyond Global Constraints' list; `git grep -n "switch_layout(" -- src` still passes `1`.
- [ ] **Step 3:** PR-merge gate (Full), then push and open
  `Two-column strip (#167) PR 3/4: text slot and selection, rig only` (skill
  `github-outward-actions`): PR 3 of 4, no closing keyword, A1–A9 summarised, the app still one
  column. Then `ccd_pr` `get_status` / `bind_pr`.
