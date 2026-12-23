# Whole-document Select All in the continuous strip (#258) — design

Status: designed in chat 2026-12-09/10. The behaviour decisions are the user's. Five Fable consults
against `4e39317` shaped them, one per design step:

1. **The Copy fork.** Fable recommended eager extraction and a progress window that appears only
   if Copy still waits after 400 ms. The user chose it.
2. **Section 1, data shape and fill.** Accepted findings: the extractor needs its own dispatcher
   owner; single-page Select All keeps the text-less early return.
3. **Section 2, Copy wait and interruptions.** Accepted findings: a disabled window keeps keyboard
   focus; `IsDialogMessageW` must run before accelerators; the clipboard write result is dropped.
4. **Section 3, testing and delivery.** Accepted findings: a second existing test pins today's
   Select All; ux-probe's `SendMessage` reads overtake posted commands.
5. **Whole-design pass.** Accepted findings: the no-op rule is keyed on the range; the mutation
   pairing; completion at build time; a failure must reach `PendingCopy` before the clear.

Spec gate (Full, routine):
- **Opus round 1** at `c9784db`, fixed in one batch:
  - the drain names no tab, so the window drains every tab under one coalescer (D9);
  - `PendingCopy`'s landed input carries the copy's identity (D14);
  - the epoch is re-checked under each lock, and Cancelled posts nothing (D11, §3.3);
  - the rig defers tasks, and the completion step moves out of `MainWindow` so a test reaches it
    (§3.4, §5.2);
  - citations corrected; the own-document departure listed (§3.7).
- **Codex lens** (terra@medium, gpt-6.1-terra@medium, luna@max, all reading `a701b97`), fixed in
  one batch:
  - Failed is absorbing; `start` resets the store under the store mutex (D11, §3.3);
  - a distinct extraction coalescer, the failed-post path, and a timer backstop (D9, §3.5);
  - the error box is shown only after the clear and the re-enable (D12);
  - D15 covers both canvas Copy branches and not the edit-control branch; `begin_copy` makes the
    copy entry testable (D13-D15);
  - the lock order `scan_mtx` then the Scan gate in both modes (§3.3);
  - three §5.5 mutations re-paired with tests that can kill them; a smoke step for a second
    instance's open; the untested hook wiring recorded (R10).
