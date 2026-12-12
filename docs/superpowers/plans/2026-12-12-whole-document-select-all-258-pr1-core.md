# Whole-document Select All (#258) PR 1 — the core, behaviour unchanged — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Land the data model and the background text extractor that whole-document Select All
needs, with no change a user can see: Select All still selects the current page in both layouts.

**Architecture:**
1. `TextSelection` gains `bool whole` and `complete()`. `span_ends` gives every page of a `whole`
   selection its full bracket. `select_all()` builds through `whole`, still over the current page
   only (spec D2, D5, §3.2).
2. `SearchSession` gains an extractor beside its scan. It has its own dispatcher owner, epoch,
   pending counter and mutex-guarded store, and shares the session's context, document, chapter
   table, `scan_mtx` and share mode. One task per page, in D7's order. Results are pulled with
   `take_extracted()`, and an observer is called after each store (D7-D9, D11, D16, §3.3).
3. `DocumentView` counts selection generations. A bump cancels the extractor, and
   `absorb_extracted()` moves landed spans into the committed selection without a bump (D10).
   Nothing in production calls `start_extraction` yet: PR 2 does.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, MuPDF 1.28.7.

**Spec:** `docs/superpowers/specs/2026-12-10-whole-document-select-all-258-design.md` (gated
at `ccc3064`). This plan is spec §6 item 1: `whole` and `complete()`, `select_all()` through
`whole`, the extractor with the D16 hook and the §3.3 test seam, the `DocumentView` generation and
span insert, and §5.1. No `MainWindow`, no `PendingCopy`, no smoke row, no CHANGELOG line: those
are PR 2.

