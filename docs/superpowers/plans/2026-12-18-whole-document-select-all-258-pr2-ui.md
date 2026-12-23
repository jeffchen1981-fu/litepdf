# Whole-document Select All (#258) PR 2 — the user-facing half — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** In the continuous strip, Edit > Select All (Ctrl+A) selects every page of the document,
and Edit > Copy (Ctrl+C) puts the whole text on the clipboard, waiting behind a cancellable
progress window when extraction is still running 400 ms after the key press. Closes #258.

**Architecture:**
1. `PdfCanvas::select_all()` builds spec D3's range (the strip: every page), keeps D4's no-op,
   builds the current page synchronously, starts PR 1's extractor for the rest, and runs the
   completion step once (D6).
2. Two pure pieces carry every rule a test can reach: `PendingCopy` (the copy's state machine:
   inputs in, `CopyStep` actions out, no Win32) and `ExtractionDrain` (`drain_extraction`,
   `drain_every_view`, `begin_copy`, the coalesced poster). `MainWindow` maps each `CopyStep` to
   one Win32 call, through the same `perform_copy_steps` the tests drive.
3. `MainWindow` posts one window-wide "spans landed" message through its own `PostCoalescer`,
   drains every tab on it and on a 100 ms timer, refuses `WM_COMMAND` and skips accelerators while
   a copy waits, shows a modeless `CopyProgressDlg` at 400 ms, and cancels the copy on every
   spec §3.6 interruption.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, MuPDF 1.28.7, Win32, PowerShell 5.1
(smoke).

**Spec:** `docs/superpowers/specs/2026-12-10-whole-document-select-all-258-design.md`. This plan
is spec §6 item 2: §3.4-§3.6 and §5.2-§5.4, plus the §5.5 mutations PR 1 did not run. PR 1's plan
(`docs/superpowers/plans/2026-12-12-whole-document-select-all-258-pr1-core.md`) and its rulings
still hold; the extractor API is used as PR 1 left it, apart from the three Task 1 changes.