- **Fable consult on `e376221`**, fixed in one batch:
  - `begin_copy` copies a live (stale-gesture) selection at once, from `selection_copy_text`
    (#69), with a §5.2 test;
  - the `WM_COPYDATA` hook is dropped: it opens nothing itself, and the `WM_USER_OPEN_*` it leads
    to already cancels, so its mutation was unkillable; the smoke step now kills "no cancel in
    `WM_USER_OPEN_OK`";
  - Failed ends the generation by the epoch alone (no worker-side `discard`); N tasks is settled;
  - the error box waits for the whole drain loop; the timer is a `PendingCopy` action; §3.5's
    opening order is restated.

2026-12-21: the PR 2 plan rulings amend §4 (R4 gains the FB2 two-worker case, new R11).

Issue: #258. Base: `4e39317` (`origin/main`).

Related records:
- cross-page selection spec `docs/superpowers/specs/2026-12-01-cross-page-selection-168-design.md`
  (§7.1 filed this issue; D2-D4 and D13 left room for it);
- text-selection spec `docs/superpowers/specs/2026-09-16-text-selection-copy-hand-tool-design.md`;
- `project_litepdf_cross_page_selection_168`, `project_litepdf_search_own_document_130`,
  `project_litepdf_shared_doc_229`, `project_litepdf_print_tab_close_237`.

## 1. Problem

In the continuous strip, Edit > Select All selects only the current page, the one the page box
shows (#168 D13; smoke Row 19). Since #168 a drag can cross pages, but nothing selects the whole
document.

Three facts shape the design. Each was checked at `4e39317`:

- **F1. Text costs time, page by page.** A page's text build is about 2.5 ms median on pages the
  render worker has already read with a warm file cache. A tab's first build on Type3-heavy pages
  takes 140-220 ms (#168 R1). A 1,000-page document can therefore take seconds to minutes. The UI
  thread cannot build it in one go.
- **F2. Copy is synchronous.**
  - `IDM_EDIT_COPY` calls `PdfCanvas::copy_selection_to_clipboard()` (`MainWindow.cpp:2214-2220`).
  - That calls `join_text` and `set_clipboard_text`, and ignores the result (`PdfCanvas.cpp:838-843`).
  - The only progress UI is printing's `PrintProgressDlg`. It runs a nested message pump inside
    `set_progress` (`PrintProgressDlg.cpp:322-336`), which is where #237 came from.
- **F3. The password is gone after open.**
  - `DocumentView`, `Document` and `RenderEngine` take the password as a parameter only.
  - The tab's `SearchSession` is built in the `DocumentView` constructor (`DocumentView.cpp:252`),
    with its own document authenticated at that moment.
  - An extractor that opened a document later could not authenticate an encrypted PDF.

## 2. Goal and non-goals

**Goal.** In the continuous strip, Edit > Select All (Ctrl+A) selects every page of the document.
- The highlight appears at once on the current page, and on the other pages as their text is
  extracted in the background.
- Edit > Copy (Ctrl+C) puts the whole document's text on the clipboard in page order, joined as
  #168 D6 joins pages.
- The UI does not freeze. When Copy has to wait, a progress window with Cancel shows after 400 ms.

**Non-goals:**
- **Single page.** Select All there keeps selecting the current page.
- **The spread.** It still refuses selection.
- **Re-prioritising extraction on scroll** (R1).
- **A memory cap across tabs** (R7).
- **Delayed clipboard rendering** (`WM_RENDERFORMAT`). It arrives by `SendMessage`, so the UI
  thread would block until extraction ends, and so would the pasting application.

## 3. Design

### 3.1 Decisions

| # | Decision | Why |
|---|---|---|
| D1 | **Eager extraction.** Select All in the strip starts background extraction at once. Copy waits for it. If extraction is still running 400 ms after Ctrl+C, a progress window appears. | Chosen by the user on 2026-12-10. Most documents finish before the reader presses Ctrl+C, and a short wait shows no window. Paint needs every scrolled-to page's quads anyway, so a lazy, Copy-time extractor would only add a second fill policy. |
| D2 | `TextSelection` gains `bool whole`. When it is set, `span_ends` gives **every** page in `[lo_page(), hi_page()]` its full bracket `(first, last)`, and the ends' `pt` are ignored. The check comes before the same-page branch. | The selection can exist before page 0's or the last page's text is built. Both layouts share one construction path, which #168 D13 prepared. The only reader of a committed end's `pt` outside `span_ends` is Select All's own write (`PdfCanvas.cpp:812-813`). The live drag reads `live_selection`, not the committed one. |
| D3 | **Select All builds, by layout:** | |
|  | — strip: anchor page 0, extent page `page_count() - 1`, `whole`, mode Chars; | |
|  | — the strip needs `page_count() > 0`, or it builds nothing; | otherwise `extent.page` is -1 |
|  | — single page: lo = hi = the current page, `whole`. It keeps today's early return when that page has no text (`PdfCanvas.cpp:807`); | the rig test "strip select all on a text-less page makes no selection" has a paged twin in spirit, and single page builds the page synchronously anyway |
|  | — the strip has **no** early return for a text-less current page. | other pages may hold text (R8) |
| D4 | **Select All is a no-op** when the committed selection is `whole` with the same `[lo_page(), hi_page()]` the command would build. | A second Ctrl+A does not restart extraction. The rule is keyed on the range, not on the flag: single page also uses `whole`, and Ctrl+A after turning to another page must still reselect. A whole-document selection carried into single page (#168 D14) is replaced by Ctrl+A there, because the ranges differ. |
| D5 | `TextSelection::complete()` is true when every page in `[lo, hi]` has a span entry, that is when `spans.size() == hi - lo + 1`. Copy reads it. | `join_text` iterates only the entries present (`SelectionRange.cpp:38-50`). Without this check, an early Copy would silently put a truncated document on the clipboard. Every selection built today is complete: the drag writes an entry for each page that enters the range, failed builds included (`PdfCanvas.cpp:967-971`, with `page_span` returning `{}` at `:50-56`). |
| D6 | **The current page is built synchronously** at Select All, through `text_for`, as today; the extractor builds every other page. **Right after** the synchronous build, Select All runs the completion step of D12. | The highlight is instant where the reader is looking. That page is usually a hit in the #98 slot. A one-page document has nothing to extract, so no completion message would ever arrive. |
| D7 | **Extraction order:** the other visible pages first, then forward from the current page to the last, then from page 0 up to the current page. Each page is submitted once: the sweep skips the current page and the visible pages already submitted. | The reader sees the visible highlight first. Wrapping matches search's start-page order (#140). |
| D8 | **The extractor lives in `SearchSession`.** | |
|  | — It shares the session's escrow context, document, chapter table, `scan_mtx` and share mode. | F3: only that document is authenticated. Opening a third document per tab would cost an FB2 its whole parse again. |
|  | — It has its **own** dispatcher owner object, epoch and pending counter. | `discard(owner)` clears an owner's tasks in every lane (`SearchDispatcher.cpp:123-144`), and `set_query` calls it on every find-bar change (`SearchSession.cpp:387-388`). Under search's owner, a query change would strand extraction for good. |
|  | — `~SearchSession` cancels and drains it before its Step 4. | |
|  | — It uses the same lane priority as search (2). | The dispatcher serves the least recently served owner in a lane next, so search and extraction alternate. Another tab's search cannot stall a Copy the reader is waiting on. |
|  | — FB2 (`DocumentShare::Shared`) holds the gate as Scan, one page per hold. | A Render waits for at most one Scan hold. A Scan is admitted after at most `kScanAfterRenders` (4) Render holds (`detail/PriorityGate.hpp:61`), so renders are not starved. |
| D9 | **Results are pulled, not posted.** | |
|  | — The worker puts each finished `PageSpan` in a mutex-guarded store on the extractor. | |
|  | — It posts one "spans landed" message with no payload, through **one window-wide `PostCoalescer`** (`src/ui/detail/PostCoalescer.hpp`), so at most one is queued at a time. | It is the search update's shape (`MainWindow.cpp:2698-2713`, gate at `MainWindow.hpp:264-267`). No heap payload is lost when a message is never delivered, and no span is routed to a view that has closed. |
|  | — That coalescer is **its own** `std::shared_ptr<PostCoalescer>`, not `search_update_gate_`, with its own message and handler. The poster captures the `HWND` and the `shared_ptr` by value, never `this`. | The search handler refreshes the active view only, so sharing its gate would swallow another tab's extraction post. Worker tasks may outlive the window (`MainWindow.cpp:2698-2700`). |
|  | — A failed `PostMessageW` takes the search poster's path: `post_failed()`, claim, post once more (`MainWindow.cpp:2706-2713`). | `PostCoalescer.hpp:32-36`: after a failed post nothing is queued, and a claim that lost to it relied on that message. A second failure gives up; the pending copy's timer is then the backstop (§3.5). |
|  | — The handler calls `release()` first, then **drains every tab's extractor**, not one tab's. | The message names no tab. With one coalescer, tab A's final post can find the gate held by tab B's message and post nothing. Draining every tab after `release()` still reaches A's state, which the coalescer's release-before-read contract guarantees. A drain of an idle extractor is one mutex and an empty result. |
|  | — Each drain moves the store into that tab's committed selection through a new `DocumentView` mutator, which does not bump the generation (D10). | |
|  | — It repaints only when a drained page is on screen. | |
| D10 | **The selection generation.** | |
|  | — `DocumentView::set_selection` and `clear_selection` (`DocumentView.cpp:527-533`) bump a generation counter. | A dead selection's queued tasks must not each still build a page. |
|  | — Each bump also cancels the extractor: epoch, then `discard(extractor_owner)`, as `set_query` does. | |
|  | — Extracted spans carry their generation, and the drain drops a mismatch. | |
|  | — An in-place span insert is safe: `std::map` keeps other nodes' addresses, and every holder of `&*committed` is transient within one handler. | Those holders are `painted_selection()` inside paint, `PdfCanvas.cpp:834` and `MainWindow.cpp:1909`. |
| D11 | **The extractor has exactly three terminal states:** completed, cancelled and failed. Completed and failed each post one final "spans landed". Cancelled posts nothing. | A pending copy must always learn the outcome. Search's own precedent leaves a generation partial forever when `submit` throws (the comment above the `fetch_add` in `SearchSession.cpp`). Cancellation always starts on the UI thread, from a generation bump (D10), so the UI side already knows; a post would only race the next generation. |
|  | — Failed means every stop that is not completion or cancellation: `std::bad_alloc` from `materialize_span`, a throwing `submit`, and so on. | |
|  | — **Failed is absorbing.** Recording it, under the store mutex, also bumps the extractor epoch, so no later span or Completed is recorded for that generation. The queued tasks are not discarded from the worker: each returns at its first epoch check, and `discard` stays on the UI thread, as in search. | Otherwise a page after the failing one could still be stored and the last one could report Completed, giving two terminal outcomes. |
|  | — A Scan gate that refuses the acquire (`std::system_error`, FB2) is a failed page build, not Failed: an empty span. | Search treats the same refusal as a page with no hits (`SearchSession.cpp:486-497`). |
|  | — **Every result is generation-tagged and epoch-checked before it is recorded.** A span or a terminal state is stored only if the extractor epoch still equals the task's, re-checked under the store mutex. | A task that passed its first epoch check can still throw after a newer `start`. Without the re-check its Failed would land on the new selection and clear it. Search does the same re-check under its state mutex (`SearchSession.cpp:516-523`). |
|  | — A page whose build fails is **not** a failure: it gets an empty span and counts as done. | #168 D7 and R10. `TextPageAccess::build` is `noexcept` and returns an empty handle (`Document.cpp:1226`). |
| D12 | **Completion step.** It is one function outside `MainWindow`, `drain_extraction(DocumentView&, PendingCopy*)` in a new `src/ui/detail/ExtractionDrain.{hpp,cpp}`, so a unit test reaches it (§5.2). `MainWindow`'s handler calls it per tab, and `select_all()` calls it once (D6). It runs, in this order: | Clearing first would bump the generation, and a pending copy would take its plain cancel branch. The "Not enough memory" box would then never show. The generation compare stays as a backstop. |
|  | 1. drain; | |
|  | 2. compute the outcome: complete with text, complete and empty, failed, or still running; | |
|  | 3. feed `PendingCopy`; | |
|  | 4. only then, for complete-and-empty or failed, clear the selection; | Complete-and-empty mirrors `commit_live_selection` (`PdfCanvas.cpp:996-1001`): "Keeping an empty selection would enable Copy for nothing". |
|  | 5. return the `PendingCopy` actions. `MainWindow` performs them **after** `drain_extraction` returns, and shows any error box **last**: after the owner is re-enabled, the timer is stopped, and, in the handler, after the loop over every tab has finished. | `MessageBoxW` runs a nested loop (`MainWindow.cpp:2387`). Shown before the clear, it would let a re-entrant command act on the failed selection. |
| D13 | **Copy.** The canvas branch of `IDM_EDIT_COPY` calls one function, `begin_copy` in `ExtractionDrain`, which decides: refuse (D15), copy now, or wait. It takes the `DocumentView`, the `PendingCopy`, `print_running`, and the live selection's text when a gesture is live (`std::optional<std::string>`, from `PdfCanvas::selection_copy_text`). | The decision is then a unit test, not `MainWindow` code (§5.2). |
|  | — **A live selection copies at once**, its text from `selection_copy_text()` as today (#69, `PdfCanvas.cpp:820-835`). | A stale gesture's extent exists only in the live selection: a double-click drag committed its press-time word, and a Chars drag's press cleared the committed one (`PdfCanvas.cpp:1079`). A live and an incomplete whole selection never coexist, because a press clears the committed selection. |
|  | — A complete selection copies at once, as today. | |
|  | — The clipboard write's result is checked, and `std::bad_alloc` is caught around `join_text`, the UTF-16 conversion and the write. Either failure shows a message box. | Today the result is dropped, `OpenClipboard` is tried once (`Clipboard.cpp:19`), and nothing catches a throw. A silent no-copy after a long wait is the failure this design exists to avoid. |
|  | — An incomplete selection enters the pending copy (§3.5). | |
| D14 | **`PendingCopy` is a pure state machine**, with no Win32. | Every rule of §3.5 and §3.6 becomes a unit test. No unit test builds a `MainWindow`. |
|  | — Inputs: start, with `print_running` as an input; 400 ms elapsed; spans landed, with the D12 outcome **and the identity of the view it came from** (the `DocumentView*` token and the generation); cancel; interrupted. | |
|  | — A landed input whose identity differs from the pending copy's is ignored. | Every tab is drained (D9). Without the identity, tab B completing while tab A's copy waits would write A's incomplete text, or show a false error box. |
|  | — It also answers two questions: is this `WM_COMMAND` allowed, and should accelerators be translated. | |
|  | — Outputs are actions: start the timer, stop the timer, write the clipboard, show the dialog, update the progress, close the dialog, re-enable the owner, restore focus, show the error box. | |
|  | — `MainWindow` maps each action to one Win32 call. | |
| D15 | **Print and copy refuse each other.** While `print_running_` is set, the canvas branch of `IDM_EDIT_COPY` does nothing, **whether the selection is complete or not**; and `IDM_FILE_PRINT` is refused while a copy is pending. | Both disable the owner and own the window's modality. A complete selection must not slip past the rule through the copy-now branch. |
|  | — The edit-control branch (`focused_edit_control()` → `WM_COPY`, `MainWindow.cpp:2214-2217`) is outside D15 and `PendingCopy`, and unchanged. | It copies an edit box's own text, synchronously; nothing waits. |
|  | — The progress dialog's Cancel sends `WM_COMMAND` to the dialog's own procedure, not the main window's, so the §3.5 guard does not block it. | |
| D16 | **Test hook.** | |
|  | — An environment variable gives a per-page extraction delay. The plan fixes its name, with prefix `LITEPDF_`. | Without it the smoke row cannot be sure the dialog appears on a fast machine. |
|  | — It is read once and clamped to at most 50 ms. | |
|  | — It is ungated: it is read in every build. | `LITEPDF_NO_RESTORE` is the precedent: an ungated read (`MainWindow.cpp:1225-1232`). The release workflow runs the same smoke script (`release.yml:68`, `-ExpectRelease`). |
|  | — The worker sleeps **outside** `scan_mtx` and the FB2 gate, and re-checks the epoch after the sleep. | |

### 3.2 Data model — `src/core/TextSelection.hpp`

```cpp
struct TextSelection {
    SelEnd     anchor{};
    SelEnd     extent{};
    SelectMode mode = SelectMode::Chars;
    // #258 D2: every page in [lo_page(), hi_page()] covers its whole text; the
    // ends' pt are ignored. Select All sets it; a drag never does.
    bool       whole = false;

    std::map<int, PageSpan> spans;

    int  lo_page() const noexcept;
    int  hi_page() const noexcept;
    const PageSpan* span(int page) const noexcept;
    // #258 D5: every page in [lo_page(), hi_page()] has an entry.
    bool complete() const noexcept;
};
```

- `span_ends` (`SelectionRange.cpp:7`) checks `whole` first:
  - it returns `(first, last)` from `full_range`;
  - it returns false when the page has no text, and the caller stores an empty span (#168 D3).
- The header comment "Select All is an ordinary selection whose points bracket the page's text"
  is rewritten to describe `whole`.

### 3.3 The extractor — `src/core/SearchSession.{hpp,cpp}`

**Public API** (UI thread):
- **start.** It takes the selection's generation, the page range, the visible pages and the
  current page.
  - Under the store mutex, it bumps the extractor epoch and resets the store, so a worker's
    check-and-store (step 4 below) is atomic with it.
  - It discards the extractor owner's queued tasks.
  - It submits work in D7's order.
- **cancel.** The same epoch bump and store reset under the store mutex, then the discard.
- **drain.** It returns the landed `(page, PageSpan)` pairs and the terminal state, if one was
  reached.
- **The observer.** It is the coalesced post (D9).

**Worker step** (one page):
1. If the D16 delay is set, sleep it, outside every lock.
2. Check the epoch.
3. Take `scan_mtx` **in both modes**, and **check the epoch again**: the task may have waited
   there while a newer `start` superseded it. This is search's check #1b
   (`SearchSession.cpp:473-482`). In Shared mode, also take one Scan hold of the shared gate,
   **inside** `scan_mtx`: search's lock order (`SearchSession.cpp:482-497`). Then:
   - build the page's `TextPage` through `detail::TextPageAccess::build` (`Document.cpp:1226`);
   - run `page_span` with `with_text = true` (`whole` gives `(first, last)`);
   - drop the handle.
4. Under the store mutex, **check the epoch a third time**, then store the span (D11).
5. Post through the window-wide coalescer (D9).

**Terminal states** (D11):
- **Completed:** the last page is stored. One final post.
- **Cancelled:** the epoch moved. Nothing is recorded or posted; the generation bump that cancelled
  it already happened on the UI thread.
- **Failed:** a throw escaped a step, or `submit` threw. The store records it under the D11 epoch
  check, which also ends the generation (absorbing), and one final post goes out.

**Test seam.** Like search's existing seam, the extractor takes a test-only hook that can make the
build of a chosen page throw. It is how §5.1 and §5.2 reach the Failed state without exhausting
memory.

**`~SearchSession`.** It cancels the extractor exactly as it cancels the scan, in Steps 1-3:
epoch, then discard, then a wait for any task in flight. Its Step 3 comment, which says the pool
runs at most one task of this session at a time, is rewritten. With two owners on one tab, both
pool workers can be on that tab, one of them blocked on `scan_mtx` (R4).

**N tasks**, one per page, submitted in D7's order, as search queues its pages. The §5.1
absorbing and each-page-once tests assume it.

One plan item stays open:
- whether a handle dropped on the worker meets the clone-outlives-root hazard
  (`reference_litepdf_mupdf_clone_outlives_root_uaf`).

### 3.4 Canvas — `PdfCanvas.cpp` / `PdfCanvasStrip.cpp`

**`select_all()`:**
1. `can_select_all()` gate and `cancel_stale_gesture()`, as today.
2. Build the D3 selection. If D4 makes it a no-op, return.
3. Build the current page's span synchronously, with text, through `text_for`. A
   `std::bad_alloc` from `materialize_span` here ends Select All with no selection change.
4. `set_selection`. This bumps the generation and cancels any extraction.
5. Strip only: start the extractor for the remaining pages, with the visible pages from the strip
   layout.
6. Call `drain_extraction` once (D12). It covers a one-page document and a complete selection.
7. Invalidate.

**The drain** happens on the "spans landed" message. `MainWindow` calls `release()` on the
coalescer, then `drain_extraction` (D12) for **every** tab, with the pending copy when one exists.
- Background tabs are drained too: extraction does not stop on a tab switch.
- `drain_extraction` inserts the spans, runs D12 and reports which pages landed.
- The canvas is invalidated only if the tab is active and a landed page is on screen.

**Paint is unchanged.** It is `sel->span(page)` and nothing else (`PdfCanvasStrip.cpp:999-1041`,
`PdfCanvas.cpp:2639`). A page with no entry yet paints no highlight.

### 3.5 Copy — `PendingCopy` (new, pure) and `MainWindow`

**`IDM_EDIT_COPY`** (canvas branch), through `begin_copy` (D13):
- **Printing is running:** do nothing (D15).
- **A gesture is live:** copy its text at once (#69).
- **The selection is complete:** copy at once, with D13's error handling.
- **It is incomplete:** start `PendingCopy` with the copy's identity: the `DocumentView*`, used as
  a compare-only token and never dereferenced after a pump, and the selection generation.
  `MainWindow` then:
  1. saves `GetFocus()`, then calls `SetFocus(nullptr)`;
  2. disables the main window;
  3. starts a **periodic** timer (about 100 ms), which runs until the copy ends.
  - If the timer or, later, the dialog cannot be created, the copy is cancelled, the owner is
    re-enabled, and an error box says the text could not be copied. The owner is never left
    disabled with nothing to end the wait.

**While pending:**
- **`WM_COMMAND`** is refused at its top, unconditionally, when `PendingCopy` says so. Control
  notifications are refused too, which is harmless with focus removed.
  - This is the real chokepoint. A disabled window keeps a focused child's keyboard focus. The
    canvas's Ctrl+Tab and Ctrl+W fallback posts `WM_COMMAND` straight to the main window
    (`PdfCanvas.cpp:1429-1440`).
  - Fable checked the focus behaviour with an off-screen probe: focus stays after `EnableWindow`.
- **The message loop** skips `TranslateAcceleratorW`. It calls `IsDialogMessageW` for the progress
  dialog **before** the accelerator call.
  - Esc is a bare accelerator (`MainWindow.cpp:2996`). It would otherwise run `IDM_FIND_CLOSE`.
- **The 400 ms check** runs in `WM_TIMER` and in the drain handler. `WM_TIMER` is delivered only
  when no posted message is queued.
- **Each timer tick also drains every tab** (D12), as the handler does. It is the backstop for a
  final post lost to a second failed `PostMessageW` (D9): the copy still learns its outcome.

**The dialog** appears at 400 ms if the copy is still incomplete. It is:
- modeless, owned by the main window, and centred on it (#268; `DS_CENTER` when it is minimised);
- titled "Copying page X of Y", where X is the pages landed and Y the page count;
- fitted with a progress bar and a Cancel button.

The owner is already disabled when the dialog opens (step 2 above), so only the closing order
matters, and it is `PrintProgressDlg`'s (`src/printing/PrintProgressDlg.cpp:338-343`):
- enable the owner, then destroy the dialog, so activation returns to the owner;
- restore the saved focus if `IsWindow`, so focus returns to the find box when it was there.

Progress updates come from the drain. There is no nested message pump. Full screen (F11) needs
nothing extra: an owned popup stays above its owner.

**Endings:**
- **Completed with text:** `join_text` and one clipboard write, with D13's error handling. Then
  close.
- **Completed and empty:** close. Nothing is copied.
- **Failed:** close and re-enable. Then, last (D12 step 5), show "Not enough memory to copy the
  text."; for a throwing `submit`, the plan settles a matching message.
- **Cancel, Esc, or the dialog's close box:** close and re-enable. The clipboard is untouched.
  The selection and the extraction go on, so the next Ctrl+C is usually instant.
- **The generation changed** (backstop): close and re-enable.

### 3.6 Interruptions while a copy is pending

The user's own input cannot reach the window (§3.5). What remains:

| Source | Rule |
|---|---|
| `WM_DESTROY` (taskbar close; there is no `WM_CLOSE` case, so `DefWindowProc` destroys) | cancel the copy first |
| `WM_QUERYENDSESSION`, `WM_ENDSESSION` | cancel, then proceed as today |
| `WM_USER_OPEN_OK`, `WM_USER_OPEN_FAILED`, `WM_USER_PASSWORD_PROMPT` (opens in flight, the restore chain, and a second instance's open: `WM_COPYDATA` itself opens nothing and shows no UI, it only starts `open_tab_async`, `MainWindow.cpp:2874-2907`) | cancel first |
| `WM_DROPFILES` | cancel first |
| `on_tab_close_request` (`MainWindow.hpp:171`: "the one path that destroys a tab") for the copy's tab | cancel, then let the close proceed; unlike print, nothing holds the Document across a pump |
| bad_alloc on the worker | D11 failed, then the D12 order |

- **Why cancel first.** Those handlers can run `MessageBoxW` or the password prompt on the
  disabled owner (`MainWindow.cpp:2394`, `:2465`, `:2505`). A copy that completed inside that
  nested loop would re-enable the owner under a live modal box.
- **The full list was checked.** The other `MessageBoxW` sites:
  - `:1265` is the restore offer, before the message loop starts;
  - `:1641` is `WM_DROPFILES`, listed above;
  - `:1975` and `:2174` are inside `WM_COMMAND`, which the guard blocks.

### 3.7 Departures from the #168 spec (deliberate)

- **D1 and D5 there:** a `whole` selection ignores its ends' points.
- **D7 there** (pages are materialised synchronously, on the UI thread): no longer holds for a
  whole-document selection.
- **D13, R3 and smoke Row 19 there:** Select All in the strip now selects the document.
- **The `TextSelection.hpp` comment on Select All** is rewritten.
- **§7.1 there, and issue #258, ask for an extractor with its own document.** This design shares
  the tab's `SearchSession` document instead (D8): only that document is authenticated (F3), and
  an FB2 cannot cheaply open another. The epoch cancel the issue asks for is kept.
- **Two tests in `test_canvas_cross_page_selection.cpp`** are rewritten on purpose:
  - "PdfCanvas strip select all selects the current page" (`:127`);
  - "PdfCanvas strip select all on a text-less page makes no selection" (`:141`).

## 4. Accepted behaviour (written down, not changed)

| | |
|---|---|
| R1 | Extraction is not re-prioritised on scroll. After a far jump in a large document, pages show no highlight until the extractor reaches them: about 2.5 s for 1,000 pages at the median, longer for slow pages. A #140-style on-screen-first turn can come later. |
| R2 | After Ctrl+C on an incomplete selection, keys and clicks do nothing for up to 400 ms, then the dialog shows. The mouse wheel may still scroll the canvas: it changes no selection. The find bar's debounce timer and search updates keep running: neither touches the selection. |
| R3 | A tab close waits for at most one page build in progress (up to about 220 ms on a slow page), plus one D16 delay when the hook is set. The text build cannot be cut short: `TextPageAccess::build` takes no cookie (`Document.cpp:1226-1228`). Search's hit scan does pass one; its text-less formats wait the same way. |
| R4 | Search and extraction on one tab take turns on one document. Both pool workers can be on that tab, one blocked on `scan_mtx`. One FB2 tab can occupy both pool workers this way: the blocked one waits while the other holds `scan_mtx` for one page build, and that build first waits for its Scan hold, which `PriorityGate` bounds at `kScanAfterRenders` Render holds plus any Foreground holds (carry-over 6). |
| R5 | FB2 extraction runs as Scan holds, so it is slower than in a PDF while the strip renders. |
| R6 | A bad_alloc in extraction with **no** copy pending clears the selection with no message box: the highlight vanishes. One debug log line records it. |
| R7 | There is no memory cap across tabs. Text is a few KB per page, so 5,000 pages is tens of MB per tab holding a whole-document selection. The Copy briefly holds three more copies: UTF-8, UTF-16 and the `GlobalAlloc` block. A page's quads are capped by `kSelectionQuadsMax` (65,536; `Document.cpp:1059`). |
| R8 | In the strip, Select All on a text-less current page still builds the selection. Copy is enabled, and nothing is highlighted until other pages land. If no page has text, the selection is cleared on completion. |
| R9 | A whole-document selection carried into single page (#168 D14) paints the shown page's part. Copy copies all of it, and waits if it is incomplete. Ctrl+A there replaces it with the current page (D4). |
| R10 | The **wiring** of most §3.6 hooks has no automated test: `WM_DESTROY`, `WM_QUERYENDSESSION`/`WM_ENDSESSION`, `WM_USER_OPEN_FAILED`, `WM_USER_PASSWORD_PROMPT`, `WM_DROPFILES` and `on_tab_close_request`. No unit test builds a `MainWindow`, and no smoke verb can raise them mid-copy. `PendingCopy`'s reaction to each is unit-tested (§5.3), `WM_USER_OPEN_OK`'s wiring is smoke-tested (§5.4), and the rest rely on review. The atomicity of `start` with a worker's check-and-store (§3.3) is likewise a review item: no deterministic test can interleave inside one mutex. |
| R11 | A MuPDF allocation failure while a page's text is built leaves that page empty and does not fail the extraction: MuPDF reports it like an I/O error, and the drag's own copy (`TextPage::copy`) already behaves the same. The clipboard can then miss a page's text. |

## 5. Testing

### 5.1 Core unit tests

- **`whole`:**
  - every page in range gets `(first, last)`, the one-page case included;
  - a text-less page gets an empty span;
  - `complete()`;
  - `join_text` in page order.
- **The extractor**, driven by `DeferredDispatcher` (`tests/unit/search_test_kit.hpp:109`):
  - D7's order, with the current page skipped;
  - a new generation cancels the extractor and discards its queued tasks;
  - **a find-bar `set_query` does not discard extraction tasks** (regression guard for D8);
  - `~SearchSession` drains the extractor;
  - a failed page build gives an empty span and completes;
  - a throw (through the §3.3 test seam) gives the Failed state and one final post;
  - **a stale task records nothing:** a generation-1 task that throws, or finishes its build, after
    a generation-2 `start` leaves no span and no Failed for generation 2 (D11's re-check);
  - **a selection change alone cancels:** start extraction through `DocumentView`, then call
    `set_selection` or `clear_selection` with **no** new `start`; the queued tasks are discarded and
    a task already past `submit` builds and records nothing (D10);
  - **Failed is absorbing:** queue several pages, make an early one throw through the seam, run
    every remaining task, drain: exactly one Failed, no span after it, no Completed;
  - a refused Scan gate (FB2) gives an empty span, not Failed;
  - each page is submitted once (D7), so no page is built twice;
  - FB2 Shared mode;
  - the D16 delay is applied before the epoch check and outside the locks: a task superseded during
    its sleep builds nothing.
- **On a real `ThreadPoolDispatcher`:** search and extraction on one tab alternate. A
  `DeferredDispatcher` runs tasks by index and cannot show the lane behaviour.
- **`DocumentView`:**
  - `set_selection` and `clear_selection` bump the generation;
  - the span insert does not.

### 5.2 Canvas rig — `tests/unit/test_canvas_cross_page_selection.cpp` and a new file if it grows

**The rig must defer extraction.** Today it builds every `DocumentView` with an `InlineDispatcher`
(`tests/unit/CanvasRig.hpp:281`, `:496`), which runs each task inside `submit`, so `select_all()`
would finish all extraction before returning and every "lands later" test below would pass
vacuously. The rig gains an option to build its view on a `DeferredDispatcher`
(`search_test_kit.hpp:109`). The test runs tasks explicitly, then stands in for `MainWindow` by
calling `drain_extraction` (D12) itself.

- **Strip Select All:**
  - the current page is highlighted at once, and the drained pages land later;
  - a landed page on screen repaints, and one off screen does not;
  - after completion, `selection_copy_text()` returns every page in order (strip-1000: 1,000
    lines).
- **The two rewritten tests** (§3.7).
- **`page_count() > 0` guard.**
- **D4:**
  - a second Ctrl+A on a whole-document selection is a no-op, and extraction is not restarted;
  - in single page, Ctrl+A on page 0, then on page 1, gives `anchor.page == 1`.
- **Extraction survives** a layout switch, a zoom, a rotation and a tab switch. The drain reaches
  a background tab's view.
- **"Spans landed" is coalesced:** one message is queued at a time, and a drain after `release()`
  still reaches a second tab whose post found the gate held (D9).
- **`drain_extraction` with a `PendingCopy`** (D12): a Failed injected through the §3.3 seam
  reaches the copy as Failed **before** the selection is cleared; when `drain_extraction` returns,
  the selection is already cleared and the returned actions end with the error box. A
  complete-and-empty outcome reaches it as completed-empty.
- **`begin_copy`** (D13, D15):
  - with one of two pages landed, it returns "wait" and writes nothing; after the second lands and
    is drained, the copy writes the full text once (the partial-copy test);
  - with `print_running` true it does nothing, for a complete selection and an incomplete one.
  - with a stale double-click drag live (the committed selection is the press-time word), it
    copies the live range's text (#69); the existing tests at
    `test_canvas_cross_page_selection.cpp:183` and `:485` call `selection_copy_text` directly
    and would not see `begin_copy` read the committed selection instead.
- **A document with no text:** the selection exists before the drain and is gone after it. This
  test owns the distinction smoke Row 20 cannot make.
- **D6 completion at build time:** a one-page text-less document in the strip has no selection
  after `select_all()`. The plan decides between a fixture and a rig-built document.
- **Single page:** behaviour unchanged.

### 5.3 `PendingCopy` unit tests

Each rule of §3.5 and §3.6 has its own test:

- start refused while printing, and `IDM_FILE_PRINT` refused while pending;
- the command and accelerator answers while pending;
- completion before 400 ms: no dialog;
- completion after 400 ms: the dialog shown, then closed;
- completed empty, failed, cancel, and generation changed;
- a landed input from another view, or from an older generation, is ignored: `start(A, 1)`, then
  `landed(B, completed with text)`, emits no clipboard write (D14);
- one "interrupted" case per §3.6 entry point;
- a clipboard write failure and a bad_alloc each show the error box once.

### 5.4 Smoke (`scripts/smoke-test.ps1`, `scripts/ux-probe.ps1`)

- **Row 19, updated on purpose.**
  1. Open strip-1000.pdf; page n holds `Strip page n of 1000.` (`generate-strip-fixtures.py:153`).
  2. Ctrl+G 30, Select All, Copy.
  3. Poll until the clipboard differs from the marker. There is one write, so no partial state
     exists. The deadline is 60 s.
  4. Split on CRLF. Check 1,000 lines, the first and last lines, and increasing page numbers.
  - The row does not claim to exercise the dialog.
- **Row 20, re-sequenced.**
  1. page-size.pdf, which has 2 pages and no `Tj`/`TJ` on either.
  2. Select All.
  3. A barrier (40064), waiting for the height change.
  4. Poll until Copy is grayed.
  5. Copy.
  6. A barrier, waiting for the height change.
  7. The clipboard is unchanged.
  - `menu-state` reads through a cross-thread `SendMessage` (`ux-probe.ps1:300`). That is serviced
    ahead of posted commands, so without a barrier the row could read the state before Select All.
- **New row: Copy cancelled while pending.**
  - Set the D16 variable just before this row's launch and remove it right after. `$env:` is
    inherited by every later launch.
  - ux-probe gains two verbs:
    - one finds the owned progress dialog and **posts `VK_ESCAPE`** to it. A posted key goes
      through the message loop, so it also proves the `IsDialogMessageW`-first order;
    - a state verb: dialog present, owner enabled.
  - Sequence:
    1. Open two tabs first, because a tab's open now cancels a copy.
    2. Select All, then Copy.
    3. Assert the dialog is present. A broken hook then fails loudly.
    4. Post a tab-switch command, then post Esc.
    5. Wait until the owner is enabled again. One thread's posted messages are dequeued in order,
       so the tab switch has been handled by then. `TCM_GETCURSEL` is also a `SendMessage` read.
    6. Read the active tab and the clipboard: both are unchanged.
    7. Copy again, and poll until the clipboard differs from the marker. It holds the full text.
    8. **A second instance's open cancels** (through `WM_USER_OPEN_OK`). On the second tab: Select All, Copy, assert the dialog is
       present. Launch a second litepdf instance with a third fixture. Wait until the owner is
       enabled again; the dialog is gone, the clipboard still holds step 7's text, and the tab
       count rose by one.
- **`docs/SMOKE-MANUAL-RUNBOOK.md` lines**, for what no posted message can show:
  - a real Ctrl+Tab during the wait;
  - focus returning to the find box;
  - Alt+Tab away and back while the dialog shows;
  - F11 with the dialog.

### 5.5 Mutation

Each mutation runs per `mutation-test-hygiene`:

- the extractor submits under search's owner: the `set_query` regression test fails;
- no cancel on a generation bump: the §5.1 selection-change-alone test fails (the stale-task test
  cannot kill it: its own `start` discards);
- `complete()` always true: the §5.2 `begin_copy` partial-copy test fails;
- Failed not absorbing: the §5.1 absorbing test fails;
- the error box shown before the clear: the §5.2 `drain_extraction` Failed test fails;
- `begin_copy` skips the print check on the complete branch: the §5.2 print test fails;
- `begin_copy` ignores the live text: the §5.2 stale-gesture test fails;
- no cancel in `WM_USER_OPEN_OK`: the §5.4 step 8 fails;
- no D12 order (clear before feeding `PendingCopy`): the §5.2 `drain_extraction` Failed test
  fails;
- the current page is not skipped, or a visible page is submitted twice: the §5.1 each-page-once
  test fails;
- no epoch re-check under the store mutex: the §5.1 stale-task test fails;
- `PendingCopy` ignores the landed input's identity: the §5.3 other-view test fails;
- the handler drains only one tab: the §5.2 second-tab coalescer test fails;
- no completion step in `select_all()`: the one-page text-less test fails;
- D4 keyed on the flag: the single-page page-0-then-page-1 test fails;
- no `WM_COMMAND` guard: **only the new smoke row** kills it, through its tab-switch step;
- the accelerator skip removed **and** `IsDialogMessageW` moved after the accelerators, together:
  the Esc step fails. Each alone is recorded as equivalent, because the other mechanism still
  delivers Esc. Whether the pair is killable depends on `TranslateAcceleratorW` still translating
  for a disabled `hwnd_` (§7); if it does not, the pair is recorded as untested by the smoke and
  left to the runbook;
- the D16 hook ignored: the dialog-present assert fails.

## 6. Delivery — two PRs

1. **Core, behaviour unchanged.**
   - `whole` and `complete()`. `select_all()` builds through `whole` in both layouts, still with
     lo = hi = the current page, so behaviour is identical.
   - The extractor in `SearchSession`, with the D16 hook and the §3.3 test seam.
   - The `DocumentView` generation and span insert.
   - §5.1.
   - Row 19 is unchanged.
2. **User-facing.**
   - Strip Select All becomes whole-document (D3, D4, D6).
   - `drain_extraction`, `begin_copy`, the extraction coalescer and handler (§3.4, D9, D12, D13),
     `PendingCopy`, the periodic timer, the progress dialog and the §3.6 hooks.
   - The rig's deferred-dispatcher option (§5.2).
   - D13's clipboard error handling.
   - §5.2-§5.4: Rows 19 and 20, the new row and the ux-probe verbs.
   - The runbook lines and a CHANGELOG entry under Unreleased.

Each PR has its own plan, written after the previous one merges, and passes its own PR-merge gate.
#168 PR 3 (auto-scroll) also touches `PdfCanvas`. There is no logical dependency: whichever lands
second rebases.

## 7. Open items for the plan

These are measured or decided when the plan is written:

- **strip-1000 extraction time.** It sets Row 19's deadline, and shows whether the dialog ever
  appears without the hook.
- **The `IsDialogMessageW` checks:**
  - whether it turns a posted `WM_KEYDOWN VK_ESCAPE` into `IDCANCEL` when the dialog is not the
    active window;
  - whether `Get-Clipboard -Raw` on PowerShell 5.1 keeps CRLF;
  - whether the dialog takes the foreground from the smoke console;
  - whether `TranslateAcceleratorW` still translates a bare Esc for a disabled `hwnd_` (§5.5).
- **Focus restore:** a ux-probe verb or a runbook line only.
- **The clone-outlives-root check** for a handle dropped on the worker (§3.3).
- **Names:**
  - the "spans landed" message number (`WM_USER + 20` is the next free value above `+ 19`);
  - the D16 variable's name;
  - the error text for a throwing `submit`.