**Base:** `ccc3064` on `claude/issue-258-90fb50`. Code lines below are at `4e39317` (the spec
commits touch only `docs/`). `origin/main` has since moved to `d4fef95` (#257), which touches only
`MainWindow.*`, the smoke and ux-probe scripts, resources and docs, none of this plan's files.
**Before Task 1:** rebase on `origin/main`, then re-check any cited line with `git grep -n`.

## Global Constraints

- **Build Release only.** Tests link MuPDF's `/MT` static libs; Debug fails with LNK2038. From
  PowerShell at the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
- **Run tests serially, from PowerShell, at the worktree root:**
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>"`, or no argument for all. Never
  `ctest -j` (MruList and ViewPrefs share a registry key).
- **This worktree is already set up:** `third_party\mupdf` is a junction and `build/` is configured
  for it. While the junction exists, commit with `git add <paths>`, never `git commit -a`, and
  diff path-limited (`git diff -- <file>`).
- **Test names are ASCII**, prefixed by subsystem: `SelectionRange ...`, `SearchSession extract
  ...`, `Extraction ...`, `DocumentView ...`, `PdfCanvas ...`.
- **No behaviour change.** Smoke Row 19 must still read one page. No production caller of
  `start_extraction` in this PR.
- **The paint path stays MuPDF-free.** A `PageSpan` is pure data; no `TextPage` handle leaves a
  worker task.
- **Comments and identifiers in English**, citing the spec's decision numbers (`#258 D7`).
- **Fixtures** (all exist):
  - `tests/fixtures/search.pdf`: 7 pages, every page has text.
  - `tests/fixtures/page-size.pdf`: 2 pages, no text on either.
  - `tests/fixtures/damaged-pages-text.pdf`: 8 pages; indices 2, 3, 5, 6 fail to load; each good
    page holds `Damaged fixture page <index + 1>.`.
  - `tests/fixtures/strip-chapters.fb2`: opens with `DocumentShare::Shared`.
  - `tests/fixtures/encrypted-text.pdf`: user password `test`.
  - `tests/fixtures/strip-1000.pdf`: page index i holds `Strip page <i+1> of 1000.`.

## Plan rulings (what the spec leaves to the plan, decided here)

1. **D16's variable is `LITEPDF_EXTRACT_DELAY_MS`.** Plain decimal digits only, clamped to
   `[0, 50]`; anything else is 0. It is read once per process (a function-local static) and
   copied into each session at construction.
2. **The clone-outlives-root check (spec §3.3, §7) is settled by construction.** The worker's
   `TextPage` handle is a local of the task body, so it dies before the task's drain guard
   decrements the pending counter, which `~SearchSession` waits on before it drops the session's
   context; the tab `Document` (the root) outlives the session (`DocumentView.hpp`'s member
   order). No handle reaches a store: only `PageSpan`s do. Task 3 adds a code comment saying so,
   and the in-flight destructor test exercises the path: it blocks in `after_build`, while the
   page's `TextPage` (and its escrow clone) is alive.
3. **Pure helpers get their own header**, `src/core/detail/Extraction.hpp`, header-only:
   D7's order and D16's parser, so both are tested without MuPDF.
4. **The data types live in a new header** `src/core/SelectionExtraction.hpp`, so `DocumentView.hpp`
   can name them without including `SearchSession.hpp`.
5. **A terminal state is reported by exactly one `take_extracted()`.** Later takes report
   `Running` until the next `start_extraction`. PR 2's D12 reads the outcome once.
6. **`start_extraction` with nothing to submit** (a one-page range, or every page is the current
   one) records `Completed` at once and calls no observer: PR 2's `select_all()` drains once
   itself (D6).
7. **A throw inside `start_extraction` is swallowed into `Failed`** (D11): building the order,
   building a task, or `submit`. `start_extraction` takes back the pending count it armed, then
   takes the **same fail path as a worker** (one private helper, `fail_extraction(ep)`): under
   the store mutex, if the epoch is still `ep`, record `Failed` and bump the epoch (so the tasks
   already queued return at their first check) and call the observer once; if a worker already
   failed this generation, the epoch has moved and nothing is recorded or posted. It returns
   normally. PR 2 picks the message text (spec §7).
8. **A `whole` selection's ends carry default points** (`SelPoint{}`). D2: nothing reads them.
9. **The test seam** is one struct of three hooks, set through `SearchSessionTestAccess`:
   `at_delay(page)` runs where the D16 sleep is, after it; `before_build(page)` runs right before
   the page's build; `after_build(page)` runs right after it, while the `TextPage` is alive. Any
   of them may throw: the task's failure path covers them. `SearchSessionTestAccess` moves out of
   `test_search_session.cpp` into `tests/unit/search_session_test_access.hpp`, so two test files
   share one definition of the friend.
10. **Deferred to PR 2's plan:** strip-1000's extraction time, the `IsDialogMessageW` and
    `TranslateAcceleratorW` checks, focus restore, the "spans landed" message number, and the
    throwing-`submit` error text.

## Review Focus

1. **A tab closed while a page build is in flight.** `~SearchSession` must wait for it, then drop
   the context. Task 3's in-flight destructor test.
2. **A find-bar retype during extraction.** Extraction must go on. Task 3's `set_query` test.
3. **An encrypted PDF.** The extractor must read the session's authenticated document (F3), not
   open another. Task 4's password test.
4. **An FB2 tab, and a gate that refuses.** Shared mode builds under one Scan hold; a refused hold
   is an empty page, not a failure. Task 4's FB2 and refused-gate tests.
5. **A one-page document.** Nothing to submit, so the outcome must still be `Completed`. Task 3's
   one-page test.

---

## Task 1: `whole`, `complete()` and `span_ends`'s whole branch

**Files:**
- Modify: `src/core/TextSelection.hpp:46-67` (the struct and its Select All comment)
- Modify: `src/core/SelectionRange.cpp:7-25` (`span_ends`)
- Modify: `src/core/SelectionRange.hpp:20-30` (`span_ends`'s comment)
- Test: `tests/unit/test_selection_range.cpp`

**Interfaces:**
- Produces: `bool TextSelection::whole = false;` and
  `bool TextSelection::complete() const noexcept;` (true iff
  `spans.size() == static_cast<std::size_t>(hi_page() - lo_page() + 1)`, false while either
  end's page is -1).
- Produces: `span_ends` with `whole` set returns `(first, last)` from `text.full_range` for every
  page in range, and false when the page has no text.

- [ ] **Step 1: Write the failing tests** in `test_selection_range.cpp`, next to the existing
  `span_ends` tests (they build `TextPage`s the same way; reuse that file's helpers):
  - `SelectionRange whole gives every page in range its full bracket`: on a three-page range
    `[0, 2]` of `search.pdf` with `whole = true` and default points, `span_ends` returns true on
    pages 0, 1 and 2, and each `SpanEnds` equals that page's `full_range` `(first, last)`. Same
    for a one-page whole selection `[1, 1]`: it gives page 1's full bracket, not the default
    points.
  - `SelectionRange whole on a text-less page has no part`: `page-size.pdf` page 0, whole
    `[0, 1]`: `span_ends` returns false.
  - `SelectionRange whole is checked before the same-page case`: anchor and extent on page 0 with
    points `(1, 1)` and `(2, 2)`, `whole = true`: the result is the full bracket.
  - `SelectionRange complete counts every page in range`:
    ```cpp
    TextSelection s;
    s.anchor.page = 0; s.extent.page = 2; s.whole = true;
    CHECK_FALSE(s.complete());
    s.spans[0]; s.spans[2];
    CHECK_FALSE(s.complete());
    s.spans[1];
    CHECK(s.complete());
    TextSelection empty;                 // pages -1
    CHECK_FALSE(empty.complete());
    ```
  - `SelectionRange a whole range joins its pages in order`: build every page of whole `[0, 2]`
    with `materialize_span(text, ends, Chars, true)`, insert in the order 2, 0, 1; `join_text`
    equals page 0, 1, 2's texts joined by CRLF.

- [ ] **Step 2: Run them and see them fail to compile** (`whole`, `complete` do not exist).
  Run: `build\tests\Release\litepdf_unit_tests.exe "[selection][range]"` after the build.

- [ ] **Step 3: Implement.** Add `whole` after `mode` and `complete()` beside `span()`, with the
  spec §3.2 comments. In `span_ends`, right after the range check:
  `if (sel.whole) return text.full_range(...)` into `out`. Rewrite the header's "Select All is an
  ordinary selection whose points bracket the page's text" sentence: Select All sets `whole`, and
  then the ends' points are ignored (#258 D2). Add the whole case to `SelectionRange.hpp`'s
  `span_ends` comment.

- [ ] **Step 4: Run** `"[selection]"`. Expected: all pass, the old `span_ends` tests included.

- [ ] **Step 5: Commit**
  ```
  git add src/core/TextSelection.hpp src/core/SelectionRange.hpp src/core/SelectionRange.cpp tests/unit/test_selection_range.cpp
  git commit -m "feat: a whole text selection covers every page in its range (#258, PR 1/2)"
  ```

## Task 2: `select_all()` builds through `whole`, still one page

**Files:**
- Modify: `src/ui/PdfCanvas.cpp:801-818` (`select_all`)
- Test: `tests/unit/test_canvas_cross_page_selection.cpp:127-150`

**Interfaces:**
- Consumes: Task 1's `whole`.
- Produces: nothing new. `select_all()` builds `TextSelection{anchor {page, {}}, extent {page, {}},
  Chars, whole = true}` with one span from `page_span(sel, page, text, true)`.

- [ ] **Step 1: Extend the tests.** In `PdfCanvas strip select all selects the current page` add
  `CHECK(sel->whole);`. Add `PdfCanvas single page select all builds a whole current-page
  selection`: `Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);` (not in the strip),
  `select_all()`, then `sel->whole`, `anchor.page == extent.page == rig.view().current_page()`,
  `spans.size() == 1`, `join_text(*sel) == "Strip page 1 of 1000."`. Leave
  `PdfCanvas strip select all on a text-less page makes no selection` as it is: PR 1 keeps the
  early return in both layouts.

- [ ] **Step 2: Run** `"[ui][canvas][selection]"`. Expected: the two `whole` checks fail.

- [ ] **Step 3: Implement.** Keep the `full_range` early return (`PdfCanvas.cpp:807`) for both
  layouts in this PR; build the selection with `whole = true` and default points. Update the
  comment: #258 D2/D3, the strip still builds the current page until PR 2.

- [ ] **Step 4: Run** `"[ui][canvas]"`. Expected: all pass.

- [ ] **Step 5: Commit**
  ```
  git add src/ui/PdfCanvas.cpp tests/unit/test_canvas_cross_page_selection.cpp
  git commit -m "refactor: Select All builds a whole selection of the current page (#258, PR 1/2)"
  ```

## Task 3: The extractor in `SearchSession`: order, store, cancel, destructor

**Files:**
- Create: `src/core/detail/Extraction.hpp` (header-only: D7's order, D16's parser)
- Create: `src/core/SelectionExtraction.hpp` (the data types)
- Modify: `src/core/SearchSession.hpp` (API, seam declaration)
- Modify: `src/core/SearchSession.cpp` (`Impl`, the worker step, `~SearchSession` Steps 1-3)
- Modify: `src/core/detail/TextPageAccess.hpp:1-6` (header comment: SearchSession.cpp includes it too)
- Create: `tests/unit/search_session_test_access.hpp`; modify `tests/unit/test_search_session.cpp:60-69` to include it
- Create: `tests/unit/test_selection_extractor.cpp`; register it in `tests/CMakeLists.txt` after `unit/test_selection_range.cpp`

**Interfaces:**
- Produces, in `src/core/detail/Extraction.hpp` (namespace `litepdf::core::detail`):
  - `inline constexpr int kExtractDelayMaxMs = 50;`
  - `int parse_extract_delay_ms(std::wstring_view value) noexcept;`: plain decimal digits →
    `min(value, 50)`, overflow-safe; empty, a sign, or any other character → 0.
  - `std::vector<int> extraction_order(int lo, int hi, const std::vector<int>& visible, int current);`
    D7: the visible pages in range, in the given order; then `current + 1 .. hi`; then
    `lo .. current - 1`. `current` is never included, and no page twice. If `current` is outside
    `[lo, hi]`, the sweep is `lo .. hi`.
- Produces, in `src/core/SelectionExtraction.hpp` (namespace `litepdf::core`, includes
  `TextSelection.hpp`):
  ```cpp
  enum class ExtractionEnd { Running, Completed, Failed };
  struct ExtractedBatch {
      std::uint64_t generation = 0;                    // the last start_extraction's
      std::vector<std::pair<int, PageSpan>> spans;     // in landing order
      ExtractionEnd end = ExtractionEnd::Running;      // ruling 5: reported once
  };
  ```
- Produces, on `SearchSession` (UI thread unless noted):
  - `void start_extraction(std::uint64_t generation, int lo, int hi, const std::vector<int>& visible, int current);`
  - `void cancel_extraction() noexcept;`
  - `ExtractedBatch take_extracted();`
  - `void set_on_extraction_update(OnUpdate cb);`: called on the worker after each store and
    once for `Failed`, outside the store mutex, like `set_on_update`.
  - a **public** nested `struct ExtractionTestHooks { std::function<void(int)> at_delay;
    std::function<void(int)> before_build; std::function<void(int)> after_build; };`, and three **private** seam members, reached
    via `SearchSessionTestAccess` (`Impl` is defined only in `SearchSession.cpp`, so the friend
    cannot reach it directly): `void set_extraction_hooks(ExtractionTestHooks h);`,
    `void set_extraction_delay(std::chrono::milliseconds d);` and
    `std::mutex& scan_mutex_for_test() noexcept;`. `SearchSession.hpp` gains `<chrono>` and
    `<mutex>`.
- Produces, in `tests/unit/search_session_test_access.hpp` (namespace `litepdf::core`):
  `struct SearchSessionTestAccess` with the existing `set_after_reset_hook`, plus
  `set_extraction_hooks(SearchSession&, SearchSession::ExtractionTestHooks)`,
  `set_extraction_delay(SearchSession&, std::chrono::milliseconds)` and
  `std::mutex& scan_mutex(SearchSession&)`.

- [ ] **Step 1: Write the pure tests** in `test_selection_extractor.cpp` (tag
  `[search][extract]`):
  - `Extraction order puts visible pages first then wraps forward from the current page`:
    `extraction_order(0, 6, {2, 3, 4}, 3) == {2, 4, 5, 6, 0, 1}`.
  - `Extraction order submits each page once`:
    `extraction_order(0, 6, {3, 3, 4, 4, 9, -1}, 3) == {4, 5, 6, 0, 1, 2}`;
    `extraction_order(0, 0, {}, 0).empty()`; `extraction_order(2, 4, {}, 7) == {2, 3, 4}`.
  - `Extraction delay parses digits and clamps to 50`: `""`→0, `"abc"`→0, `"-5"`→0, `"7x"`→0,
    `"20"`→20, `"500"`→50, `"99999999999999999999"`→50.

- [ ] **Step 2: Write the session tests**, on `DeferredDispatcher` unless named. An oracle helper
  `std::string whole_text(const Document& doc, int page)` builds the page with
  `doc.text_page(page)`, `span_ends` on a one-page whole selection, and
  `materialize_span(..., true)`; an empty string when `span_ends` is false. A helper records
  `before_build` pages into a vector.
  - `SearchSession extract builds every other page in D7 order`: `search.pdf`,
    `start_extraction(1, 0, 6, {2, 3, 4}, 3)`; `d.queued() == 6`; `run_all()`; the recorded build
    order is `{2, 4, 5, 6, 0, 1}`; `take_extracted()` has generation 1, six spans whose pages are
    `{2, 4, 5, 6, 0, 1}`, each text equal to `whole_text(doc, page)`, and `end == Completed`; a
    second take has no spans and `end == Running`.
  - `SearchSession extract calls the observer after each store`: count observer calls; after
    `run_all()` the count is 6.
  - `SearchSession extract on a one-page range completes at once`:
    `start_extraction(1, 3, 3, {}, 3)`: `d.queued() == 0`, no observer call, take reports
    `Completed`.
  - `SearchSession extract a new start cancels the previous one`: `start_extraction(1, ...)`,
    run one task, `start_extraction(2, 0, 6, {}, 0)`: the generation-1 tasks were discarded
    (only six tasks still queued), and after `run_all()` the take has generation 2 and six spans,
    none from generation 1.
  - `SearchSession extract survives a find-bar query change` (D8 regression guard):
    `start_extraction(1, 0, 6, {}, 0)`, then `set_query(L"Lorem", {})`, `run_all()`: the take has
    six spans and `Completed`, and `hit_count() == 15`. The session is then destroyed through a
    copy of `test_search_session.cpp`'s `destroyed_within` (`:766-785`, 5 s), and the test checks
    it returned: under Task 7's mutation 1 the destructor would otherwise spin and hang the run.
  - `SearchSession extract cancel discards and stores nothing`: start, `cancel_extraction()`,
    `d.queued() == 0`, `run_all()`, take has no spans and `Running`; no observer call.
  - `SearchSession extract a stale task stores nothing`: start generation 1; set `before_build` to
    call `start_extraction(2, 0, 6, {}, 0)` the first time it fires; run task 0: the take after it
    has generation 2 and no span. The re-check under the store mutex is what drops it: the hook
    fires after check #1b. A second case makes the hook start generation 2 and then throw
    `std::bad_alloc`: the take has generation 2, no span and `end == Running`, not `Failed`.
  - `SearchSession extract destructor discards queued tasks`: `ThreadPoolDispatcher pool(1)` with
    a gate task of another owner holding the worker (copy the shape of `SearchSession: destructor
    discards queued tasks`); `start_extraction` queues six; destroying the session returns within
    2 s while the gate is shut.
  - `SearchSession extract destructor waits for a build in flight`: `ThreadPoolDispatcher pool(1)`;
    `after_build` (the page's `TextPage` is alive, ruling 2) records `"B"` and waits on a `Gate`;
    once `"B"` is recorded, delete the session
    on another thread; the delete has **not** returned after 200 ms; open the gate; it returns
    within 2 s.
  - `SearchSession extract and search take turns on the pool`: `ThreadPoolDispatcher pool(1)`, a
    gate task of a third owner holds the worker; queue `start_extraction(1, 0, 6, {}, 0)` and
    `set_query(L"Lorem", {})`; record `"x"` in `before_build` and `"s"` in the search observer;
    open the gate; the first four events alternate (`x s x s` or `s x s x`).

- [ ] **Step 3: Move `SearchSessionTestAccess`** into `search_session_test_access.hpp` and include
  it from `test_search_session.cpp`. Add `unit/test_selection_extractor.cpp  # #258` to
  `tests/CMakeLists.txt`. Build: the new tests fail to compile.

- [ ] **Step 4: Implement the headers** (Interfaces above).

- [ ] **Step 5: Implement the extractor in `SearchSession.cpp`.**
  - `Impl` gains `std::shared_ptr<ExtractState> extract` (the dispatcher owner, D8), with
    `std::mutex m`, `std::atomic<std::uint64_t> epoch{0}`, `std::atomic<int> pending{0}`,
    `std::uint64_t generation`, the landed vector, `std::size_t remaining`, `ExtractionEnd end`,
    `bool end_reported`, `OnUpdate on_update`. `Impl` also holds `extract_delay`
    (`std::chrono::milliseconds`, copied at construction from `extract_delay_from_env()`, ruling
    1) and the test hooks. **This task implements `extract_delay_from_env()`** in the anonymous
    namespace: a function-local static that reads `LITEPDF_EXTRACT_DELAY_MS` with
    `GetEnvironmentVariableW` once per process, through `parse_extract_delay_ms`. Task 5 only
    tests it.
  - **The task reads `self->hooks` and `self->extract_delay` when it runs**, not at submit:
    unlike search's by-value captures (`SearchSession.cpp:448`), because several tests install a
    hook after `start_extraction`. Those tests use `DeferredDispatcher`, where the test thread
    runs every task. A test on a real `ThreadPoolDispatcher` installs its hooks **before**
    `start_extraction`, so no worker reads a `std::function` the test thread is writing.
  - `start_extraction`: under `extract->m`, bump the epoch (keep the new value as `ep`), reset
    the store (generation, landed, `remaining = 0`, end `Running`, `end_reported = false`)
    (§3.3). Then `discard(extract)` and take back its count, as `set_query` does
    (`SearchSession.cpp:387-388`). Then, inside one `try`: build `extraction_order`; under
    `extract->m`, if the epoch is still `ep`, set `remaining = order.size()` (end `Completed`
    when it is 0) **before** the first submit (an inline dispatcher runs a task inside
    `submit`); submit one task per page, priority 2, owner `extract`, with search's pending-count
    arm and roll-back around `submit` (`:546-566`). `catch (...)` → `fail_extraction(ep)`
    (ruling 7).
  - `cancel_extraction`: the same bump and reset under `extract->m` (end `Running`), then the
    discard and count take-back inside a `try`/`catch (...)` (noexcept: a discard that throws
    leaves the tasks to their epoch check).
  - The task body, in this order (the order is the spec's, §3.3; keep it):
    ```
    // captured by value: self, xs, ep, page, lo, hi
    Guard guard{xs};                         // first: decrements pending last
    try {                                    // every step below, hooks included (D11)
        if (self->extract_delay > 0ms) sleep_for(self->extract_delay);   // D16: outside every lock
        if (self->hooks.at_delay) self->hooks.at_delay(page);           // marks the D16 point
        if (xs->epoch != ep) return;         // check #1
        TextSelection whole_sel;             // anchor.page = lo, extent.page = hi (default pts,
        whole_sel.anchor.page = lo;          // ruling 8), mode Chars, whole = true
        whole_sel.extent.page = hi;
        whole_sel.mode = SelectMode::Chars;
        whole_sel.whole = true;
        PageSpan span;
        auto build_span = [&](fz_document* d) {   // ruling 2: the handle dies in here
            Document::TextPage text = detail::TextPageAccess::build(
                self->escrow.get(), d, self->chapters.get(), page);
            if (self->hooks.after_build) self->hooks.after_build(page);
            SpanEnds e;
            if (span_ends(whole_sel, page, text, e)) span = materialize_span(text, e, Chars, true);
        };
        {
            lock_guard scan(self->scan_mtx);     // both modes
            if (xs->epoch != ep) return;         // check #1b
            if (self->hooks.before_build) self->hooks.before_build(page);
            if (self->shared) {                  // the Scan hold covers build, span and drop (§3.3)
                try { detail::SharedDocumentAccess::with_document(
                          self->doc, detail::GateClass::Scan, build_span); }
                catch (const std::system_error&) {}  // refused gate: empty span (D11)
            } else {
                build_span(self->sdoc);
            }
        }
        OnUpdate cb;
        {
            lock_guard store(xs->m);
            if (xs->epoch != ep) return;     // check #3 (D11)
            xs->landed.push_back({page, move(span)});
            if (--xs->remaining == 0) xs->end = Completed;
            cb = xs->on_update;
        }
        if (cb) cb();                        // outside the store mutex
    } catch (...) {
        self->fail_extraction(ep);           // ruling 7's helper: epoch-checked, absorbing
    }
    ```
    The exact spellings (`SelectMode`, the `with_document` callback's parameter type, the
    `TextPage` type name) follow the headers; the pseudocode fixes the order, the captures and
    what each scope holds. The store's critical section is the commit point: a post whose store
    committed before a cancel may still arrive after it; the cancel already reset the store, so
    the drain it causes finds nothing (spec D11: nothing is recorded for a cancelled
    generation).
    The handle drop inside the scan scope is ruling 2: add a comment that says why the handle must
    not outlive the task.
  - `take_extracted`: under `extract->m`, move the landed vector out, copy the generation, and
    report `end` when it is not `Running` and `!end_reported`, then set `end_reported`.
  - `~SearchSession`: Step 1 bumps both epochs; Step 2 discards both owners and takes back both
    counts; Step 3 waits for both counters. Rewrite Step 3's comment: with two owners on one tab,
    both pool workers can be on this session, one waiting on `scan_mtx` (R4).
  - Update `TextPageAccess.hpp`'s first comment to name `SearchSession.cpp` as an includer.

- [ ] **Step 6: Run** `"[search]"`. Expected: the new tests and every existing search test pass.

- [ ] **Step 7: Commit**
  ```
  git add src/core/detail/Extraction.hpp src/core/SelectionExtraction.hpp src/core/SearchSession.hpp src/core/SearchSession.cpp src/core/detail/TextPageAccess.hpp tests/unit/search_session_test_access.hpp tests/unit/test_search_session.cpp tests/unit/test_selection_extractor.cpp tests/CMakeLists.txt
  git commit -m "feat: a background text extractor in SearchSession (#258, PR 1/2)"
  ```

## Task 4: Failed, refused gates, FB2 and passwords

**Files:**
- Modify: `src/core/SearchSession.cpp` (only if a test below fails)
- Test: `tests/unit/test_selection_extractor.cpp`

**Interfaces:**
- Consumes: Task 3's API and seam.

- [ ] **Step 1: Write the tests:**
  - `SearchSession extract a failed page build gives an empty span`: `damaged-pages-text.pdf`,
    `start_extraction(1, 0, 7, {}, 0)`, `run_all()`: seven spans; pages 2, 3, 5, 6 have empty
    quads and text; page 1's text is `Damaged fixture page 2.`; `end == Completed`.
  - `SearchSession extract a throw gives Failed and one final post`: `search.pdf`,
    `before_build` throws `std::bad_alloc` on page 4; `start_extraction(1, 0, 6, {}, 0)` (order
    1..6); `run_all()`. The take: spans for pages 1, 2, 3 only, `end == Failed`; the observer ran
    4 times (three stores, one Failed); a second take reports `Running`.
  - `SearchSession extract Failed is absorbing`: same set-up; the recorded build order stops at
    page 4 (pages 5 and 6 never reach `before_build`) and no take ever reports `Completed`.
  - `SearchSession extract a throwing submit gives Failed`: a local `FailOnSubmit` dispatcher
    (anonymous namespace; throws `std::bad_alloc` on its third `submit`, runs the others
    inline): `start_extraction` returns normally; the take reports `Failed` and holds the two
    spans that ran; the observer ran 3 times (two stores, one Failed); destroying the session
    returns (the pending count was taken back).
  - `SearchSession extract a worker failure then a throwing submit fails once`: the same
    dispatcher; `before_build` throws `std::bad_alloc` on the first page, so the first inline task
    records `Failed`; the third `submit` then throws. The observer ran exactly once; the first
    take reports `Failed` with no span; a second take reports `Running`.
  - `SearchSession extract a throwing hook at the delay point gives Failed`: `at_delay` throws
    `std::bad_alloc` on the first task; `run(0)`: one observer call; the take reports `Failed`.
  - `SearchSession extract a refused Scan gate gives an empty span`: `strip-chapters.fb2` with
    `DocumentShare::Shared`; queue page 1 with `start_extraction(1, 0, 1, {}, 0)`; run that task
    inside `SharedDocumentAccess::with_document(doc, GateClass::Foreground, ...)` on the test
    thread, so the Scan acquire is re-entrant and throws `std::system_error`. The take has page 1
    with an empty span and `end == Completed`, not `Failed`.
  - `SearchSession extract builds FB2 pages under the shared gate`: same fixture,
    `start_extraction(1, 0, n - 1, {}, 0)`; `run_all()`; every span's text equals the oracle's
    (the oracle reads through `doc.text_page`); `documents_opened() == 0`.
  - `SearchSession extract reads an encrypted PDF with the session's password`:
    `encrypted-text.pdf` (one page: `/Count 1`) authenticated with `"test"`,
    `SearchSession s(doc, d, std::string_view{"test"})`; `start_extraction(1, 0, 0, {}, -1)` (a
    current page outside the range, so page 0 is submitted: `d.queued() == 1`); after `run_all()`
    the take has one span, page 0, whose text contains `ENCRYPTED`. A session reading an
    unauthenticated document would build an empty page.

- [ ] **Step 2: Run** `"[search][extract]"`. Expected: pass if Task 3 followed the task body; fix
  the body where one fails.

- [ ] **Step 3: Commit**
  ```
  git add tests/unit/test_selection_extractor.cpp src/core/SearchSession.cpp
  git commit -m "test: extractor failure, refused gate, FB2 and password cases (#258, PR 1/2)"
  ```

## Task 5: The D16 delay

**Files:**
- Modify: `src/core/SearchSession.cpp` (only if a test below fails)
- Test: `tests/unit/test_selection_extractor.cpp`

**Interfaces:**
- Consumes: Task 3's `extract_delay_from_env()` (the only implementation of the env read),
  `SearchSessionTestAccess::set_extraction_delay`, `scan_mutex`.

- [ ] **Step 1: Write the tests:**
  - `SearchSession extract sleeps before the epoch check and outside the locks`:
    `set_extraction_delay(s, 1ms)`; `at_delay` checks the scan mutex is free **from another
    thread** (`std::async(std::launch::async, [&] { if (!scan_mutex(s).try_lock()) return false;
    scan_mutex(s).unlock(); return true; }).get()` is true: a `try_lock` by the owning thread
    would be undefined) and calls `s.cancel_extraction()`; `before_build` records. After `run(0)`, nothing
    was built and the take has no span.
  - `SearchSession extract a selection superseded during the delay builds nothing`:
    `start_extraction(1, 0, 6, {}, 0)`; `at_delay` calls `start_extraction(2, 0, 6, {}, 0)` the
    first time it fires; `run(0)` (the generation-1 task for page 1): `before_build` recorded
    nothing, and the take holds generation 2 with no span.

- [ ] **Step 2: Run** `"[search][extract]"`. Expected: pass if Task 3 followed the task body.

- [ ] **Step 3: Check by hand** that the env value reaches a session (a read-once static cannot be
  reset inside one test process). From PowerShell:
  `$env:LITEPDF_EXTRACT_DELAY_MS = '30'`, then
  `build\tests\Release\litepdf_unit_tests.exe "SearchSession extract builds every other page in D7 order" --durations yes`.
  Expected: it passes and takes at least 180 ms (6 pages x 30 ms). Then
  `Remove-Item Env:LITEPDF_EXTRACT_DELAY_MS` and run it again: well under 180 ms.

- [ ] **Step 4: Commit**
  ```
  git add src/core/SearchSession.cpp tests/unit/test_selection_extractor.cpp
  git commit -m "feat: LITEPDF_EXTRACT_DELAY_MS slows each extracted page for the smoke (#258, PR 1/2)"
  ```

## Task 6: `DocumentView`: the selection generation, cancel on bump, absorb

**Files:**
- Modify: `src/core/DocumentView.hpp:252-261`, `src/core/DocumentView.cpp:523-533`
- Test: `tests/unit/test_document_view.cpp` (add includes `search_test_kit.hpp` and
  `search_session_test_access.hpp`; tag the new tests `[core][view]`)

**Interfaces:**
- Consumes: Task 3's `SearchSession` API, `SelectionExtraction.hpp`.
- Produces, on `DocumentView` (UI thread):
  - `std::uint64_t selection_generation() const noexcept;`: 0 at construction.
  - `set_selection` and `clear_selection` bump it (always, `clear_selection` on an empty
    selection too), then call `search().cancel_extraction()` (D10). `clear_selection` stays
    `noexcept`.
  - `void start_extraction(const std::vector<int>& visible_pages);`: no-op unless the
    selection has a value and `whole`; otherwise
    `search().start_extraction(selection_generation(), lo, hi, visible_pages, current_page())`.
  - `struct AbsorbResult { std::vector<int> pages; ExtractionEnd end = ExtractionEnd::Running; };`
    and `AbsorbResult absorb_extracted();`: takes a batch; when the selection has a value and
    the batch's generation equals `selection_generation()`, `try_emplace`s each span (an entry
    already there, the synchronously built current page, is kept) and returns the pages
    inserted and the batch's `end`; otherwise returns no pages and `Running`. It never bumps the
    generation.

- [ ] **Step 1: Write the tests** (on a `DeferredDispatcher` view of `search.pdf`; the view's
  constructor takes the dispatcher):
  - `DocumentView set and clear selection bump the generation`: 0, then 1 after
    `set_selection`, 2 after `clear_selection`, 3 after a second `clear_selection`.
  - `DocumentView absorbing spans keeps the generation`: a whole `[0, 6]` selection with page
    0's span set (the current page, built synchronously in PR 2); `start_extraction({})`;
    `run_all()`; `absorb_extracted()` returns pages `{1, 2, 3, 4, 5, 6}` and `Completed`; the
    generation is unchanged; `selection()->complete()`.
  - `DocumentView a selection change alone cancels extraction` (D10, the §5.5 kill test):
    `start_extraction({})`, then `set_selection` of a one-page non-whole selection with **no**
    new start: the dispatcher holds no queued task; a second case does the same with
    `clear_selection()`. A third case runs the first task with `at_delay` calling
    `view.clear_selection()`: `before_build` never fires.
  - `DocumentView drops spans of an older generation`: with a whole `[0, 6]` selection set,
    call `view.search().start_extraction(view.selection_generation() + 1, 0, 6, {}, 0)`
    directly, `run_all()`, then `absorb_extracted()` returns no pages and the selection still has
    only its own entries. (Through `DocumentView` alone a bump resets the store, so a mismatched
    batch is never non-empty; this reaches the compare.)
  - `DocumentView start_extraction ignores a non-whole selection`: a drag-shaped selection;
    `start_extraction({})` queues nothing.

- [ ] **Step 2: Run** `"[core][view]"`; expected compile failures, then implement, then pass.

- [ ] **Step 3: Commit**
  ```
  git add src/core/DocumentView.hpp src/core/DocumentView.cpp tests/unit/test_document_view.cpp
  git commit -m "feat: selection generations cancel extraction; absorb landed spans (#258, PR 1/2)"
  ```

## Task 7: Full suite, mutations, and the PR

**Files:** none new.

- [ ] **Step 1: Run the whole suite** serially from PowerShell:
  `build\tests\Release\litepdf_unit_tests.exe`. Expected: every test passes (the count is the
  baseline plus this PR's new tests; read it from the output).

- [ ] **Step 2: Run the spec §5.5 mutations that fall in this PR**, per `mutation-test-hygiene`
  (one at a time, restore, rebuild, confirm the restore is green):
  1. the extractor submits under search's owner (`state` instead of `extract`) → `SearchSession
     extract survives a find-bar query change` fails (its span check, then its
     `destroyed_within` check: the extractor's counter never drains);
  2. `set_selection`/`clear_selection` without `cancel_extraction` → `DocumentView a selection
     change alone cancels extraction` fails;
  3. no epoch bump when recording `Failed` → `SearchSession extract Failed is absorbing` fails;
  4. `extraction_order` keeps the current page, or drops its `seen` check → `Extraction order
     submits each page once` fails;
  5. no epoch re-check under the store mutex → `SearchSession extract a stale task stores nothing`
     fails;
  6. the D16 point (the sleep **and** the `at_delay` line under it, which marks it) moved inside
     `scan_mtx` → `SearchSession extract sleeps before the epoch check and outside the locks`
     fails. Moving the sleep alone is not detectable by a unit test (a 1 ms sleep under the lock
     changes no observable); record it as such.
  Record each as killed (with the failing test) or survived in the PR body.

- [ ] **Step 3: Check the behaviour is unchanged** by a debug read: `git grep -n
  "start_extraction" src` lists only `SearchSession` and `DocumentView`, no caller in `src/ui`.

- [ ] **Step 4: Push and open the PR** after the PR-merge gate (risk-tiered, Full). Title:
  `feat: whole-document selection core and background text extractor (#258, PR 1/2)`. The body
  says the PR changes no behaviour, lists the rulings above, and links the spec. Do **not** write
  `Closes #258`: PR 2 closes it.
