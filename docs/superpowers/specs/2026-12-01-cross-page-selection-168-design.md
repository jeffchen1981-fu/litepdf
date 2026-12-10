# Text selection across pages (#168) — design

Status: designed in chat 2026-12-01. The behaviour decisions are the user's. Two Fable consults
against `228e988` informed them: the auto-scroll fork and the Select All fork.
Spec gate (Full, routine):
- **Opus round 1**, fixed in `9d09848`: D11 marks the gesture moved; auto-scroll steps from moves,
  with an inside band and a per-step time base; failed builds are cached; the consumer list and
  test rows were completed.
- **Codex lens** (terra, gpt-6.1-terra and luna, all reading `9d09848`), fixed in one batch:
  - D11 re-maps after every strip change, zoom included;
  - a failed anchor is refused at the press;
  - a gesture-wide failed-pages set;
  - the previous extent keeps its handle;
  - CMake lists;
  - arming does not reset the step clock;
  - test rows for stale Copy, timer dispatch and destroy, and the spread.
- **Fable review at `4d0f4df`** (user-requested), fixed in place:
  - an auto-scroll step always ends in `strip_after_change` (the strip's scroll-input contract);
  - a press inside an auto-scroll band does not scroll until the band is entered from the middle;
  - D9 clamps the pointer to the viewport;
  - D11 has a 1 pt tolerance;
  - the Copy text is computed apart from the clipboard;
  - an Impl clock, a sync build counter and a damaged fixture with text;
  - unworkable test rows replaced;
  - R1's figures corrected, R11 and R12 added.
- **R1 follow-up** (Fable, at `1bbabb9`): bounding the jump does not need deferred pages. The user
  chose D15 on 2026-12-02 (Home and End are ignored mid-drag) over an unbounded End, and R1 was
  rewritten.
Issue: #168. Base: `228e988` (`origin/main`).
Related records:
- text-selection spec `docs/superpowers/specs/2026-09-16-text-selection-copy-hand-tool-design.md`
  (R2 deferred cross-page selection to #55; §2 gives the raw-point rule; §3.3 says the paint path
  stays MuPDF-free);
- continuous-scroll spec `docs/superpowers/specs/2026-10-22-continuous-scroll-design.md` (U5, §7.1);
- `project_litepdf_text_selection_shipped` and `project_litepdf_continuous_scroll_55`.

## 1. Problem

A selection is bound to one page. `TextSelection` (`src/core/TextSelection.hpp:32-47`) holds one
`int page`. In the continuous strip a drag binds to the page under the cursor at the press. Every
move maps the pointer through **that** page's drawn rect (`PdfCanvas.cpp:1017-1029`), and
`canvas_dip_to_page_point` clamps the result to that page. So a passage that runs across a page
break cannot be selected or copied in one gesture. The strip is the default layout since v1.6.0.

Three facts about today's code shape the design. Each was checked at `228e988`:

- **F1 — the selection's end moves only on a mouse move.** `live_selection->extent` has one
  writer, `on_mouse_move` (`PdfCanvas.cpp:1029`).
  - A wheel, a key or a scroll-bar step mid-drag moves the content under a still pointer and
    leaves the selection where it was.
  - `strip_after_change` (`PdfCanvasStrip.cpp:578-584`) refreshes only the cursor.
- **F2 — a strip scroll never cancels a drag.** `set_strip_current_page`
  (`PdfCanvasStrip.cpp:552-559`) skips `cancel_gesture` by design (continuous-scroll spec §3.4).
  `change_current_page`, which does cancel, is reached in the strip only from the layout carry
  (`:441`, `:443`).
- **F3 — only the current page's text is cached.** `DocumentView::text_for`
  (`DocumentView.cpp:699-711`) shares the #98 slot when it holds the page. Otherwise it builds
  synchronously under the Document's Foreground gate, and keeps the result only for the current
  page. Every derived-page change empties the slot (`DocumentView.cpp:318-320`).

## 2. Goal and non-goals

**Goal.** In the continuous strip, one left-button drag selects text from any point on one page to
any point on another. The pages in between are selected whole. Each page paints its own part. Edit
> Copy / Ctrl+C copies the pages' text in page order. A drag past the top or bottom edge of the
canvas scrolls the strip, so a selection can reach pages that are not on screen.

**Non-goals** (decided with the user):

- **Whole-document Select All.** Ctrl+A in the strip keeps selecting the current page (smoke
  Row 19). A whole-document form needs background text extraction and an asynchronous Copy (§7.1).
  It becomes a follow-up issue. §3.2 shapes the data so that it can come later.
- **Cross-page selection in the paged layouts.**
  - Single page shows one page, so there is nothing to cross to.
  - The spread still refuses selection (text-selection R1).
  - Both stay as they are.
- **Horizontal auto-scroll.** Vertical only.
- **Shift+click to extend**, keyboard selection and marquee selection.

## 3. Design

### 3.1 Decisions

| # | Decision | Why |
|---|---|---|
| D1 | A selection's two ends are each a `(page, point)` pair. The anchor is where the press landed; the extent is where the pointer is now. Both stay **raw**, never snapped. | The raw-point rule (text-selection §2) carries over unchanged. `fz_snap_selection` reorders its points, so writing a snapped point back walks a backward drag. |
| D2 | The materialised result is a **sparse per-page store**: `std::map<int, PageSpan>`, where `PageSpan` is `{quads, text}`. There is **no** joined string. | It paints by page lookup. It costs no extra memory for a joined copy. The whole-document follow-up can fill the store page by page (§7.1). |
| D3 | A page that is in range and has no text gets an entry with empty quads and empty text. A page with **no entry** has not been materialised. | "Empty" and "not yet" must be distinguishable before any lazy filler exists. Today every in-range page always has an entry (D7). |
| D4 | One pure function, `materialize_span`, takes `(TextPage, a, b, mode)` and returns a `PageSpan`. It snaps, then highlights, then copies. | One place computes a page's part, for the drag, the commit and Select All. A worker could call it on its own handle later, because a `TextPage` is single-threaded per handle. |
| D5 | One range builder, `span_ends`, decides each in-range page's `(a, b)`: |  |
|  | — the anchor page and the extent page are the same: `(anchor, extent)`; | today's single-page case, unchanged |
|  | — forward (anchor page < extent page): the anchor page gets `(anchor, page_last)`, the extent page `(page_first, extent)`, each page between `(page_first, page_last)`; | each end snaps on its own page, so Words/Lines work at both ends |
|  | — backward: the mirror, `(page_first, anchor)` and `(extent, page_last)`. | `page_first` and `page_last` are `TextPage::full_range`'s brackets. |
| D6 | Copy joins the spans' text in ascending page order, with **one CRLF** between consecutive **non-empty** texts, and adds nothing at either end. | `fz_copy_selection` never ends its output with a line break: `fz_enumerate_selection` returns on reaching `end` before its `on_line` call (MuPDF 1.28.7 `stext-search.c`). One CRLF then makes a paragraph across a page break paste like one across a line break. Skipping empty texts keeps an image-only page, or an end clamped to a page edge, from adding a blank line. A test pins the no-trailing-break premise (§5.1). |
| D7 | Pages are materialised **as they enter the range, synchronously, on the UI thread**. Interior pages are full spans and are computed once. Only the anchor and extent pages are recomputed on a move. | It keeps today's contract: a committed selection is pure data, and paint and Ctrl+C take no lock. The cost is F3's build per page entered. It is paid during the drag, a page at a time, not as one freeze at release. R1 records the cost of a fast multi-page jump. |
| D8 | During the drag the gesture holds the `TextPage` handles it needs, in a small cache keyed by page: the anchor page, the extent page and the **previous extent** page (at most three). The previous extent keeps its handle even after it becomes interior. A page the range jumped over, one that was never the extent, keeps none. Separately, the gesture keeps a **failed-pages set** of every page whose build failed during it. That set is never trimmed, so no failed page is retried within the gesture. | Moving back and forth across one page boundary (A → B → C → B) then builds nothing. A handle can hold megabytes, so the cache is bounded. The failed-pages set holds page numbers, not handles, so it costs nothing to keep whole. Without it, a damaged page would be rebuilt synchronously on every `WM_MOUSEMOVE`, or on every revisit after eviction. |
| D9 | In the strip the pointer's y is first **clamped to the viewport** `[0, vp_h]`. It then maps to the **nearest page by vertical distance** among the pages on screen (`visible()`; amended at the PR 2 plan gate: "all pages of the layout" picked an off-screen page when the clamped pointer sat exactly on the boundary at the viewport edge, against this row's own promise below). In a gap, it maps to the nearer of the pages above and below; on a tie, the earlier page. Above the first page it maps to page 0; below the last page, to the last page. The point is then clamped into that page as today (`canvas_dip_to_page_point`). | `StripViewport::page_at` returns nullopt in a gap (`StripViewport.hpp:213-226`), which would freeze the extent while the pointer crosses a gap. With the viewport clamp, a pointer below the canvas selects to the bottom of what is on screen, and auto-scroll brings more in. The extent never lands on a page off screen, so it never builds text for one. A press keeps `page_at`'s rule (§3.4). Only the extent uses the nearest-page rule. |
| D10 | The strip maps a point with the **layout's** zoom, `strip_view.layout().zoom_pct()`. | That is what `strip_paint` and `strip_drawn_rect` use (`PdfCanvasStrip.cpp:978`). `page_point_at` reads `view->zoom_pct()` today (`PdfCanvas.cpp:845`, via `shown_page_pct`). A zoom whose relayout has not run yet would then map a point at one zoom against a rect built at another. With one source, that window does not exist. |
| D11 | After **every** `strip_after_change` during a live selection drag, the extent is re-mapped from the **last pointer position** the drag received. That covers a wheel or key scroll, auto-scroll, a Ctrl+wheel zoom's relayout (`resubmit_current_page`, `PdfCanvas.cpp:1637-1647`) and a resize. If the re-mapped extent differs from the one before the call (another page, or the same page with the point more than `kExtentMoveTolPt` = 1 pt away), the gesture is **marked moved** (`GestureState::mark_moved()`), so the release commits instead of treating the gesture as a click. | This fixes F1. Without it, wheeling mid-drag selects nothing new until the mouse moves, and an auto-scroll step that only scrolls would select nothing at all. Without marking the gesture moved, press + wheel + release at the same spot would paint a range and then clear it: `release()` decides click vs drag from pointer distance alone (`SelectionDrag.hpp:166-172`, `:206`). (The scroll bar cannot be used mid-drag: the left button is held, and the canvas holds the capture.) |
| D12 | Auto-scroll is time-based. A step scrolls by `speed × (time since the previous step)`. Steps run from a `WM_TIMER` **and** from every move whose pointer is in the auto-scroll zone. Its speed grows with how deep the pointer is in the zone, up to a cap. The zone starts a small band **inside** the canvas edge. Strip only, vertical only. | `WM_TIMER` is delivered after input and `WM_PAINT`, so continuous pointer motion could starve it: every move invalidates, and EndDraw blocks to vsync (#135). Stepping from the move handler too makes the speed independent of which message drives it. The inside band matters when the canvas reaches the monitor edge: status bar hidden, results panel closed, window maximized on a display with no taskbar below it (`MainWindow.cpp:504-539`, `StatusBar.cpp:650-651`). There the pointer can never get below the canvas. |
| D13 | Select All keeps selecting the current page. It builds its selection through `span_ends` and `materialize_span`, with both ends on the current page. | One construction path, so the whole-document follow-up changes only the ends and the fill policy. Row 19 still holds. |
| D14 | Paged layouts do not change their gestures. A multi-page selection committed in the strip and carried into single-page mode paints the part on the shown page, and Ctrl+C copies all of it. | Text-selection R13 already accepts the same thing for a selection on a page that is not shown. |
| D15 | While a selection drag is live in the strip **and the canvas holds the capture**, `strip_on_key` ignores `VK_HOME` and `VK_END`: they neither scroll nor extend. A stale gesture has no capture, so it is unaffected. Every other input keeps working. | Home and End are the only inputs that move the strip without bound in one message (`pin_at`, `StripViewport.hpp:119-121`). Every other input moves it by at most about one viewport per message: a wheel notch is `lines × 16 DIP`, or `0.9 × viewport` in one-screen mode (`ScrollMath.hpp:28,57-73`); PageUp/PageDown are 0.9 viewport; arrows and auto-scroll are smaller. With D9's viewport clamp, no message can then add more than about a viewport's worth of pages to the range. Nothing existing is lost: today End mid-drag scrolls but never extends the selection (F1). Selecting to the document's end is the whole-document case §7.1 defers. Chosen by the user on 2026-12-02 over an unbounded jump (R1). |

### 3.2 Data model — `src/core/TextSelection.hpp`

```cpp
struct SelEnd {
    int      page = -1;
    SelPoint pt{};
};

struct PageSpan {
    std::vector<Quad> quads;
    std::string       text_utf8;   // CRLF line endings; never ends in a line break (D6)
};

struct TextSelection {
    // RAW, UN-SNAPPED (text-selection spec §2; D1).
    SelEnd     anchor{};
    SelEnd     extent{};
    SelectMode mode = SelectMode::Chars;

    // D2/D3: an entry per materialised page in [lo_page(), hi_page()].
    std::map<int, PageSpan> spans;

    int lo_page() const noexcept;   // min(anchor.page, extent.page)
    int hi_page() const noexcept;   // max(anchor.page, extent.page)
    const PageSpan* span(int page) const noexcept;   // nullptr: no entry
};

// D6. Empty when every span's text is empty.
std::string join_text(const TextSelection& sel);
```

- `TextSelection::page`, `anchor`/`extent` as bare `SelPoint`s, `quads` and `text_utf8` go. The
  consumers are listed in §3.6, so none is missed.
- **"Has a selection" reads the ends, not the store** (D3). Copy's enable state stays as today:
  the committed selection exists. That is decided at commit, when `join_text` is empty (§3.4).
- `TextSelection.hpp` stays free of MuPDF and Win32. `join_text` and the span accessors are pure.
  `materialize_span` and `span_ends` take a `Document::TextPage`, so they live in `src/core` beside
  it. They go in a new `src/core/SelectionRange.{hpp,cpp}`, not in `TextSelection.hpp`.
- The CMake source lists are explicit, with no globs. `src/core/SelectionRange.cpp` joins
  `add_library(litepdf_core ...)` in `CMakeLists.txt:60`. Each new test file joins
  `target_sources(litepdf_unit_tests ...)` in `tests/CMakeLists.txt:24`, in the PR that adds it.
  `TextSelection.hpp` gains `join_text`, a non-inline function, so it needs a home too: put it in
  `SelectionRange.cpp`, declared in `TextSelection.hpp`.

### 3.3 Range building — `src/core/SelectionRange.{hpp,cpp}`

```cpp
struct SpanEnds { SelPoint a, b; };

// D5. `page` is in [lo, hi]; `text` is that page's handle. False when the page needs its
// full_range bracket and has none (no text): the caller then stores an empty PageSpan (D3).
bool span_ends(const TextSelection& sel, int page, const Document::TextPage& text,
               SpanEnds& out) noexcept;

// D4. Snaps (a, b) in sel.mode, then highlight + copy. `with_text` false skips copy()
// (the live drag's per-move path, which needs only the quads; §3.4).
PageSpan materialize_span(const Document::TextPage& text, SpanEnds e, SelectMode mode,
                          bool with_text);
```

- **Snapping, per end.**
  - For a same-page selection, `snap(anchor, extent, mode)` behaves exactly as today.
  - For a forward anchor page, `snap(anchor, page_last, mode)`. Snapping `page_last` is a no-op
    in practice: it is the trailing edge of the last character.
  - The other ends follow D5's table.
  - R14's line-boundary behaviour applies to each end on its own page, unchanged.
- **Chars mode** passes the points through, as `snap` does today.

### 3.4 Canvas — `PdfCanvas.cpp` / `PdfCanvasStrip.cpp`

**Gesture state (Impl).** These replace today's `drag_text`:

- the handle cache (D8): `std::map<int, Document::TextPage>`, holding at most three entries;
- the failed-pages set (D8): `std::set<int>`, never trimmed during the gesture;
- `last_pointer_px`: the client pixel position of the last press or move the drag received.

`live_selection` becomes a `TextSelection` of the new shape.

**Press.** The strip keeps today's rules (`PdfCanvas.cpp:929-950`):

- `page_at` decides the page, and a press in a gap starts no gesture;
- a Chars-mode press in a gap clears the selection.

The anchor is `(page, point)` and the extent starts equal to it. The handle comes from
`text_for(page)`, as today, and enters the cache. **An anchor page whose build fails starts no
gesture**, as today (`PdfCanvas.cpp:944-945`). A drag cannot start on a page whose text cannot be
read; the reader starts it on a readable page instead (R10). An anchor page that builds but has
no text (a valid handle, no characters) starts the gesture with an empty span. Paged single page
is unchanged and its anchor page is always the current page.

**Move.** `on_mouse_move` first stores its position in `last_pointer_px`, then runs these steps.
The scroll path (D11) and the auto-scroll step run the same steps on the stored position.

1. Strip: map `last_pointer_px` to `(page, point)` by D9 through that page's drawn rect, at the
   layout zoom (D10). Paged single page: the current page, as today.
2. If the extent page changed, update the range:
   - Pages that left `[lo, hi]` lose their span entry.
   - Pages that entered get a handle and a span. The handle comes from the cache, or from
     `text_for`, unless the page is in the failed-pages set. A page entering as interior is
     materialised **with text** and its handle is dropped at once.
   - The page that was the extent and is now interior is re-materialised as a full span, with text,
     from its cached handle. It stays in the cache as the previous extent.
   - When the range shrinks, the new extent page was interior. If its handle was dropped, it is
     rebuilt through `text_for`, unless it is in the failed-pages set (R8).
   - The cache is trimmed to anchor, extent and previous extent.
3. Re-materialise the anchor page and the extent page **without text** (quads only). This matches
   today's per-move cost: today's move computes quads only.
4. Invalidate.

A page that enters the range after the press and whose `text_for` returns an empty handle (a build
failure) goes into the failed-pages set and gets an empty span, so the drag goes on. That applies
when it is the extent page and when it is interior. This is the same tolerance `text_for`'s
contract asks of callers today.

**Commit (release, or a Words/Lines press).** Materialise the anchor and extent pages **with
text**. If `join_text` is empty, clear the selection, as today's "nothing under the gesture" does.
Otherwise store it with `set_selection`. Interior spans already hold text (step 2).

**Copy.** The text is computed by a new function, `PdfCanvas::selection_copy_text()`, which
returns a `std::string`. With a stale gesture live (`PdfCanvas.cpp:816-819`) it materialises the
end pages with text from the cache, then calls `join_text`. Otherwise it returns
`join_text(view->selection())`. `copy_selection_to_clipboard()` calls it, then
`set_clipboard_text` as today. Unit tests assert the string and never touch the user's real
clipboard (`Clipboard.hpp`; smoke Row 19 saves and restores the clipboard for the same reason).

**Re-map after a strip change (D11).** At the end of every `strip_after_change`, if a selection
drag is live and the canvas holds the capture:

1. remember the current extent `(page, point)`;
2. run the move path's steps 1-4 from `last_pointer_px`;
3. if the extent now differs (D11's tolerance), call `gesture.mark_moved()`.

`mark_moved()` is a new `GestureState` member. It sets `moved_` while a Selecting gesture is live
and does nothing otherwise. An input that moves nothing re-maps to the same extent, so it marks
nothing. The tolerance absorbs one known jitter: a rotated page's drawn rect switches from the
layout rect to the bitmap's natural rect when its bitmap lands, which moves a still pointer's
mapping by up to ~0.7 DIP (`test_canvas_rotation.cpp:529-530`). Paged layouts are unchanged (R6).

**Home and End mid-drag (D15).** `strip_on_key` returns 0 at once for `VK_HOME` and `VK_END` when
`impl_->gesture.gesture() == Gesture::Selecting && GetCapture() == hwnd_`. It does not call
`strip_view.key` or `strip_after_change`, so the pin, the scroll and the current page are
untouched. Accelerators cannot reach a strip jump while the canvas holds the capture:
`TranslateAcceleratorW` sends no `WM_COMMAND` then (`PdfCanvas.cpp:808-815`). Ctrl+G and F3 are
therefore already out of reach mid-drag, and the scroll bar and thumbnails are out of reach
because the left button is held.

**`has_live_selection()`** becomes: `live_selection` is set **and** the anchor page's handle in
the cache is valid. It replaces today's `drag_text.valid()`. A gesture never starts without a
valid anchor handle (R10), and the cache never evicts the anchor.

**Order inside `on_mouse_move`** (strip, Selecting):

1. store `last_pointer_px`;
2. run the move steps 1-4;
3. then, if the pointer is in the auto-scroll zone, arm or step (D12).

A step that scrolls ends in `strip_after_change`, which re-maps once more from the same position.

**Paint.**

- In both paint sites, `sel->page == page` becomes `if (const PageSpan* s = sel->span(page))`
  over `s->quads`: the strip (`PdfCanvasStrip.cpp:1019`) and single page (`PdfCanvas.cpp:2525`).
- `paint_selection_quads` takes the span.
- The paint path stays MuPDF-free (text-selection §3.3).

**Auto-scroll (D12).**

- **Zone and depth.** The zone is the pointer's y, in canvas DIPs, at or above
  `kAutoScrollBandDip` from the canvas top, or at or below the bottom minus that band. That covers
  everything outside the canvas vertically, plus the thin band inside each edge (D12). The depth
  `d` is how far past the band's inner line the pointer is (> 0 in the zone). The zone is computed
  from the canvas's **current** client rect at every step, so a resize under a still pointer is
  handled.
- **Clock.** Arming and every step read `impl_->now_ms()`. That is a `std::function<std::uint64_t()>`
  in Impl, defaulting to `GetTickCount64`. The rig replaces it, so the arming time and the time of
  every timer- or move-driven step are under test control.
- **The band counts only after it is entered.** If the press lands inside a band, that band is
  not part of the zone until the pointer has once been between the two bands. Until then only the
  area outside the canvas counts for that edge. A press on the bottom line of the screen can then
  select along the line without scrolling, and dragging past the canvas edge still scrolls at
  once. A drag that comes back from the middle into the band scrolls as usual.
- **Arming.** While a selection drag is live in the strip and **no auto-scroll timer is running**,
  a move into the zone does two things:
  1. starts a timer (`kAutoScrollTimerId`, 15 ms);
  2. records `last_step_time` = now.

  A move while the timer already runs does not re-arm, so it never resets `last_step_time`. The
  direction is not stored; each step reads it from the side of the canvas the pointer is on.
- **Step** (from the timer, and from every move while the timer runs and the pointer is in the
  zone):
  1. `cancel_stale_gesture()` first. A stale gesture gets no `WM_CAPTURECHANGED`, so without this
     it would scroll forever.
  2. If no selection drag is live, the layout is not the strip, or `last_pointer_px` is no longer
     in the zone (`d <= 0`), kill the timer and return.
  3. `elapsed = min(now − last_step_time, 100 ms)`, so a stalled message loop does not jump. Then
     set `last_step_time = now`.
  4. `dy = ±speed(d) × elapsed`, with the sign from the side of the canvas the pointer is on.
     If `dy` is 0 (the arming step) or the strip is already at that end, do nothing more.
     Otherwise call `scroll_by(dy)`, then **always** `strip_after_change`, whether it moved or
     not. That is the strip's contract for every scroll input (`PdfCanvasStrip.cpp:655-658`):
     `scroll_by` ends a navigation pin even when it moves nothing (`StripViewport.hpp:94-100`,
     `StripScroll.hpp:80`), and the current page must be recomputed with it.
     `strip_after_change` re-maps the extent and marks the gesture moved when the extent changed
     (D11).
- **Speed.** A pure function in `SelectionDrag.hpp`:
  `speed(d) = d <= 0 ? 0 : clamp(kGain × d, kMinSpeed, kMaxSpeed)` DIP/s. The constants, and
  `kAutoScrollBandDip`, are set in the plan and tuned by hand in the real-input check (§5.4).
- **Stops.** Every exit kills the timer:
  - `cancel_gesture`, which also covers a layout switch (`PdfCanvasStrip.cpp:196`), a rotation and
    a capture loss;
  - `on_left_button_up`, which does not route through `cancel_gesture`;
  - a step that finds the pointer out of the zone;
  - the step's own guards.

  Window destruction needs no branch: `DestroyWindow` destroys the window's timers, and
  `PdfCanvas` has no `WM_DESTROY` case today.
- **At a document end.** The step does nothing (step 4), so it does not end a pin or recompute the
  page. The timer keeps running harmlessly until the pointer leaves the zone or the button is
  released.

### 3.5 Select All

`select_all()` (`PdfCanvas.cpp:788-805`) builds:

- anchor = `(p, first)` and extent = `(p, last)` from `full_range`;
- mode Chars;
- one span from `materialize_span`.

Its behaviour is unchanged (D13).

### 3.6 Consumers of the old shape

Every reader and writer of the fields removed in §3.2, at `228e988`:

- `src/ui/PdfCanvas.cpp` — `:758`, `:797-802`, `:816-821`, `:875-893`, `:974-979`, `:1024`, `:1029`,
  `:2525`.
- `src/ui/PdfCanvasStrip.cpp:1019`.
- `tests/unit/CanvasRig.hpp:137-145`: `live_anchor()` and `live_extent()` keep returning a
  `SelPoint`, now `->anchor.pt` and `->extent.pt`, so their callers in
  `test_canvas_rotation.cpp:557-561` are unchanged. New accessors `live_anchor_page()` and
  `live_extent_page()` serve §5.2.
- `tests/unit/test_canvas_rotation.cpp:417-438`, `test_canvas_spread_wiring.cpp:1387-1393`,
  `test_document_view.cpp:418-449` — mechanical updates to the new shape, with the same assertions.
- `src/cli/bench_selection.cpp` uses `TextPage` directly, not `TextSelection`, so it is unaffected.

The plan re-runs `rg -n "text_utf8|\.quads\b|->quads\b|sel->page|sel\.page|live\.page|->anchor\b|->extent\b|\.anchor\b|\.extent\b" src tests`
on its base commit rather than trusting this list.

## 4. Accepted behaviour (written down, not changed)

| | |
|---|---|
| R1 | One input message adds at most about a viewport's worth of pages to the range (D15, D9), and each page that enters costs F3's synchronous build plus its full-page highlight and copy. A fling is many wheel messages, each handled separately, so it never freezes as one block. The cost per page entered is not measured in this regime. Text-selection R4's 2.5 ms median is for pages the render worker had already read, with a warm file cache; R4's 140-220 ms is a tab's first build on Type3-heavy pages. A page off screen that nothing has read can cost more than the first figure. There is no page-count cap: D15 bounds the jump instead (user, 2026-12-02). |
| R11 | When the drag reaches the strip's current page, `strip_after_change` asks the render worker for that page's text (#98) while the re-map builds it synchronously through `text_for`. The page is built twice, and in FB2 the UI thread first waits for the worker's build (R2). `text_for` shares the #98 slot once the worker's handle has landed, so the double build happens only while that request is in flight. |
| R12 | A press inside an auto-scroll band selects along that line without scrolling (§3.4). The band only starts to count once the pointer has been between the bands. |
| R2 | FB2 shares one document behind the PriorityGate (#238). There, a page entering the range may first wait for the render in progress (`PriorityGate.hpp:22-25`). Today's press pays the same. |
| R3 | Ctrl+A in the strip selects the current page only (D13; follow-up §7.1). |
| R4 | No Shift+click extend, no keyboard selection, no horizontal auto-scroll. |
| R5 | A press in a gap starts nothing (continuous-scroll §7.1, unchanged). Only an extent uses the nearest-page rule. |
| R6 | In single-page mode, a wheel or key pan mid-drag still leaves the extent until the next move (F1). The selection there cannot leave its page, so the fix is strip-only. |
| R7 | A multi-page selection carried into single-page mode paints only the shown page's part; in the spread, nothing. Copy copies all of it either way (D14; text-selection R13). |
| R8 | The handle cache holds at most three `TextPage`s during a drag, so moving back across more than one page boundary rebuilds a page. A failed page is never rebuilt within the gesture (D8). |
| R9 | A timer step can arrive with the pointer outside the canvas while another window is in front. The capture rule already covers this: the step's stale check ends the drag as soon as the capture is lost. |
| R10 | A drag cannot start on a page whose text build fails (today's press refusal, kept). It can cross such a page, which then contributes nothing. |

## 5. Testing

### 5.1 Core — new `tests/unit/test_selection_range.cpp`

Uses the real `Document` with two fixtures:

- `strip-1000.pdf`: page n holds `Strip page n of 1000.`;
- `selection.pdf`: multi-line pages for Words/Lines.

- `join_text`:
  - an empty store;
  - one span;
  - three spans;
  - an empty span between two non-empty ones, giving exactly one CRLF;
  - empty spans at both ends, adding nothing.
- **Premise pin (D6):** `TextPage::copy` over a page's `full_range` does not end in `\r\n`, and
  neither does a copy ending mid-line. If a MuPDF upgrade changes this, the test fails rather than
  doubling every page break.
- `span_ends`:
  - same page;
  - forward;
  - backward;
  - interior;
  - a no-text page, which returns false and leads to an empty span.
- `materialize_span`:
  - Words at both ends of a forward two-page range snaps each end on its own page;
  - Chars passes through;
  - `with_text = false` leaves the text empty.
- A forward drag of three pages, built by hand through `span_ends` + `materialize_span`, then
  `join_text` gives `Strip page 4 of 1000.\r\nStrip page 5 of 1000.\r\nStrip page 6 of 1000.`.

### 5.2 Canvas rig — new `tests/unit/test_canvas_cross_page_selection.cpp`

Through `CanvasRig`: a real `PdfCanvas` on a hidden window, in the strip. Letter pages at fit
width are about 1,294 DIP tall in the rig's 1000 × 850 window, so the multi-page rows set a zoom
low enough that pages p..p+2 are all on screen. With D9's viewport clamp, an extent can only reach
pages that are visible.

New test seams, added in the PR that first needs them (§6):

- `selection_copy_text()` (§3.4), so no row touches the real clipboard;
- a sync text-build counter on `DocumentView`, counting `text_for` builds on the UI thread
  (`RenderEngine::text_builds_started()` counts only the worker's);
- the Impl clock `now_ms` (§3.4 Clock);
- a damaged fixture whose readable pages carry text. `damaged-pages.pdf`'s good pages are solid
  colour only (`scripts/generate-damaged-pages-fixture.py:61`), so extend that generator with a
  text variant rather than add an injection seam to the non-virtual `text_for`.

- **Forward drag.** Press on page p, move onto page p+2, release. The committed spans are p, p+1
  and p+2; p+1 is the full page; `selection_copy_text()` matches.
- **Backward drag.** The mirror.
- **Range shrink.** Drag to p+2, then back to p+1. Page p+2's entry is gone, and p+1's span is
  rebuilt from a handle (counted by the build counter when its handle had been dropped).
- **Gap and beyond.** The pointer in the gap below page p maps to p or p+1 by distance (D9). A
  pointer below the canvas maps to the bottom of the last visible page, never to a page off
  screen. Above page 0 it maps to page 0.
- **D11 / F1.** Press, move, then `Access::wheel` with no further move. The extent page advances
  and a new page's span appears. PR 2 writes this row before D11's code, so it is RED for the
  missing re-map. §5.5's "drop D11's re-map" mutation is the standing control.
- **D11, press + wheel + release with no pointer motion** (Chars mode, on text). The selection is
  committed and spans the pages scrolled across. It is not cleared as a click.
- **D11, zoom mid-drag.** Press and move to make a selection, then Ctrl+wheel zoom with no further
  move. The extent equals the point mapped through the post-relayout drawn rect. A release at the
  same coordinates commits; it does not clear.
- **D11, an input that moves nothing.** At the top of the document, press with no motion, then
  wheel up. That input reaches `strip_after_change` and moves nothing. The extent is unchanged,
  and the release clears, as today. (A render completion is not a usable trigger: `strip_on_done`
  never calls `strip_after_change`, `PdfCanvasStrip.cpp:777-912`.)
- **D11 tolerance.** On a 90° rotated strip, press with no motion, let the page's bitmap land
  (drawn rect: layout → natural), then cause a no-move `strip_after_change`. The gesture is not
  marked moved.
- **D15.**
  - Press on page 3 of `strip-1000.pdf` and move. Then `VK_END`: `strip_scroll_y`, the current
    page and `live_extent_page()` are all unchanged. The same for `VK_HOME`.
  - After the release, `VK_END` scrolls to the end as today.
  - With a stale gesture (no capture), `VK_END` scrolls.
  - Fifty single-notch wheel messages mid-drag: between consecutive messages, the extent page
    advances by at most one viewport's worth of pages.
- **D10.** In the strip, `set_zoom_pct` without a strip relayout, then press. The mapped point
  equals the mapping through the layout zoom and its drawn rect, not the view zoom.
- **D8.**
  - Drag across five pages: the gesture's handle cache never holds more than three, checked
    through a rig accessor.
  - A → B → C → B: page B is built once.
  - A page whose build fails (the text variant of the damaged fixture) can be the extent page: it
    gets an empty span, the drag stays live, and moving on to a readable page selects that page's
    text. It can also be interior: an empty span, with its neighbours' text joined. Either way the
    build counter shows one attempt over many moves.
  - The same failed page, evicted and then revisited (fail on p, visit p, visit two more pages,
    return to p): still one attempt.
  - A press on a failed page starts no gesture (R10). A press on a text-less page starts one with
    an empty span.
- **D12 steps.** Every row sets the Impl clock (`now_ms`) before each press, move and step, so
  arming, move-driven steps and timer steps all read the test's time. A rig accessor runs one
  timer step.
  - a pointer in the zone below the canvas scrolls by `speed(d) × (now − last_step_time)`;
  - **pin and current page:** in a short document, `strip_navigate(1)`, press, move into the
    bottom zone at the document's end, and step. The pin and the current page are as before: the
    step did nothing. Then in a long document, a step that scrolls ends the pin and recomputes the
    current page in the same step;
  - **band press:** press on text within `kAutoScrollBandDip` of the bottom, then move along the
    line: no scroll. Move above the band and back into it: it scrolls. A second band press, then a
    move below the canvas edge: it scrolls at once;
  - two consecutive steps 15 ms apart scroll by 15 ms each, not by "time since arming";
  - a step 500 ms after the previous one scrolls by the 100 ms clamp;
  - the inside band: a pointer inside the canvas within `kAutoScrollBandDip` of the bottom
    scrolls down;
  - the extent follows the scroll;
  - a pointer out of the zone does nothing and kills the timer;
  - a move in the zone steps without a timer message;
  - a move in the zone while the timer runs does not reset `last_step_time` (it steps by the time
    since the previous step, not zero).
- **Stale step.** A live gesture without the capture: the step cancels the gesture and kills the
  timer.
- **Timer stops** on release, on `cancel_gesture`, and on a layout switch.
- **Real timer dispatch.** Arm auto-scroll, then pump the hidden window's queue until one
  `WM_TIMER` has been handled: the strip scrolled.
- **Copy while a stale gesture is live.** Drag across two pages, take the capture away without
  `WM_CAPTURECHANGED` reaching the canvas, then call `selection_copy_text()`. It returns both
  pages' joined text, not the previous committed selection.
- **Words** mode across a page boundary: each end snaps on its own page.
- **Paint lookup.** A committed multi-page selection paints the quads of exactly the visible
  in-range pages. Check this through an overlay-count accessor if one exists, else add one for the
  test.
- **D14.** Commit a three-page selection in the strip, then switch to single page on its middle
  page. Paint draws that page's span only, and `selection_copy_text()` returns all three pages'
  text. Then switch to the spread: no selection quad is painted, and `selection_copy_text()` still
  returns all three pages' text.
- **Select All** in the strip: one span, on the current page (Row 19's unit twin).

### 5.3 Existing suites

`test_selection_drag`, `test_document_selection`, `test_canvas_rotation`,
`test_canvas_spread_wiring`, `test_document_view` and the strip suites pass after the §3.6
mechanical updates, with their assertions unchanged. Single-page behaviour is unchanged: that is
the bar for PR 1.

### 5.4 GUI

- **Smoke Row 19** is unchanged and must still pass.
- **No new smoke row.** `ux-probe.ps1` has a wheel verb (`canvas-wheel`) but no button or drag
  verb, so the smoke cannot drag.
- **One real-input check** before PR 3 merges, with the user's yes first: real input takes the
  foreground. Use the scripted SendInput recipe and its guards (`reference_litepdf_scripted_gui_smoke`).
  1. Drag from page 3 past the canvas bottom.
  2. Hold until page 8 is in view, then release.
  3. Copy.
  4. The clipboard holds pages 3..8's text in order.

  The same run tunes the speed constants.

### 5.5 Mutation

Each mutation runs per `mutation-test-hygiene`:

- drop D11's re-map: the wheel test fails;
- drop D11's `mark_moved()`: the press + wheel + release test fails;
- make the re-map call `mark_moved()` unconditionally: the "input that moves nothing" test fails;
- skip `strip_after_change` when a step's `scroll_by` moved nothing: the pin and current-page
  test fails. (Amended at the PR 3 plan gate: with the step's at-end guard first, `scroll_by`
  always moves, so this mutant is equivalent. PR 3 runs "drop the at-end guard" and "drop the
  step's `strip_after_change`" in its place: plan PR3-R6.)
- drop the band-press rule: the band-press test fails;
- drop D15's guard: the End-mid-drag test fails;
- make D15's guard ignore the capture condition: the stale-gesture End test fails;
- measure elapsed since arming instead of since the previous step: the two-steps test fails;
- join with no separator, or with a separator on empty spans: the `join_text` tests fail;
- swap the backward-range ends: the backward test fails;
- skip `cancel_stale_gesture` in the step: the stale-step test fails.

## 6. Delivery — three PRs

1. **Data model and range builder, behaviour unchanged.**
   - §3.2, §3.3, §3.5.
   - The canvas moves to the new shape with one-page ranges only.
   - Paint by lookup.
   - §3.6 updates, plus §5.1.
   - `selection_copy_text()` (§3.4 Copy) and §5.2's "Select All in the strip" row, moved here
     from PR 2 at the PR 1 plan gate. PR 1 reroutes the live-copy branch, and testing that branch
     without the user's clipboard needs the function. The row characterises the behaviour-neutral
     bar.
   - Every existing test passes unchanged in meaning.
2. **Cross-page drag in the strip.**
   - D7-D11: the range update, the handle cache, nearest-page mapping, layout zoom, re-map after
     scroll.
   - D15: Home and End ignored mid-drag. This must land in the same PR as D11, because D11 is what
     would make End extend.
   - Commit and copy (`selection_copy_text()` exists since PR 1; PR 2 adds the multi-page
     cases).
   - The sync text-build counter and the damaged fixture's text variant (generator change plus
     the regenerated fixture).
   - §5.2, except the auto-scroll rows and the "Select All in the strip" row (PR 1).
   - A CHANGELOG entry under Unreleased.
3. **Auto-scroll.**
   - D12, with the Impl clock.
   - The auto-scroll rows of §5.2.
   - The real-input check also watches for the reverse of D12's starvation concern: continuous
     motion in the zone now runs a step, and its re-map, on every move. Paint must keep up.
   - The §5.4 real-input check.
   - The CHANGELOG entry extended.

Each PR has its own plan, written after the previous one merges, and passes its own PR-merge gate.

## 7. Out of scope, follow-ups

### 7.1 Whole-document Select All in the strip (follow-up issue, to be filed)

Whole-document Select All needs:

- a background extractor on the SearchSession pattern (own document, epoch cancel);
- an asynchronous or progress-reporting Copy: `IDM_EDIT_COPY` is synchronous today
  (`MainWindow.cpp:2056-2062`), and the only progress UI is printing's;
- rules for a tab close, a new selection, and Ctrl+C before extraction finishes;
- a decision for FB2, which cannot cheaply open a second document.

SumatraPDF selects the whole document in continuous mode and only the shown row otherwise (its
source at `83c98e9`, read in the consult), synchronously. This design leaves room for it:

- the sparse store (D2/D3);
- the free-standing `materialize_span` (D4);
- the single construction path (D13).

Row 19 pins today's behaviour until that issue deliberately changes it.