**Base:** `e556a7d` on `claude/issue-258-pr2-15212b` (contains PR 1 `9c4c4e8` and #261/#262).
Line numbers below are at `e556a7d`; re-check any cited line with `git grep -n` before editing.

## Global Constraints

- **Build Release only.** From PowerShell at the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  (target `litepdf` for the app).
- **Run tests serially, from PowerShell, at the worktree root:**
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>"`, or no argument for all. Never `ctest -j`.
- **This worktree is set up:** `third_party\mupdf` is a junction, `build/` is configured. Commit with
  `git add <paths>`, never `git commit -a`; diff path-limited.
- **Test names are ASCII**, prefixed by subsystem: `DocumentView ...`, `PendingCopy ...`,
  `ExtractionDrain ...`, `PdfCanvas ...`. No comma inside a test name (Catch2 reads it as a tag
  list separator on the command line).
- **`PendingCopy.hpp` includes no `<windows.h>`** (spec D14). `ExtractionDrain.hpp` may.
- **`MainWindow` is not in the test binary.** Every rule a unit test must reach lives in
  `PendingCopy` or `ExtractionDrain`; `MainWindow` only maps steps to Win32 calls.
- **Comments and identifiers in English**, citing spec decisions (`#258 D12`). UI strings in
  English, like every other runtime `MessageBoxW`.
- **Every local smoke run is wrapped** (memory `reference_litepdf_smoke_script_rules`): back up
  `%LOCALAPPDATA%\LitePDF\session.json`, `running.lock` and `reg export HKCU\Software\LitePDF\MRU`
  before, restore in `finally`; run the smoke through `Start-Process ... -RedirectStandardOutput
  -RedirectStandardError -Wait -PassThru`.
- **Fixtures** (all exist): `strip-1000.pdf` (page index i holds `Strip page <i+1> of 1000.`),
  `page-size.pdf` (2 pages, no text), `search.pdf` (7 pages, all text), `rotation-marker.pdf`
  (`kMarker`: page 1 has no text), `spread-pairs.pdf`. **New in Task 3:** `blank-1page.pdf` (one
  US Letter page, empty content stream: the only one-page text-less document; `sample.svg` has
  text and `sample.png` is refused at open).

## Plan rulings (what the spec and PR 1 leave to this plan, decided here)

1. **Message numbers:** `WM_USER_EXTRACTION_UPDATE = WM_USER + 20` (spans landed) and
   `WM_USER_COPY_CANCEL = WM_USER + 21` (the dialog's Cancel, Esc or close box). `git grep` at
   `e556a7d` shows `+ 20` and `+ 21` unused. Timer `kCopyWaitTimer = 0xC0DF`, periodic, 100 ms.
2. **Error texts** (one constant each, in `MainWindow.cpp`):
   - `NoMemory`: `Not enough memory to copy the text.` Every extraction `Failed`, a throwing
     `submit` included (it throws only `std::bad_alloc` from its allocations, or a
     `std::system_error` from a mutex, both resource exhaustion), a `bad_alloc` around
     `join_text`, the UTF-16 conversion or the `GlobalAlloc`.
   - `ClipboardUnavailable`: `The text could not be put on the clipboard. Another program may be
     using it. Try Copy again.`
   - `CouldNotWait` (the timer or the dialog could not be created): `The text could not be copied.`
3. **`Failed` carries no reason** (carry-over 4): one message covers every cause (ruling 2), so no
   field is added to `ExtractedBatch`.
4. **The dialog's Cancel posts, it does not call.** Its procedure posts
   `WM_USER_COPY_CANCEL(serial)` to the owner; `PendingCopy::cancel(serial)` ignores a serial that
   is not the live copy's. Nothing is destroyed inside the dialog's own procedure. The spec's D15
   point (Cancel never goes through the main window's `WM_COMMAND`) holds: the guard is on
   `WM_COMMAND` only. **Accepted races:** a completion drained before the posted Cancel arrives
   wins (the clipboard is written, the Cancel's serial is then stale and ignored); a Cancel whose
   `PostMessageW` fails (a full queue) does nothing, the dialog stays, and the reader can press
   Cancel again or wait for the copy to end.
5. **The 400 ms clock** is `GetTickCount64()`, passed into `PendingCopy` as `now_ms`; the threshold
   is `kCopyDialogDelayMs = 400`.
6. **The D6 test document** (spec §5.2, "the plan decides" between a fixture and a rig-built
   document): a **fixture**, `blank-1page.pdf`, generated in Task 3, on the rig's default **inline**
   dispatcher. One page means zero extraction tasks: `SearchSession::start_extraction` records
   `Completed` with no observer call (PR 1 ruling 6), so only `select_all()`'s own drain can clear
   the selection. That is the completion step the test pins. (`page-size.pdf` has two pages, so its
   one task takes the ordinary path: it stays as the no-text test's document.)
7. **`OpenClipboard` is retried:** up to 5 attempts, 20 ms apart (at most 80 ms on the UI thread).
   A copy now shows a box on failure (D13), so one transient lock by another process must not.
8. **Focus restore** is a runbook line only (spec §7). Note: a pending copy never starts with an
   EDIT focused (that Ctrl+C takes the edit-control branch), so the saved focus is the canvas, a
   pane, or a find-bar button.
9. **D16 value for the smoke row:** `LITEPDF_EXTRACT_DELAY_MS = 10`. strip-1000 then needs at least
   10 s of sleeps on the one extractor owner, against about 2.5 s without the hook. Row 46 checks
   that the copy dialog is **still present 3 s after the Copy** (Task 7 step 3b): with the hook the
   copy cannot end before 10 s; without it the extraction has ended by then on this machine. A total
   elapsed-time lower bound is not used: the probe calls between the Copy and the clipboard take
   seconds of their own, so it would pass with the hook ignored. The kill is local-only (a slow CI
   runner may still be extracting at 3 s without the hook); a survivor there is recorded, not a
   failure.
10. **The §7 Win32 checks** are settled by a probe step in Task 7 before the row is final; the
    plan says what to do for each answer.
11. **CHANGELOG:** an `[Unreleased]` entry under `### Changed` (Task 7), per the ship convention for
    user-visible PRs and the #262 precedent. No version bump: that is the release's job.

## PR 1 carry-over list (memory `project_litepdf_whole_select_all_258`), each settled

| # | Item | Settlement |
|---|---|---|
| 1 | `absorb_extracted()` consumes a terminal `end` on a generation mismatch | **Accepted, and made irrelevant.** `drain_extraction` derives completion from `TextSelection::complete()`, not from `end == Completed`; only `Failed` is read from `end`. Through `DocumentView` a mismatch never holds a terminal end (every bump resets the store). A `Completed` end with the selection still incomplete is mapped to `Failed` with one log line, so a copy can never wait forever (Task 3). |
| 2 | An insert throw in `absorb_extracted()` loses the batch and its end | **Fixed** (Task 1): the absorb loop runs inside `try`; any throw reports `Failed`. The selection is then cleared, which cancels the extractor. Not unit-testable without an allocator seam: a review item. |
| 3 | A MuPDF-side allocation failure becomes an empty span and `Completed` | **Accepted** as spec R11 (Task 7 adds it to §4). MuPDF reports out-of-memory as `FZ_ERROR_SYSTEM`, shared with I/O errors, and `TextPageAccess::build` is `noexcept` by design (#168 D7); the synchronous copy path (`TextPage::copy`, `Document.cpp:1211`) already behaves the same, so whole-document copy is no worse than a drag. |
| 4 | `Failed` has no reason | **Ruling 3**: one message for all causes. |
| 5 | `start_extraction` skips `current_page()`, not the page that holds a span | **Fixed** (Task 1): `DocumentView::start_extraction(int built_page, const std::vector<int>& visible)`. `select_all()` passes the page it built, so the skipped page is always the one with a span. It is the only start site. |
| 6 | One FB2 tab can park both pool workers | **Accepted** inside R4/R5 (Task 7 adds a sentence to R4): the blocked worker waits while the other holds `scan_mtx` for one page build, and that build first waits for its Scan hold, which `PriorityGate` bounds at `kScanAfterRenders` Render holds plus any Foreground holds (`src/core/PriorityGate.hpp`, the admission comment). |
| 7 | `DocumentView::search()` exposes the raw extractor | **Narrowed for the UI**: `DocumentView::set_on_extraction_update` (Task 1) is the only extractor call `src/ui` makes besides `start_extraction`/`absorb_extracted` on the view. `search()` itself stays (find bar). Task 6 Step 9 checks it with `git grep`. |
| 8 | PR 1 ruling 10 deferrals | Strip-1000 time: Row 19 prints it, the PR body records it (Task 7). `IsDialogMessageW`/`TranslateAcceleratorW`: ruling 10. Focus restore: ruling 8. Message number: ruling 1. Submit error text: ruling 2. |
| 9 | The D16 env read is killed only by the smoke row | Task 7's row, with ruling 9's still-present-at-3-s check (step 3b). |

## #261/#262 check

`e556a7d` changed `MainWindow.cpp` in the restore path, the status bar's zoom callback and the
`IDM_FIND_CLOSE` arm only. None of the spec's `MainWindow` assumptions moved: the copy arm, the
open handlers, the message loop and the accelerator table are as the spec cites them (line numbers
shifted by about +13). The new zoom EDIT is a standard `Edit`, so Ctrl+C there takes the
edit-control branch and never starts a pending copy. Smoke: `Start-StripLaunch` now posts Fit Width
after open; the rows below use it unchanged.

## Plan gate record (2026-12-18)

Full tier, routine: Opus slot-1 on `0cd827a` (5 Important, fixed in `cd0153e`), then Codex
gpt-6.1-terra@medium, gpt-6.2-sol@high and gpt-5.6-luna@max on `cd0153e`, fixes held until all
three returned and applied here as one batch. Verified and fixed: the uninitialised
`extraction_gate_`; the unsound Row 46 lower bound (now step 3b); the off-screen failure test's
isolation; `select_all` committing before a throw; `CopyEffects` throws; commands allowed during
the clipboard write (the `Closing` state); the narrowing braces; the print check before
`live_copy_text`; the one-page zero-task test (`blank-1page.pdf`); mutation 6's honest scope; the
new verb's checked post; `Stop-LitePDF` before the clipboard restore; the R4 bound; the null
`tab_at`; the `CopyProgressDlg` call sites; the zero-page probe; a join-failure box test.
Accepted with a ruling: the Cancel races (ruling 4). Adopted as a simplification, not a defect:
`WM_ENDSESSION` cancels for both `wParam` values.

## Review Focus

1. **A copy waiting while the reader closes the window from the taskbar.** It must end with no
   disabled window and no crash. `WM_DESTROY` cancels first (Task 6); review item (R10).
2. **Tab B finishing while tab A's copy waits.** A's copy must not write B's text or show B's
   failure. Task 2's other-view test and Task 3's two-view drain test.
3. **A whole-document selection, then a click elsewhere, then Ctrl+C.** The click bumps the
   generation; the copy must copy the new (drag) selection at once, never wait on the dead one.
   Task 4's `begin_copy` complete-selection test plus Task 1's cancel tests.
4. **Ctrl+A twice, or Ctrl+A after scrolling.** Extraction must not restart (D4). Task 3's no-op
   test checks the dispatcher queue is unchanged.
5. **A document with no text in the strip.** Copy stays enabled until extraction ends, then grays
   (R8). Task 3's no-text test and Task 7's Row 20.

---

## Task 1: `DocumentView`: the built page, the poster forwarder, a no-throw absorb

**Files:**
- Modify: `src/core/DocumentView.hpp:270-286`, `src/core/DocumentView.cpp:546-561`
- Test: `tests/unit/test_document_view.cpp` (PR 1's `[core][view]` extraction tests)

**Interfaces:**
- Produces, on `DocumentView` (UI thread):
  - `void start_extraction(int built_page, const std::vector<int>& visible_pages);` — replaces
    PR 1's one-argument form. No-op unless the selection has a value and `whole`; otherwise
    `search().start_extraction(selection_generation(), lo, hi, visible_pages, built_page)`.
  - `void set_on_extraction_update(std::function<void()> cb);` — forwards to
    `search().set_on_extraction_update`. The parameter is spelled `std::function<void()>`, not
    `SearchSession::OnUpdate`: `DocumentView.hpp` only forward-declares `SearchSession` (PR 1
    ruling 4), so the nested alias cannot be named there. Add `<functional>` if missing.
  - `AbsorbResult absorb_extracted();` — unchanged contract, plus: any exception while taking or
    inserting is caught and reported as `end == ExtractionEnd::Failed` (pages inserted so far are
    returned). `out.pages` is reserved to the batch size before the loop. The function becomes
    `noexcept`.

- [ ] **Step 1: Update the existing tests and add one.** Every PR 1 call `start_extraction({})`
  becomes `start_extraction(0, {})` (page 0 is the synchronously built page in those tests). Add
  `DocumentView start_extraction skips the built page not the current page`: a whole `[0, 6]`
  selection of `search.pdf` with page 3's span set, current page left at 0;
  `start_extraction(3, {})`; the deferred dispatcher holds 6 tasks; after `run_all()`,
  `absorb_extracted()` returns pages `{4, 5, 6, 0, 1, 2}` and `Completed`, and
  `selection()->complete()`.
- [ ] **Step 2: Build; expect compile errors** (the signature).
- [ ] **Step 3: Implement** the three changes above. Comment the `catch` in `absorb_extracted`:
  carry-over 2; the caller clears the selection on `Failed`, which cancels the extractor.
- [ ] **Step 4: Run** `"[core][view]"` and `"[search]"`. Expected: all pass.
- [ ] **Step 5: Commit**
  ```
  git add src/core/DocumentView.hpp src/core/DocumentView.cpp tests/unit/test_document_view.cpp
  git commit -m "refactor: extraction skips the built page; absorb reports a throw as Failed (#258, PR 2/2)"
  ```

## Task 2: `PendingCopy`, the copy's pure state machine

**Files:**
- Create: `src/ui/PendingCopy.hpp`, `src/ui/PendingCopy.cpp`
- Modify: `CMakeLists.txt` (app sources, after `src/ui/PdfCanvasStrip.cpp`), `tests/CMakeLists.txt`
  (the `src/ui/*.cpp` block at `:144-147`, and `unit/test_pending_copy.cpp  # #258` in the unit list)
- Test: `tests/unit/test_pending_copy.cpp` (tag `[ui][copy]`)

**Interfaces:**
- Produces, in `src/ui/PendingCopy.hpp` (namespace `litepdf::ui`, no `<windows.h>`):
  ```cpp
  inline constexpr std::uint64_t kCopyDialogDelayMs = 400;
  enum class CopyError { NoMemory, ClipboardUnavailable, CouldNotWait };
  enum class CopyAction { BeginWait, StartTimer, ShowDialog, UpdateProgress, WriteClipboard,
                          StopTimer, EnableOwner, CloseDialog, RestoreFocus, ShowError };
  struct CopyStep { CopyAction action; CopyError error = CopyError::NoMemory; };  // + operator==
  struct CopyIdentity { const void* view = nullptr; std::uint64_t generation = 0; };
  enum class LandedOutcome { Running, CompleteText, CompleteEmpty, Failed };
  struct CopyProgress { int landed = 0; int total = 0; };

  class PendingCopy {
  public:
      bool active() const noexcept;                    // Waiting
      bool allows_command() const noexcept;            // Idle only (not Waiting, not Closing)
      bool translates_accelerators() const noexcept;   // Idle only
      bool dialog_shown() const noexcept;
      std::uint32_t serial() const noexcept;           // the live copy's; 0 when idle
      CopyIdentity identity() const noexcept;
      CopyProgress progress() const noexcept;
      std::vector<CopyStep> start(CopyIdentity id, bool print_running, CopyProgress p, std::uint64_t now_ms);
      std::vector<CopyStep> tick(std::uint64_t now_ms);
      std::vector<CopyStep> landed(CopyIdentity from, LandedOutcome o, CopyProgress p, std::uint64_t now_ms);
      std::vector<CopyStep> cancel(std::uint32_t serial);
      std::vector<CopyStep> interrupted();
      std::vector<CopyStep> setup_failed();
      void closed() noexcept;                          // Closing -> Idle; perform_copy_steps calls it
  };

  struct CopyEffects {                       // MainWindow implements it; tests fake it
      // Every member is noexcept: a throw between begin_wait and enable_owner would leave the
      // owner disabled. An implementation catches its own failures and reports them by result.
      virtual ~CopyEffects() = default;
      virtual void begin_wait() noexcept = 0;   // save GetFocus, SetFocus(nullptr), disable owner
      virtual bool start_timer() noexcept = 0;  // false: could not
      virtual bool show_dialog() noexcept = 0;  // false: could not (allocation included)
      virtual void update_progress(CopyProgress p) noexcept = 0;
      virtual std::optional<CopyError> write_clipboard() noexcept = 0;
      virtual void stop_timer() noexcept = 0;
      virtual void enable_owner() noexcept = 0;
      virtual void close_dialog() noexcept = 0;
      virtual void restore_focus() noexcept = 0;
  };
  // Runs `steps` in order. A start_timer or show_dialog that fails feeds setup_failed(), runs
  // its steps, and drops the rest of the original steps. After the last step, a copy left
  // Closing is closed() (so commands stay refused through WriteClipboard and the close tail:
  // EmptyClipboard and EnableWindow send messages, and a sent message can re-enter). Never shows
  // a box: returns the one error to show, which the caller shows LAST (D12 step 5) -- a
  // write_clipboard error, else a ShowError step's.
  std::optional<CopyError> perform_copy_steps(PendingCopy& pc, std::vector<CopyStep> steps,
                                              CopyEffects& fx);
  ```
- The step sequences, exactly (the "close" tail is `StopTimer, EnableOwner, CloseDialog,
  RestoreFocus`, with `CloseDialog` only when the dialog was shown; enable before destroy is
  `PrintProgressDlg::close`'s order, spec §3.5):
  - `start` when idle and not printing: `BeginWait, StartTimer`; becomes active, serial + 1.
    Printing, or already active: no steps, state unchanged.
  - `tick`: before 400 ms, or dialog shown, or idle: nothing. At or past 400 ms, not shown:
    `ShowDialog, UpdateProgress`.
  - `landed`: a different `view`, an older generation, or idle: nothing. Same view, **newer**
    generation (the backstop): the close tail. Same identity:
    - `Running`: as `tick`, but a shown dialog gets `UpdateProgress`;
    - `CompleteText`: `WriteClipboard` + the close tail;
    - `CompleteEmpty`: the close tail;
    - `Failed`: the close tail + `ShowError(NoMemory)`.
  - `cancel(serial)`: the live serial → the close tail; otherwise nothing.
  - `interrupted()`: active → the close tail; idle → nothing.
  - `setup_failed()`: active → the close tail + `ShowError(CouldNotWait)`.
  - States: `Idle`, `Waiting`, `Closing`. `start` goes Idle → Waiting; every ending goes Waiting →
    `Closing` (so `active()` is false at once and a late `landed`/`cancel`/`interrupted` returns
    nothing); `closed()` goes Closing → Idle. `start` is refused unless Idle. `progress()` is the
    last `CopyProgress` given.

- [ ] **Step 1: Write the tests** (one per spec §5.3 rule; `t0 = 1000`, a helper `close_tail(bool
  shown)` builds the expected tail):
  - `PendingCopy start is refused while printing`: `start(id, true, {1, 3}, t0)` is empty,
    `!active()`.
  - `PendingCopy start begins the wait and refuses commands and accelerators`: steps
    `{BeginWait, StartTimer}`; `active()`, `!allows_command()`, `!translates_accelerators()`;
    a second `start` is empty.
  - `PendingCopy completion before 400 ms shows no dialog`: `tick(t0 + 399)` empty;
    `landed(id, CompleteText, {3, 3}, t0 + 399)` == `{WriteClipboard} + close_tail(false)`.
  - `PendingCopy completion after 400 ms shows then closes the dialog`: `tick(t0 + 400)` ==
    `{ShowDialog, UpdateProgress}`; `landed(id, Running, {2, 3}, t0 + 450)` == `{UpdateProgress}`;
    `landed(id, CompleteText, ...)` == `{WriteClipboard} + close_tail(true)`.
  - `PendingCopy the drain also shows the dialog at 400 ms`: `landed(id, Running, {1, 3}, t0 + 500)`
    with no tick == `{ShowDialog, UpdateProgress}`.
  - `PendingCopy completed empty closes without writing`, `PendingCopy failed closes then shows the
    error`, `PendingCopy cancel closes and leaves the clipboard alone` (and `cancel(serial + 1)` is
    empty), `PendingCopy a newer generation closes the copy` (`{view, gen + 1}`, any outcome).
  - `PendingCopy ignores a landed input from another view or an older generation`:
    `start({&a, 1}, ...)`, then `landed({&b, 1}, CompleteText, ...)` and
    `landed({&a, 0}, CompleteText, ...)` are empty and the copy stays active (spec D14).
  - `PendingCopy each interruption cancels the copy`: one `SECTION` per spec §3.6 entry point
    (`WM_DESTROY`, `WM_QUERYENDSESSION`, `WM_ENDSESSION`, `WM_USER_OPEN_OK`, `WM_USER_OPEN_FAILED`,
    `WM_USER_PASSWORD_PROMPT`, `WM_DROPFILES`, tab close), each `interrupted()` == close tail and
    `!active()` after, and idle once `closed()`. (One function serves them all; the sections name the hooks Task 6 wires.)
  - `PendingCopy setup failure closes and reports`.
  - `PendingCopy commands stay refused until the close tail has run`: after `landed(id,
    CompleteText, ...)`, `!active()` but `!allows_command()` and `!translates_accelerators()`,
    and `start` is empty; after `closed()`, all three allow. And `perform_copy_steps` on those
    steps leaves `allows_command()` true, with the fake recording that `allows_command()` was
    false while its `write_clipboard` ran.
  - `PendingCopy perform shows a clipboard failure once and last`: a recording fake whose
    `write_clipboard` returns `ClipboardUnavailable`; `perform_copy_steps` on the `CompleteText`
    steps returns `ClipboardUnavailable`; the fake's call log ends with `restore_focus`.
  - `PendingCopy perform reports a failed extraction once`: `Failed` steps return `NoMemory`, and
    the fake recorded no `write_clipboard`.
  - `PendingCopy perform shows a join failure once`: the fake's `write_clipboard` returns
    `NoMemory` (MainWindow's `bad_alloc` from `join_text`): result `NoMemory`, and the steps hold
    no `ShowError` (spec §5.3: a clipboard write failure and a `bad_alloc` each show one box).
  - `PendingCopy perform turns a failed timer into a setup failure`: fake `start_timer` returns
    false; result `CouldNotWait`; `!pc.active()` and `pc.allows_command()`; the log has
    `enable_owner` and `restore_focus` after `begin_wait`. Same for a fake `show_dialog` that
    returns false at the 400 ms tick.
- [ ] **Step 2: Build; expect compile failures.**
- [ ] **Step 3: Implement** `PendingCopy.cpp` to the sequences above.
- [ ] **Step 4: Run** `"[ui][copy]"`. Expected: all pass.
- [ ] **Step 5: Commit**
  ```
  git add src/ui/PendingCopy.hpp src/ui/PendingCopy.cpp tests/unit/test_pending_copy.cpp CMakeLists.txt tests/CMakeLists.txt
  git commit -m "feat: PendingCopy, the pure state machine of a copy that waits (#258, PR 2/2)"
  ```

## Task 3: Whole-document Select All, the drain, and the rig's deferred dispatcher

**Files:**
- Create: `src/ui/detail/ExtractionDrain.hpp`, `src/ui/detail/ExtractionDrain.cpp`
- Modify: `CMakeLists.txt`, `tests/CMakeLists.txt` (add `ExtractionDrain.cpp` beside `PendingCopy.cpp`)
- Modify: `src/ui/PdfCanvas.hpp:366-393`, `src/ui/PdfCanvas.cpp:785-845` (`can_select_all`'s
  comment, `select_all`, a new `on_selection_drained`, a private `strip_visible_pages`)
- Modify: `tests/unit/CanvasRig.hpp:285-324, 506` (the dispatcher option)
- Test: `tests/unit/test_canvas_cross_page_selection.cpp:136-175` (the tests at `:136` and `:166`), new
  `tests/unit/test_canvas_whole_select_all.cpp` (tag `[ui][canvas][selection]`; register it)
- Create: `scripts/generate-blank-page-fixture.py`, `tests/fixtures/blank-1page.pdf` (ruling 6)

**Interfaces:**
- Consumes: Task 1's `start_extraction(built_page, visible)`; Task 2's types.
- Produces, in `src/ui/detail/ExtractionDrain.hpp` (namespace `litepdf::ui`):
  ```cpp
  struct DrainResult {
      std::vector<int>      pages;                       // spans inserted by this drain
      LandedOutcome         outcome = LandedOutcome::Running;
      std::vector<CopyStep> steps;                       // from PendingCopy::landed, if fed
      bool                  cleared = false;             // step 4 cleared the selection
  };
  DrainResult drain_extraction(core::DocumentView& view, PendingCopy* pending, std::uint64_t now_ms);
  struct ViewDrain { core::DocumentView* view; DrainResult result; };
  std::vector<ViewDrain> drain_every_view(const std::vector<core::DocumentView*>& views,
                                          PendingCopy* pending, std::uint64_t now_ms);
  // The extractor's observer (D9): claim, post `msg` to `target`; on a failed post, post_failed,
  // claim and post once more (the search poster's path, MainWindow.cpp:2712-2728). Captures
  // `target` and `gate` by value.
  core::SearchSession::OnUpdate make_coalesced_poster(HWND target, UINT msg,
                                                      std::shared_ptr<PostCoalescer> gate);
  ```
- `drain_extraction`, in spec D12's order:
  1. `r = view.absorb_extracted()`;
  2. outcome, only for a selection that has a value and `whole` (otherwise `Running`):
     `r.end == Failed` → `Failed`; else `complete()` → `CompleteText` when any span's
     `text_utf8` is non-empty, else `CompleteEmpty`; else `r.end == Completed` → `Failed`, with one
     `stderr` line `litepdf: extraction completed with %zu of %d pages` (carry-over 1); else
     `Running`;
  3. if `pending && pending->active()`: `steps = pending->landed({&view,
     view.selection_generation()}, outcome, {landed, total}, now_ms)`, where `landed` is the
     selection's cumulative `static_cast<int>(view.selection()->spans.size())` (not this drain's
     `pages`) and `total` is `hi - lo + 1` (both 0 with no selection);
  4. **then** `CompleteEmpty` or `Failed` → `view.clear_selection()` and `cleared = true`; a `Failed` that fed no
     active copy logs one `stderr` line `litepdf: whole-document text extraction failed` (R6);
  5. return.
- `drain_every_view` calls `drain_extraction` for every non-null view, in order.
- Produces, on `PdfCanvas`:
  - `void select_all();` — spec §3.4:
    1. `can_select_all()` and `cancel_stale_gesture()`, as today;
    2. D3: the strip builds `[0, page_count() - 1]` and builds nothing when `page_count() <= 0`;
       paged builds `[current, current]`. `whole`, Chars, default points. D4: return when the
       committed selection is `whole` with the same `lo_page()`/`hi_page()`;
    3. `text_for(current)`; paged keeps today's early return when `full_range` fails; the strip
       does not (R8: the page gets an empty span). `page_span(..., true)` inside
       `try`/`catch (const std::bad_alloc&)` → return with no change;
    4. strip only, **before** committing anything: `visible = strip_visible_pages()` inside the
       same `bad_alloc` catch as step 3 (return with no change);
       then `set_selection`;
    5. strip only: `view->start_extraction(current, visible)` inside `try`/`catch (...)`: on any
       throw (`SearchSession::start_extraction`'s `discard()` runs outside its own `try`, and a
       mutex can throw `std::system_error`), `view->clear_selection()` (which bumps the
       generation and cancels), invalidate, and return, so no whole selection is left incomplete
       with nothing extracting it;
    6. `drain_extraction(*view, nullptr, GetTickCount64())` once (D6);
    7. invalidate.
  - `bool on_selection_drained(const std::vector<int>& pages, bool cleared);` — invalidates and
    returns true when `cleared` (the old highlight must go, R6, wherever its pages are) or when any
    page is on screen: in the strip, inside `strip_view.visible()`; paged, the current page. Otherwise
    false, and false for pages when not laid out.
  - private `std::vector<int> strip_visible_pages() const;` — `visible().first .. last`, empty when
    the strip is not shown or not laid out.
- Produces, on `canvas_rig::Rig`: a last constructor parameter `Dispatch dispatch = Dispatch::Inline`
  (`enum class Dispatch { Inline, Deferred };`) and `test_kit::DeferredDispatcher& deferred();`
  (REQUIREs `Dispatch::Deferred`). The view and `second_view` use the chosen dispatcher. The rig
  includes `search_test_kit.hpp`.

- [ ] **Step 1: Rewrite the two old tests** (spec §3.7) in
  `test_canvas_cross_page_selection.cpp`:
  - `PdfCanvas strip select all selects the current page` becomes `PdfCanvas strip select all
    selects the whole document` (deferred rig, strip-1000): anchor 0, extent 999, `whole`, one span
    (page 0, `Strip page 1 of 1000.`), `!complete()`; `deferred().queued() == 999`.
  - `PdfCanvas strip select all on a text-less page makes no selection` becomes `PdfCanvas strip
    select all on a text-less page still selects the document` (deferred rig, `kMarker`, page 1):
    the selection exists, `[0, 3]`, page 1's span is empty.
- [ ] **Step 2: Write the new tests** in `test_canvas_whole_select_all.cpp` (deferred rig unless
  named; "drain" means `drain_extraction(rig.view(), nullptr, 0)`):
  - `PdfCanvas strip select all lands the other pages later`: after `select_all()`,
    `selection()->spans.size() == 1`; `deferred().run_all()`; drain returns 999 pages and
    `CompleteText`; `Access::selection_copy_text` (or the existing friend route the file uses) splits
    on `"\r\n"` into 1,000 lines, line i == `Strip page <i+1> of 1000.`.
  - `PdfCanvas a landed page on screen repaints and one off screen does not`:
    `on_selection_drained({0}, false)` is true at the top of the strip; `on_selection_drained({900},
    false)` is false; `on_selection_drained({900}, true)` is true.
  - `PdfCanvas a failure far off screen still repaints the cleared highlight`: strip-1000,
    `select_all()` at the top. First run the visible pages' tasks alone: D7 queues them first, so
    `deferred().run(i)` for slots `i = 0 .. k - 1`, `k` the visible pages other than the built one
    (a slot is never removed, so the index advances); drain once (those pages
    land, `Running`). Then install `before_build` throwing `std::bad_alloc` on page 500, `run_all()`,
    and `r = drain_extraction(view, nullptr, 0)`: every page in `r.pages` is past `visible().last`
    (REQUIRE it, so the test isolates the `cleared` path), `r.outcome == Failed`, `r.cleared`, no
    selection; `on_selection_drained(r.pages, false)` is false and
    `on_selection_drained(r.pages, r.cleared)` is true.
  - The `page_count() > 0` guard (spec §5.2): `generate-blank-page-fixture.py` also writes a
    scratch zero-page PDF (`/Pages` with `/Kids []` `/Count 0`) to `%TEMP%`, not to
    `tests/fixtures`. Try it once on the inline rig: if it opens and `enter_strip()` leaves
    `can_select_all()` true, add `PdfCanvas strip select all on a zero-page document builds
    nothing` (no selection, no queued task) and commit the fixture; otherwise the guard is
    unreachable from a test (the open fails, or the strip is not laid out and `can_select_all()`
    refuses) and stays a review item. Record which in the PR body.
  - `PdfCanvas a second select all on a whole document is a no-op`: `select_all()` twice; the
    generation is unchanged after the second, and `deferred().queued()` is still 999.
  - `PdfCanvas single page select all follows the page` (inline rig, `Layout::Single`, strip-1000):
    select all on page 0, navigate to page 1 (the paged navigation the file already uses), select all
    again: `anchor.page == 1` and the generation moved.
  - `PdfCanvas whole document extraction survives a layout switch a zoom a rotation and a tab switch`:
    `select_all()`, then leave the strip (`view().set_continuous(false)` and
    `canvas().switch_layout(LayoutKind::PagedSingle, true)`, `enter_strip()`'s reverse), zoom
    (`view().set_zoom_pct(1.5f)`), rotate (`view().rotate_cw()`), `canvas().set_view(&second)` and
    back; the generation is unchanged; `run_all()`; drain gives `CompleteText` and `complete()`.
  - `ExtractionDrain a drain reaches a background view`: `second_view(kStrip1000)` gets a whole
    `[0, 999]` selection set directly, with an empty span at page 0 standing for the built page,
    then `second.start_extraction(0, {})`; `run_all()`; `drain_every_view({&rig.view(), &second},
    nullptr, 0)` reports 999 pages for the second view, which is then `complete()`.
  - `ExtractionDrain one spans-landed message is queued for every view`: a message-only window
    (`HWND_MESSAGE`); one `PostCoalescer` gate; both views' observers are
    `make_coalesced_poster(win, WM_APP + 1, gate)` (through `DocumentView::set_on_extraction_update`);
    run all tasks of both views: exactly one `WM_APP + 1` is queued (count with `PeekMessageW(...,
    PM_REMOVE)`); then `gate->release()` and `drain_every_view({&view, &second}, nullptr, 0)`: the
    second view's selection is `complete()` (spec D9, §5.5 "drains only one tab").
  - `ExtractionDrain a failure reaches the copy before the clear`: `before_build` throws
    `std::bad_alloc` on page 5 (`SearchSessionTestAccess::set_extraction_hooks`, assigned field by
    field); `begin_copy`'s Wait is reached via `pc.start({&rig.view(), gen}, false, {1, 1000}, 0)`;
    run all; `drain_extraction(rig.view(), &pc, 0)` returns `Failed`, its `steps` end with
    `ShowError(NoMemory)`, the selection is gone, `!pc.active()`.
  - `ExtractionDrain a document with no text is cleared on completion` (`page-size.pdf`): after
    `select_all()` the selection exists and Copy would be enabled (`selection().has_value()`); run
    all; drain gives `CompleteEmpty` and the selection is gone.
  - `PdfCanvas strip select all completes at build time` (**inline** rig, `blank-1page.pdf`, ruling
    6): `can_select_all()` is true; after `select_all()` returns, there is no selection.
  - `ExtractionDrain a one-page whole selection completes with no task` (deferred rig,
    `blank-1page.pdf`): set a whole `[0, 0]` selection with page 0's empty span directly,
    `start_extraction(0, {})`: `deferred().queued() == 0`; drain gives `CompleteEmpty`, `cleared`,
    and no selection (the zero-task path without `select_all`).
  - `PdfCanvas single page select all is unchanged` (inline rig, `Layout::Single`, `kMarker`, page 1):
    no selection, as today.
- [ ] **Step 3: Write the fixture generator** `scripts/generate-blank-page-fixture.py`, by hand
  like `generate-page-size-fixture.py` (standard library only, no timestamps, no `/ID`, xref
  offsets from the bytes written): one page, `/MediaBox [0 0 612 792]`, an empty content stream.
  Run `python -I scripts/generate-blank-page-fixture.py`; run it again and check the bytes are
  identical. Also write the scratch zero-page PDF described above.
- [ ] **Step 3b: Build; expect compile failures.**
- [ ] **Step 4: Implement** `ExtractionDrain.{hpp,cpp}`, the rig option, `select_all`,
  `on_selection_drained`, `strip_visible_pages`. Update `select_all`'s and `can_select_all`'s
  header comments (the strip selects the document, #258 D3).
- [ ] **Step 5: Run** `"[ui][canvas]"`, `"[ui][copy]"`, `"[core][view]"`. Expected: all pass.
- [ ] **Step 6: Commit**
  ```
  git add src/ui/detail/ExtractionDrain.hpp src/ui/detail/ExtractionDrain.cpp src/ui/PdfCanvas.hpp src/ui/PdfCanvas.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp tests/unit/test_canvas_whole_select_all.cpp CMakeLists.txt tests/CMakeLists.txt scripts/generate-blank-page-fixture.py tests/fixtures/blank-1page.pdf
  git commit -m "feat: Select All in the strip selects the whole document (#258, PR 2/2)"
  ```

## Task 4: `begin_copy` and the clipboard's result

**Files:**
- Modify: `src/ui/detail/ExtractionDrain.hpp/.cpp` (add `begin_copy`)
- Modify: `src/ui/Clipboard.hpp`, `src/ui/Clipboard.cpp` (the result enum, the retry, the comment)
- Modify: `src/ui/PdfCanvas.hpp:378-385`, `src/ui/PdfCanvas.cpp:840-845` (remove
  `copy_selection_to_clipboard`; add `live_copy_text`)
- Test: `tests/unit/test_canvas_whole_select_all.cpp`

**Interfaces:**
- Produces, in `ExtractionDrain.hpp`:
  ```cpp
  enum class CopyDecision { Nothing, CopyNow, Wait, Error };
  struct CopyStart {
      CopyDecision          decision = CopyDecision::Nothing;
      std::string           text;                       // CopyNow
      std::vector<CopyStep> steps;                      // Wait: PendingCopy::start's
      CopyError             error = CopyError::NoMemory; // Error
  };
  CopyStart begin_copy(const core::DocumentView& view, PendingCopy& pending, bool print_running,
                       std::optional<std::string> live_text, std::uint64_t now_ms);
  ```
  In order: `print_running` → `Nothing` (D15, every branch); `pending.active()` → `Nothing`; a live
  text → `CopyNow` with it (`Nothing` if empty); no selection → `Nothing`; `complete()` →
  `join_text` inside `try`/`catch (const std::bad_alloc&)` → `Error`, empty → `Nothing`, else
  `CopyNow`; otherwise `Wait` with `pending.start({&view, selection_generation()}, false,
  {static_cast<int>(spans.size()), hi - lo + 1}, now_ms)` (the cast: a `size_t` in a braced
  `int` initialiser is a narrowing error).
- Produces, in `Clipboard.hpp` (replaces `set_clipboard_text`):
  `enum class ClipboardWrite { Written, Empty, NoMemory, Unavailable };`
  `ClipboardWrite write_clipboard_text(HWND owner, std::string_view utf8) noexcept;` — empty text
  touches nothing (`Empty`); `bad_alloc` from the conversion or a failed `GlobalAlloc`/`GlobalLock`
  → `NoMemory`; `OpenClipboard` tried per ruling 7, then a failed open, `EmptyClipboard` or
  `SetClipboardData` → `Unavailable`. Rewrite the header comment: a failure is now reported, and
  the caller shows a box (#258 D13).
- Produces, on `PdfCanvas`: `std::optional<std::string> live_copy_text() const;` — the live drag's
  text as `selection_copy_text` builds it today, `std::nullopt` when no live selection. May throw
  `std::bad_alloc` (the caller catches).

- [ ] **Step 1: Write the tests:**
  - `ExtractionDrain begin_copy waits for an incomplete selection then copies once`
    (deferred rig on `search.pdf`): `set_selection` of a whole `[0, 1]` selection holding page 0's
    span (`span_ends` + `materialize_span(..., true)` from `core/SelectionRange.hpp` on
    `view().text_for(0)`; `page_span` is file-local to `PdfCanvas.cpp`), then `view().start_extraction(0, {})`, so
    exactly page 1 is queued: `begin_copy` gives `Wait` and steps
    `{BeginWait, StartTimer}`; nothing else; `run_all()`; `drain_extraction(view, &pc, 10)`'s steps
    contain `WriteClipboard` exactly once, and `join_text(*view.selection())` holds both pages' texts
    joined by `"\r\n"` (the partial-copy test, §5.5 "`complete()` always true").
  - `ExtractionDrain begin_copy does nothing while printing`: with `print_running` true, a complete
    selection and an incomplete one each give `Nothing` with no steps, and `!pc.active()`.
  - `ExtractionDrain begin_copy copies a complete selection at once`: a drag-shaped complete selection
    → `CopyNow` with `join_text`'s text, no steps.
  - `ExtractionDrain begin_copy copies a stale gesture's live text`: build a stale double-click
    drag from the file's pieces: the double click that commits the word (`:190`), a Words drag past
    it (`:405`), then `lose_capture_silently` (`:510-518`); `begin_copy(view, pc, false,
    rig.canvas().live_copy_text(), 0)` gives `CopyNow` with the live text, which differs from
    `join_text(committed)` (the press-time word).
  - `ExtractionDrain begin_copy with no selection does nothing`.
  - `Clipboard empty text touches nothing`: `write_clipboard_text(nullptr, "") == ClipboardWrite::Empty`.
    (The other branches need the user's clipboard. The smoke rows reach only `Written` and `Empty`;
    `NoMemory` and `Unavailable` are a review item, and their boxes are covered through Task 2's
    `perform_copy_steps` fakes.)
- [ ] **Step 2: Build; expect compile failures.**
- [ ] **Step 3: Implement.** `MainWindow.cpp:2232` calls `copy_selection_to_clipboard`, which this
  task removes: replace that line with
  `if (canvas_) { if (auto t = canvas_->live_copy_text()) write_clipboard_text(hwnd, *t); else if (auto* v = active_view(); v && v->selection()) write_clipboard_text(hwnd, join_text(*v->selection())); }`
  so the app builds and behaves as before; Task 6 replaces it with `begin_copy`.
- [ ] **Step 4: Run** `"[ui]"` and build target `litepdf`. Expected: all pass, the app links.
- [ ] **Step 5: Commit**
  ```
  git add src/ui/detail/ExtractionDrain.hpp src/ui/detail/ExtractionDrain.cpp src/ui/Clipboard.hpp src/ui/Clipboard.cpp src/ui/PdfCanvas.hpp src/ui/PdfCanvas.cpp src/ui/MainWindow.cpp tests/unit/test_canvas_whole_select_all.cpp
  git commit -m "feat: begin_copy decides copy now or wait; the clipboard reports failure (#258, PR 2/2)"
  ```

## Task 5: `CopyProgressDlg`

**Files:**
- Create: `src/ui/CopyProgressDlg.hpp`, `src/ui/CopyProgressDlg.cpp`
- Modify: `CMakeLists.txt` (app sources only)

**Interfaces:**
- Produces (namespace `litepdf::ui`):
  ```cpp
  class CopyProgressDlg {
  public:
      // Modeless, owned by `owner`, shown at once (SW_SHOWNORMAL). is_valid() is false when
      // CreateDialogIndirectParamW failed. Cancel, Esc (IDCANCEL via IsDialogMessageW) and the
      // close box post `cancel_msg` with wParam = serial to the owner; nothing else.
      CopyProgressDlg(HWND owner, UINT cancel_msg, std::uint32_t serial);
      ~CopyProgressDlg();                      // DestroyWindow; never touches the owner
      HWND hwnd() const noexcept;
      bool is_valid() const noexcept;
      void set_progress(int landed, int total); // title "Copying page X of Y"; the bar's range and pos
  };
  ```
- In-memory `DLGTEMPLATE` like `PrintProgressDlg`'s (copy its four emit helpers into the anonymous
  namespace): style `DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU`,
  190 x 50 DLU, Segoe UI 9; a `msctls_progress32` item (class by name) at 10,10,170,10; a `Cancel`
  push button with id `IDCANCEL` at 70,28,50,14. Initial title `Copying`. The owner's enable state
  and focus are `MainWindow`'s, not the dialog's (spec §3.5: the owner is already disabled).
- `MainWindow.cpp:2928`'s `InitCommonControlsEx` gains `ICC_PROGRESS_CLASS` in Task 6.

- [ ] **Step 1: Implement.**
- [ ] **Step 2: Build target `litepdf`.** Expected: links (the class has no caller yet).
- [ ] **Step 3: Commit**
  ```
  git add src/ui/CopyProgressDlg.hpp src/ui/CopyProgressDlg.cpp CMakeLists.txt
  git commit -m "feat: CopyProgressDlg, the modeless copy progress window (#258, PR 2/2)"
  ```

## Task 6: `MainWindow` wiring

**Files:**
- Modify: `src/ui/MainWindow.hpp`, `src/ui/MainWindow.cpp`

**Interfaces:**
- Consumes: everything above.
- Adds to `MainWindow` (private): `std::shared_ptr<PostCoalescer> extraction_gate_ =
  std::make_shared<PostCoalescer>();` (initialised in the class, as `search_update_gate_` is at
  `MainWindow.hpp:269-270`),
  `PendingCopy pending_copy_`, `std::unique_ptr<CopyProgressDlg> copy_dlg_`,
  `HWND copy_saved_focus_ = nullptr`, `static constexpr UINT_PTR kCopyWaitTimer = 0xC0DF;`, and
  `void on_canvas_copy(); void drain_all_tabs(); void cancel_pending_copy();
  std::optional<CopyError> run_copy_steps(std::vector<CopyStep> steps, core::DocumentView* view);
  void show_copy_error(CopyError e);` plus a private `CopyEffects` implementation (a nested struct
  holding `MainWindow&` and the `DocumentView*` whose text `write_clipboard` joins).

- [ ] **Step 1: Messages and poster.** Define `WM_USER_EXTRACTION_UPDATE` and `WM_USER_COPY_CANCEL`
  (ruling 1) beside `WM_USER_FULL_SCREEN_REFIT`, with a comment each. At both observer sites
  (`WM_USER_OPEN_OK`, the password-success path) add
  `view->set_on_extraction_update(make_coalesced_poster(hwnd_, WM_USER_EXTRACTION_UPDATE, extraction_gate_));`.
- [ ] **Step 2: The drain.** `WM_USER_EXTRACTION_UPDATE`: `extraction_gate_->release()` first, then
  `drain_all_tabs()`. `drain_all_tabs()` builds the vector of every tab's view, calls
  `drain_every_view(views, &pending_copy_, GetTickCount64())`, and for each result: if the view is
  the active one, `canvas_->on_selection_drained(pages, cleared)`; then `run_copy_steps(steps, view)`,
  keeping the first error. After the loop, `show_copy_error` for that error (D12 step 5).
- [ ] **Step 3: Copy.** `IDM_EDIT_COPY`'s canvas branch calls `on_canvas_copy()`, which returns at
  once without a canvas or an active view (a posted copy with no tab), **and while
  `print_running_`** (D15: before `live_copy_text()` reads any page text; `begin_copy` keeps its own
  check for the tests); then the live text
  (`canvas_->live_copy_text()` inside `try`/`catch (const std::bad_alloc&)` → `NoMemory` box),
  `begin_copy(*view, pending_copy_, print_running_, live, GetTickCount64())`; `CopyNow` →
  `write_clipboard_text`, mapping `NoMemory`/`Unavailable` to their boxes; `Error` → its box;
  `Wait` → `run_copy_steps(steps, view)`, then its error box if any.
- [ ] **Step 4: The effects.** `begin_wait`: `copy_saved_focus_ = GetFocus(); SetFocus(nullptr);
  EnableWindow(hwnd_, FALSE);`. `start_timer`: `SetTimer(hwnd_, kCopyWaitTimer, 100, nullptr) != 0`.
  `show_dialog`: inside `try`/`catch (...)` (→ `false`), `copy_dlg_ =
  std::make_unique<CopyProgressDlg>(hwnd_, WM_USER_COPY_CANCEL, pending_copy_.serial())`; when
  `!is_valid()` reset it and return false; else `set_progress(p.landed, p.total)` with `p =
  pending_copy_.progress()`, return true. `update_progress(p)`: `copy_dlg_->set_progress(p.landed, p.total)`
  when present. `write_clipboard`: `join_text(*view->selection())` in `try` (`bad_alloc` → `NoMemory`),
  then `write_clipboard_text` mapped (`Written`/`Empty` → no error). `stop_timer`: `KillTimer`.
  `enable_owner`: `EnableWindow(hwnd_, TRUE)`. `close_dialog`: `copy_dlg_.reset()`.
  `restore_focus`: `SetFocus(copy_saved_focus_)` when `IsWindow`, then clear it.
  `show_copy_error`: `MessageBoxW(hwnd_, text, kWindowTitle, MB_OK | MB_ICONWARNING)` with ruling 2's
  texts.
- [ ] **Step 5: The timer and the cancel.** `WM_TIMER` `kCopyWaitTimer`: `drain_all_tabs()` (its
  error shown inside), then `run_copy_steps(pending_copy_.tick(GetTickCount64()), nullptr)` and its
  box. `WM_USER_COPY_CANCEL`: `run_copy_steps(pending_copy_.cancel(static_cast<std::uint32_t>(w)), nullptr)`.
- [ ] **Step 6: The guard and the loop.** First line of `WM_COMMAND`:
  `if (!pending_copy_.allows_command()) return 0;` with spec §3.5's comment (a disabled window keeps
  a focused child's keyboard focus; the canvas posts `WM_COMMAND` itself). `IDM_FILE_PRINT` also
  returns when `pending_copy_.active()` (D15). The message loop:
  ```cpp
  if (copy_dlg_ && IsDialogMessageW(copy_dlg_->hwnd(), &msg)) continue;   // before accelerators
  if (haccel_ && pending_copy_.translates_accelerators() &&
      TranslateAcceleratorW(hwnd_, haccel_, &msg)) continue;
  ```
  `InitCommonControlsEx` gains `ICC_PROGRESS_CLASS`.
- [ ] **Step 7: The interruptions** (spec §3.6): `cancel_pending_copy()` is
  `run_copy_steps(pending_copy_.interrupted(), nullptr)` (never an error). Call it first in
  `WM_DESTROY`, `WM_QUERYENDSESSION`, `WM_ENDSESSION` (for both `wParam` values, outside the
  existing `if (w)`, which keeps only `on_clean_exit`), `WM_USER_OPEN_OK`,
  `WM_USER_OPEN_FAILED`, `WM_USER_PASSWORD_PROMPT`, `WM_DROPFILES`, and in `on_tab_close_request`
  after the `print_running_` check, when `auto* t = tabs_->tab_at(index); t &&
  pending_copy_.identity().view == t->view.get()` (`tab_at` returns null for a negative or stale
  index; `close_tab` bounds-checks later). One comment at `cancel_pending_copy` lists the sites and spec §3.6's
  reason (a nested box on a disabled owner).
- [ ] **Step 8: Build `litepdf` and run the whole unit suite.** Expected: links; all pass.
- [ ] **Step 9: Debug read**: `git grep -n "take_extracted\|search().start_extraction\|search().cancel_extraction\|search().set_on_extraction_update" src/ui` prints nothing (carry-over 7).
- [ ] **Step 10: Commit**
  ```
  git add src/ui/MainWindow.hpp src/ui/MainWindow.cpp
  git commit -m "feat: MainWindow waits for a whole-document copy behind a progress window (#258, PR 2/2)"
  ```

## Task 7: Smoke rows, probe verbs, runbook, spec §4, CHANGELOG

**Files:**
- Modify: `scripts/ux-probe.ps1` (two verbs + usage lines), `scripts/smoke-test.ps1:1607-1687`
  (Rows 19 and 20, the new Row 46)
- Modify: `docs/SMOKE-MANUAL-RUNBOOK.md`, the spec's §4 (R4 sentence, new R11), `CHANGELOG.md`

**Interfaces:**
- ux-probe verbs:
  - `copy-dialog-state` → one JSON line `{present, title, owner_enabled}`: `present` is a visible
    top-level `#32770` of litepdf's thread whose `GW_OWNER` is the main window and whose title
    starts with `Copying`; `owner_enabled` is `IsWindowEnabled(main)`.
  - `copy-dialog-esc` → posts `WM_KEYDOWN`/`WM_KEYUP` `VK_ESCAPE` (0x1B) to that dialog and
    checks both `PostMessageW` results; exit 2 when there is no dialog, exit 3 when a post fails
    (unlike `send-cmd` and `Post-Key`, which discard the result: a lost Esc must not read as a
    surviving mutant). Row 46's `send-cmd` calls stay as they are; each is followed by a state wait
    (`tab-enum`) that fails on a lost post.

- [ ] **Step 1: Add the verbs, build `litepdf`, and run the §7 probes** (ruling 10), wrapped, by hand
  on strip-1000 with `LITEPDF_EXTRACT_DELAY_MS=10`; record each answer in the PR body:
  - **Esc to an inactive dialog:** Select All, Copy, wait for `present`, `copy-dialog-esc`, then
    `owner_enabled`. If posting to the dialog's HWND does not end the copy, post to its Cancel
    button (a child: `IsDialogMessageW` handles both) and say so in the verb's comment.
  - **CRLF:** `Set-Clipboard "a`r`nb"; (Get-Clipboard -Raw).Contains("`r`n")` on PowerShell 5.1.
    If false, Row 19 splits on `"\r?\n"` and says why.
  - **Foreground:** whether the dialog is `GetForegroundWindow()` after it shows (information only).
  - **Disabled-window accelerators (the §5.5 pair):** apply the pair itself — remove the
    `translates_accelerators()` check **and** move `IsDialogMessageW` after `TranslateAcceleratorW`
    — rebuild, start a pending copy (find bar closed, focus on the canvas), run `copy-dialog-esc`,
    and read `copy-dialog-state` for 5 s. If the owner stays disabled, the accelerator swallowed Esc
    (`TranslateAcceleratorW` still translates for a disabled `hwnd_`, and the `WM_COMMAND` guard then
    drops `IDM_FIND_CLOSE`): the pair is killable by Row 46 step 5. If the copy still ends, record the
    pair as runbook-only. Restore both and rebuild. (The find bar is no oracle here: the guard drops
    `IDM_FIND_CLOSE`, and an open find bar's EDIT would take Ctrl+C.)
- [ ] **Step 2: Row 19, updated** (spec §5.4): strip-1000, Ctrl+G 30, Select All, Copy; poll the
  clipboard every 100 ms until it differs from the marker, 60 s deadline; split on CRLF; 1,000
  lines; line 1 `Strip page 1 of 1000.`, line 1000 `Strip page 1000 of 1000.`, the page numbers
  increase. Print the elapsed seconds from Copy to the clipboard in the `[OK]` line (carry-over 8).
- [ ] **Step 3: Row 20, re-sequenced** (spec §5.4): page-size.pdf; Select All; barrier 40064 (wait
  for the height change); poll `menu-state 40071` until grayed (5 s); Copy; barrier 40064 back;
  the clipboard is the marker.
- [ ] **Step 4: Row 46, Copy cancelled while pending**, inside the same clipboard `try`/`finally`:
  1. `$env:LITEPDF_EXTRACT_DELAY_MS = '10'` → `Start-StripLaunch` strip-1000 → remove the variable
     (also in `finally`).
  2. `Send-ForwardedFile` strip-1000 again; wait for `tab-enum` count 2; `send-cmd` IDM_TAB_GOTO_1
     (read the id from `resources/MainMenu.rc.h`); wait for active 0.
  3. Select All, Copy; note the time; wait (5 s) for `copy-dialog-state.present`, else fail ("the
     copy dialog did not appear: the D16 hook or the 400 ms timer is broken").
  3b. Sleep until 3 s after the Copy; `copy-dialog-state.present` is still true, else fail ("the
     copy ended within 3 s: LITEPDF_EXTRACT_DELAY_MS was ignored"; ruling 9).
  4. `send-cmd` IDM_TAB_NEXT, then `copy-dialog-esc`.
  5. Wait (5 s) for `owner_enabled` and not `present`.
  6. `tab-enum` active is still 0; the clipboard is the marker.
  7. Copy again; poll (60 s) until the clipboard differs from the marker; 1,000 lines as Row 19.
  8. `send-cmd` IDM_TAB_NEXT; wait for active 1; put a fresh marker on the clipboard (tab 1 holds the
     same text as tab 0, so step 7's text cannot tell a cancelled copy from a finished one); Select
     All, Copy; wait for `present`; `Send-ForwardedFile` search.pdf; wait (10 s) for `owner_enabled`
     and not `present`; the clipboard still equals the fresh marker; `tab-enum` count is 3 (spec: a
     second instance's open cancels, through `WM_USER_OPEN_OK`). Under mutation 9 either the wait
     times out or a copy that survived finishes and overwrites the marker: both fail the step.
  `Stop-LitePDF` at the end, and **first** in the `finally`, before the clipboard is restored: on a
  failure path a copy may still be waiting, and it would overwrite the restored clipboard when it
  ends.
- [ ] **Step 5: Runbook lines** in `docs/SMOKE-MANUAL-RUNBOOK.md` (spec §5.4): a real Ctrl+Tab
  during the wait does nothing; focus returns to where it was (a pane, the canvas); Alt+Tab away and
  back while the dialog shows; F11 with the dialog showing; and the probe pair from Step 1 if it is
  runbook-only.
- [ ] **Step 6: Spec §4**: R4 gains "One FB2 tab can occupy both pool workers this way: the blocked
  one waits while the other holds `scan_mtx` for one page build, and that build first waits for
  its Scan hold, which `PriorityGate` bounds at `kScanAfterRenders` Render holds plus any
  Foreground holds (carry-over 6)." New R11: "A MuPDF allocation failure while a
  page's text is built leaves that page empty and does not fail the extraction: MuPDF reports it
  like an I/O error, and the drag's own copy (`TextPage::copy`) already behaves the same. The
  clipboard can then miss a page's text." Add a dated line to the spec's status block: PR 2 plan
  rulings amend §4 (R4, R11).
- [ ] **Step 7: CHANGELOG** under `## [Unreleased]` → `### Changed`: "In continuous scroll, Edit >
  Select All (Ctrl+A) now selects the whole document, not just the current page, and Edit > Copy
  copies all of it. A long document's text is gathered in the background; if Copy has to wait for
  it, a progress window with Cancel appears (#258)."
- [ ] **Step 8: Run the smoke, wrapped** (Global Constraints). Expected: every row `[OK]`, Rows 19,
  20 and 46 included; no new crash dumps.
- [ ] **Step 9: Commit**
  ```
  git add scripts/ux-probe.ps1 scripts/smoke-test.ps1 docs/SMOKE-MANUAL-RUNBOOK.md docs/superpowers/specs/2026-12-10-whole-document-select-all-258-design.md CHANGELOG.md
  git commit -m "test: smoke rows for whole-document Select All and a cancelled copy (#258, PR 2/2)"
  ```

## Task 8: Full suite, mutations, and the PR

**Files:** none new.

- [ ] **Step 1: Run the whole unit suite** serially; record the count.
- [ ] **Step 2: Run spec §5.5's PR 2 mutations** per `mutation-test-hygiene` (one at a time,
  marker `/* MUTANT */`, restore, rebuild, confirm green), each against its killer:
  1. `complete()` always true → `ExtractionDrain begin_copy waits for an incomplete selection then copies once`;
  2. `drain_extraction` clears before feeding `PendingCopy` (D12 order; also stands for "error box
     before the clear", which this structure cannot express: `drain_extraction` returns steps and
     `perform_copy_steps` returns the error to its caller) → `ExtractionDrain a failure reaches the copy before the clear`;
  3. `begin_copy` checks `print_running` only on the incomplete branch → `ExtractionDrain begin_copy does nothing while printing`;
  4. `begin_copy` ignores `live_text` → `ExtractionDrain begin_copy copies a stale gesture's live text`;
  5. `PendingCopy::landed` ignores the identity → `PendingCopy ignores a landed input from another view or an older generation`;
  6. `drain_every_view` drains only `views[0]` → `ExtractionDrain one spans-landed message is queued for every view`.
     This kills the helper only: `MainWindow::drain_all_tabs` building a vector of the active view
     alone would survive every test (no test builds a `MainWindow`). That wiring, like the rest of
     Task 6 outside Row 46, is a review item (spec R10); say so in the PR body;
  7. no `drain_extraction` call in `select_all()` → `PdfCanvas strip select all completes at build time` (one page, zero tasks);
  8. D4 keyed on `whole` alone → `PdfCanvas single page select all follows the page`;
  9. no cancel in `WM_USER_OPEN_OK` → Row 46 step 8 (smoke, wrapped);
  10. no `WM_COMMAND` guard → Row 46 step 6;
  11. the accelerator skip removed **and** `IsDialogMessageW` moved after the accelerators → Row 46
      step 5, or recorded runbook-only per Task 7 Step 1;
  12. `extract_delay_from_env` returns 0 → Row 46 step 3b (local-only, ruling 9).
  Record each as killed (with the failing test or row) or survived in the PR body.
- [ ] **Step 3: PR-merge gate** (risk-tiered-review, Full; `~/.claude/scripts/codex-quota.sh` first).
- [ ] **Step 4: Ask the user before pushing.** Then push and open the PR: title `feat: Select All
  selects the whole document in continuous scroll (#258, PR 2/2)`; the body links the spec and both
  plans, lists the rulings, the carry-over table, the probe answers, Row 19's measured time and the
  mutation results, and ends with `Closes #258`.
