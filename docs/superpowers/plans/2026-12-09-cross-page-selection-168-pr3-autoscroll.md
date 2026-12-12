# Cross-page selection (#168) PR 3 — auto-scroll — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** In the continuous strip, a selection drag whose pointer is past the top or bottom edge
of the canvas, or in a thin band inside it, scrolls the strip. The selection follows the scroll,
so it can reach pages that were not on screen.

**Architecture:**
1. The time-free parts are pure, in `SelectionDrag.hpp`:
   - the speed curve and the step distance;
   - an `AutoScroll` state that holds the zone rule, the band-press rule, the step clock and the
     running flag.
   `StripViewport` gains `can_scroll_by`, the step's "already at that end" test (spec D12, §3.4).
2. The canvas wires it in. `PdfCanvas` owns:
   - an Impl clock, `now_ms`;
   - one `AutoScroll`;
   - one Win32 timer, `kAutoScrollTimerId` (15 ms).

   A strip selection move arms the timer or steps. `WM_TIMER` steps. A step that scrolls ends in
   `strip_after_change`, whose D11 re-map (PR 2) moves the extent.
3. Every exit kills the timer. `stop_auto_scroll()` is the one place that clears the running flag
   and calls `KillTimer`, so the flag and the Win32 timer never disagree.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, MuPDF 1.28.7, Win32/Direct2D.

**Spec:** `docs/superpowers/specs/2026-12-01-cross-page-selection-168-design.md` (gated). This
plan is spec §6 item 3:
- D12, with the Impl clock;
- §3.4's Auto-scroll paragraph and the third step of "Order inside `on_mouse_move`";
- the auto-scroll rows of §5.2: "D12 steps", "Stale step", "Timer stops" and "Real timer
  dispatch";
- the §5.4 real-input check, which also tunes the constants;
- the CHANGELOG entry extended.

**Base:** `origin/main` at `4e39317` (PR 2 squash-merged). Branch `claude/pr3-168-b780d1`. Every
line number below is at `4e39317`. The numbers are pointers; re-check each with `git grep -n`.

## Global Constraints

- **Build Release only.** Tests link MuPDF's `/MT` static libs; a Debug build fails with
  LNK2038. Build:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`
  Run it from PowerShell, at the worktree root. `build/` is configured here and the
  `third_party\mupdf` junction exists.
- **Run the tests serially, to a log file**, from PowerShell at the worktree root:
  `build\tests\Release\litepdf_unit_tests.exe "<[tags]>" *> build\test-<task>.log`, or with no
  argument for all of them. Read the log's summary line.
  - Never use `ctest -j`: MruList and ViewPrefs share a registry key.
  - Always write a log: a one-off failure after the PR 2 merge was never named, because that run
    printed to the console only.
- While the junction exists, commit with `git add <paths>`, never `git commit -a`, and run
  `git diff` path-limited (`git diff -- <file>`): a whole-tree diff can die on the junction.
- **Test names are ASCII**, prefixed by subsystem: `PdfCanvas ...`, `StripViewport ...`,
  `AutoScroll ...`.
- **No new source files**, so no CMake list changes. New rows go into the existing
  `tests/unit/test_selection_drag.cpp`, `tests/unit/test_strip_viewport.cpp` and
  `tests/unit/test_canvas_cross_page_selection.cpp`.
- **Strip only, vertical only** (spec D12). Paged layouts never arm the timer.
- **The rig is not DPI aware**: one client pixel is one DIP in every canvas row.
- **Unit rows are written against the constants**, never against their values: they read
  `auto_scroll_dy(...)` and `kAutoScrollBandDip`. Task 4's tuning must then leave them passing.
- **All artifacts in English**: code, comments, commits, the CHANGELOG.
- **Fixtures:**
  - `tests/fixtures/strip-1000.pdf` (`kStrip1000`): page index i holds `Strip page <i+1> of 1000.`.
    At zoom 0.4 a portrait page is 316.8 DIP and the gap 8, so `strip1000_at(rig, 0.4f, 3)` shows
    pages 3 and 4 whole and part of page 5 in the rig's 850-tall window.
  - `tests/fixtures/rotation-marker.pdf` (`kMarker`): four A4 pages (`/Count 4`); page 0 carries
    text. At zoom 0.25 (`set_zoom_pct`'s floor) a page is 210.5 DIP and the strip
    8 + 4 × 218.5 = 881.9 DIP, so in the 850-tall canvas its scroll range is about 31.9: any
    navigation past page 0 lands at the end.

## Plan rulings (decisions the spec leaves open)

- **PR3-R1, the zone and the depth.** Each edge has a band. Its inner line is
  `kAutoScrollBandDip` from that edge.
  - **The edge.** The canvas middle (`vp_h / 2`) picks which edge a pointer belongs to: above it,
    the top; at or below it, the bottom. Bands that overlap on a very short canvas then still give
    one edge and one direction.
  - **The depth** `d` is the distance past that edge's inner line: `band - y` at the top,
    `y - (vp_h - band)` at the bottom.
  - **In the zone** means `d > 0`, strictly. Spec §3.4's "at or above `kAutoScrollBandDip`" names
    the inner line itself; there `d = 0`, and step 2 treats `d <= 0` as out of the zone. The plan
    follows step 2.
- **PR3-R2, a band not yet live keeps its depth from the inner line.** Spec §3.4's band-press rule
  says only the area outside the canvas counts for a band that has not been entered from the
  middle. The rule changes **whether** a point is in the zone, not its depth. So a pointer 20 DIP
  below the canvas scrolls at `speed(20 + band)` whether its band is live or not. The same place
  gives the same speed whatever path the pointer took.
- **PR3-R3, "between the bands"** means `band <= y <= vp_h - band`. On a canvas shorter than two
  bands no such y exists. A press there leaves both bands dead for the whole gesture, and only the
  area outside the canvas scrolls. Nothing in a band can then be reached by mistake.
- **PR3-R4, the arming move does not step.** Spec §3.4's step 4 calls the arming step's `dy` zero.
  The plan does not run that step at all. The move that arms only sets the timer and the step
  clock, so its `elapsed` is 0 by construction, which gives the same result.
- **PR3-R5, the running flag lives in `Impl`, beside the Win32 timer, not in `DragText`.**
  - It is set only after `SetTimer` succeeds.
  - It is cleared by `stop_auto_scroll()`, which also calls `KillTimer`, and by
    `AutoScroll::begin` at a press, which `begin_selection` calls right after
    `stop_auto_scroll()`. No other path clears it.
  - Had it lived in `DragText`, the `impl_->drag = DragText{}` resets would clear it without a
    `KillTimer`, and a test could not tell. Here a missing stop leaves the flag set, where a row
    sees it.
  - A step that finds the flag clear returns at once. `KillTimer` does not remove a `WM_TIMER`
    already posted to the queue, so one can arrive after a stop.
- **PR3-R6, "already at that end" is `StripViewport::can_scroll_by(dy)`.** It is true when the
  clamped target differs from the current scroll. With that guard first, the `scroll_by` that
  follows always moves. So spec §5.5's mutation "skip `strip_after_change` when `scroll_by` moved
  nothing" is equivalent to the original here, and the plan replaces it with two that are not (see
  Mutation):
  - drop the at-end guard;
  - drop the step's `strip_after_change`.
- **PR3-R7, the step reads the viewport height from `GetClientRect`**, in DIPs, at every step (spec
  §3.4: "the canvas's current client rect"). Then a resize under a still pointer is handled while
  the timer runs. A resize that brings a still pointer into the zone while the timer is stopped
  does not arm it: only a move arms (spec §3.4 Arming). The next move does.
- **PR3-R8, the rig freezes the clock.** `Rig`'s constructor sets `now_ms` to return 0. Every
  existing row that drags past the canvas edge then arms the timer, and its moves and release step
  by 0 ms, so they never scroll by wall time. PR 2's "below the canvas" and "above the canvas" rows
  are such rows, and they keep passing unchanged. A row that drives auto-scroll sets the clock
  itself.
- **PR3-R9, initial constants.** Task 4 tunes them.

  | Constant | Value | Unit |
  |---|---|---|
  | `kAutoScrollBandDip` | 24 | DIP |
  | `kAutoScrollGainPerSec` | 16 | DIP/s per DIP of depth |
  | `kAutoScrollMinSpeed` | 60 | DIP/s |
  | `kAutoScrollMaxSpeed` | 4000 | DIP/s |
  | `kAutoScrollMaxElapsedMs` | 100 | ms |
  | `kAutoScrollIntervalMs` | 15 | ms |

  One step then moves at most 4000 × 0.1 = 400 DIP: below a viewport per message on any canvas
  taller than that, as spec D15's bound assumes. The main window sets no minimum size
  (`git grep -n GETMINMAXINFO src/ui` finds nothing), so on a canvas shorter than 400 DIP one step
  can exceed a viewport. An arrow step can too, and D15 already tolerates that.

## Review Focus

1. **Arming never resets the step clock.**
   - A move while the timer runs steps by the time since the previous step: not 0, not the time
     since arming.
   - Pinned by Task 2's "two steps" and "a move in the zone steps" rows.
2. **Every exit kills the timer, and the flag cannot lie** (PR3-R5).
   - The exits are release, `cancel_gesture`, a layout switch, out of the zone, and a stale
     gesture.
   - Pinned by Task 3's stop rows. Each reads the running flag, which only `stop_auto_scroll`
     clears during a gesture (`begin` clears it at a press, after a stop).
3. **A step at a document end does nothing, and a step that scrolls always ends in
   `strip_after_change`.**
   - At the end, the pin and the current page are untouched.
   - Otherwise, the pin ends and the current page is recomputed in the same step.
   - Pinned by Task 2's pin row, both halves.
4. **A stale gesture never scrolls.** The step's first act is `cancel_stale_gesture()`. Pinned by
   Task 3's stale row.
5. **The band-press rule** (spec R12).
   - A press in the bottom band selects along its line without scrolling.
   - The band counts once the pointer has been in the middle.
   - Leaving the canvas scrolls at once.
   - Pinned by Task 2's band row.

---

## Task 1: Pure pieces — speed, step distance, `AutoScroll`, `can_scroll_by`

**Files:**
- Modify: `src/ui/detail/SelectionDrag.hpp`. Add the new pieces after `extent_moved` (`:250-256`),
  before `CanvasCursor`.
- Modify: `src/ui/detail/StripViewport.hpp`. Add `can_scroll_by` after `scroll_to` (`:98-101`).
- Test: `tests/unit/test_selection_drag.cpp`, `tests/unit/test_strip_viewport.cpp` (append).

**Interfaces:**
- Produces (`litepdf::ui`, `SelectionDrag.hpp`):
  ```cpp
  // spec D12 + PR3-R9: initial values; the §5.4 real-input check tunes them.
  inline constexpr float         kAutoScrollBandDip      = 24.0f;
  inline constexpr float         kAutoScrollGainPerSec   = 16.0f;    // DIP/s per DIP of depth
  inline constexpr float         kAutoScrollMinSpeed     = 60.0f;    // DIP/s
  inline constexpr float         kAutoScrollMaxSpeed     = 4000.0f;  // DIP/s
  inline constexpr std::uint64_t kAutoScrollMaxElapsedMs = 100;
  inline constexpr unsigned      kAutoScrollIntervalMs   = 15;

  // spec D12: 0 outside the zone, else gain * depth clamped to [min, max], in DIP/s.
  float auto_scroll_speed(float depth_dip) noexcept;

  enum class ScrollEdge { None, Top, Bottom };
  struct AutoScrollZone {
      ScrollEdge edge = ScrollEdge::None;
      float depth_dip = 0.0f;   // > 0 exactly when edge != None
  };

  // The signed scroll of one step, in DIPs: positive toward the document's end (Bottom).
  // speed(depth) * elapsed_ms / 1000. 0 when the zone is None.
  double auto_scroll_dy(AutoScrollZone z, std::uint64_t elapsed_ms) noexcept;

  // spec §3.4 Auto-scroll, one selection drag's worth. Pure: the canvas owns the Win32
  // timer, sets running through arm() only after SetTimer succeeds, and clears it
  // through stop() only beside KillTimer (PR3-R5).
  class AutoScroll {
  public:
      // At the press (spec R12): a band the press lands in does not count until the
      // pointer has been between the bands (PR3-R3). Stops the clock.
      void begin(float y_dip, float vp_h_dip) noexcept;
      // The zone of a pointer at y (PR3-R1, PR3-R2). A y between the bands makes both
      // bands count from then on, so call it for every position the drag sees.
      AutoScrollZone zone(float y_dip, float vp_h_dip) noexcept;
      bool running() const noexcept;
      // Starts the step clock at now. Does not step (PR3-R4).
      void arm(std::uint64_t now_ms) noexcept;
      // min(now - previous step, kAutoScrollMaxElapsedMs); 0 if the clock went back.
      // The previous step becomes now.
      std::uint64_t take_elapsed(std::uint64_t now_ms) noexcept;
      void stop() noexcept;
  private:
      bool top_live_ = true;
      bool bottom_live_ = true;
      bool running_ = false;
      std::uint64_t last_ms_ = 0;
  };
  ```
- Produces (`litepdf::ui`, `StripViewport`):
  ```cpp
  // PR3-R6: whether scroll_by(dy) would move scroll_y. False with no layout. Moves nothing,
  // ends no pin.
  bool can_scroll_by(double dy) const noexcept;
  ```

- [ ] **Step 1: Write the failing tests.**
  - `test_selection_drag.cpp`. Use `Approx` and add `using` lines for the new names.
    - `"AutoScroll speed is zero outside the zone and clamped inside it"`:
      - `auto_scroll_speed(0) == 0`, `auto_scroll_speed(-5) == 0`.
      - Floor: `auto_scroll_speed(kAutoScrollMinSpeed / kAutoScrollGainPerSec / 2) == kAutoScrollMinSpeed`.
      - Linear: let `mid = (kAutoScrollMinSpeed + kAutoScrollMaxSpeed) / 2 / kAutoScrollGainPerSec`.
        Then `auto_scroll_speed(mid) == Approx(kAutoScrollGainPerSec * mid)`.
      - Cap: `auto_scroll_speed(kAutoScrollMaxSpeed / kAutoScrollGainPerSec * 2) == kAutoScrollMaxSpeed`.
    - `"AutoScroll dy is speed times elapsed, signed by the edge"`, with `const float d = 64.0f;`:
      - `auto_scroll_dy({Bottom, d}, 40) == Approx(auto_scroll_speed(d) * 0.040)`;
      - `{Top, d}` gives the negative of that;
      - `{None, 0}` gives 0;
      - elapsed 0 gives 0.
    - `"AutoScroll zone and depth at each edge"`, with `AutoScroll a;` (both bands live),
      `vp = 500`, `b = kAutoScrollBandDip`:
      - `zone(250)` is None (the middle);
      - `zone(b)` is None (on the inner line, PR3-R1);
      - `zone(b - 4)` is `{Top, 4}`;
      - `zone(-30)` is `{Top, b + 30}`;
      - `zone(vp - b + 4)` is `{Bottom, 4}`;
      - `zone(vp + 30)` is `{Bottom, b + 30}`;
      - `zone(vp - b)` is None.
    - `"AutoScroll a press in a band keeps that band dead until the middle"`, `vp = 500`:
      - `a.begin(vp - b / 2, vp)`.
      - `zone(vp - b / 2)` is None; `zone(vp - 1)` is None (still inside the canvas).
      - `zone(vp + 10)` is `{Bottom, b + 10}` (PR3-R2: outside counts at once, depth from the inner
        line).
      - `zone(250)` is None, and it makes the band live: `zone(vp - b / 2)` is now
        `{Bottom, b / 2}`.
      - Top mirror: `begin(b / 2, vp)`, then `zone(b / 2)` is None, `zone(-10)` is
        `{Top, b + 10}`, then `zone(250)`, then `zone(b / 2)` is `{Top, b / 2}`.
      - A press in the middle leaves both live: `begin(250, vp)`, then `zone(vp - b / 2)` is
        Bottom.
    - `"AutoScroll bands that overlap stay dead for the gesture"` (PR3-R3), `vp = b`:
      - `begin(b / 2, vp)`;
      - every `zone(y)` with `y` in `[0, vp]`, sampled at quarters, is None;
      - `zone(vp + 5)` is Bottom and `zone(-5)` is Top.
    - `"AutoScroll the step clock runs from the previous step"`:
      - `arm(1000)`: `running()` is true.
      - `take_elapsed(1015) == 15`, then `take_elapsed(1030) == 15`.
      - `take_elapsed(1530) == kAutoScrollMaxElapsedMs`.
      - `take_elapsed(1500) == 0` (the clock went back).
      - `stop()`: `running()` is false.
      - `begin(...)` after `arm` also leaves `running()` false.
  - `test_strip_viewport.cpp`, layout B (`make(sizes_b(), 200, 250)`; the strip is 1088 tall),
    `"StripViewport can_scroll_by is false only at the end it points to"`:
    - at the top, `can_scroll_by(-1)` is false and `can_scroll_by(1)` is true;
    - after `scroll_to(1e9)`, `can_scroll_by(1)` is false and `can_scroll_by(-1)` is true;
    - a pinned view keeps its pin through the call: `navigate(3)`, `can_scroll_by(1)`, then
      `pinned()` is still true;
    - a layout that fits (`make(sizes_b(), 200, 2000)`) is false both ways;
    - `StripViewport v;` with no layout is false.

    Use the file's existing names for `navigate` and the layout helpers; check them with
    `git grep -n "sizes_b\|navigate" tests/unit/test_strip_viewport.cpp`.

- [ ] **Step 2: Build and see them fail.** Expected: compile errors for every new name.

- [ ] **Step 3: Implement.**
  - `auto_scroll_speed`: `d <= 0 ? 0 : std::clamp(kAutoScrollGainPerSec * d, kAutoScrollMinSpeed, kAutoScrollMaxSpeed)`.
  - `auto_scroll_dy`:
    - None, or elapsed 0, gives 0.
    - Else `static_cast<double>(auto_scroll_speed(z.depth_dip)) * static_cast<double>(elapsed_ms) / 1000.0`,
      negated for Top.
  - `AutoScroll::zone`:
    1. If `band <= y && y <= vp_h - band`, set both bands live.
    2. Pick the edge by `y < vp_h / 2` (PR3-R1).
    3. Compute `d`. If `d <= 0`, return None.
    4. If the edge's band is dead and the point is inside the canvas (top: `y >= 0`; bottom:
       `y <= vp_h`), return None.
    5. Else return `{edge, d}`.
  - `AutoScroll::begin`:
    - `top_live_ = !(y >= 0 && y < band)`;
    - `bottom_live_ = !(y > vp_h - band && y <= vp_h)`;
    - `running_ = false`, `last_ms_ = 0`.
  - `can_scroll_by`: `has_layout()`, and
    `clamp_strip_scroll(scroll_y_ + dy, layout_.total_height(), vp_h_) != scroll_y_`.

- [ ] **Step 4: Run** the whole binary to `build\test-t1.log`. Expected: every test passes, and
  the count is the previous count + 7.

- [ ] **Step 5: Commit**
```powershell
git add src/ui/detail/SelectionDrag.hpp src/ui/detail/StripViewport.hpp tests/unit/test_selection_drag.cpp tests/unit/test_strip_viewport.cpp
git commit -m "feat(ui): auto-scroll speed, zone and step clock for the selection drag (#168)"
```

---

## Task 2: Arm and step — the Impl clock, the move path, the step

**Files:**
- Modify: `src/ui/PdfCanvasImpl.hpp`. Add `now_ms` and `auto_scroll` beside `drag` (`:176-188`),
  and the `kAutoScrollTimerId` constant; add `#include <functional>`.
- Modify: `src/ui/PdfCanvas.hpp`. Add three private members near `strip_remap_live_selection`
  (`:712-720`).
- Modify: `src/ui/PdfCanvas.cpp`:
  - `begin_selection` (`:1076-1108`);
  - `on_mouse_move`'s strip branch (`:1132-1138`).
- Modify: `src/ui/PdfCanvasStrip.cpp`. Add the step beside `strip_remap_live_selection`
  (`:589-597`).
- Modify: `tests/unit/CanvasRig.hpp`. Add accessors to `PdfCanvasTestAccess` (`:38-200`); freeze
  the clock in `Rig`'s constructor (`:279-290`, PR3-R8).
- Test: `tests/unit/test_canvas_cross_page_selection.cpp` (append).

**Interfaces:**
- Produces (`PdfCanvas::Impl`):
  ```cpp
  // #168 spec D12 Clock: arming and every step read it. The rig replaces it (PR3-R8).
  std::function<std::uint64_t()> now_ms = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
  // #168 spec D12: the selection drag's auto-scroll. running() iff kAutoScrollTimerId is
  // set; only stop_auto_scroll clears it (PR3-R5).
  AutoScroll auto_scroll;
  ```
- Produces (`PdfCanvas`, private):
  ```cpp
  // spec D12: the zone of the drag's last pointer position, from the current client rect
  // (PR3-R7). Updates the band state (AutoScroll::zone).
  AutoScrollZone auto_scroll_zone_now();
  // spec §3.4 "Order inside on_mouse_move" step 3, strip only: arm when idle and in the
  // zone, step when running and in the zone.
  void auto_scroll_on_move();
  // spec §3.4 Step. From WM_TIMER (Task 3) and from auto_scroll_on_move.
  void auto_scroll_step();
  // KillTimer + auto_scroll.stop(); the one place both happen (PR3-R5).
  void stop_auto_scroll();
  ```
- Produces (`PdfCanvasTestAccess`):
  ```cpp
  static void set_now_ms(PdfCanvas& c, std::uint64_t ms) { c.impl_->now_ms = [ms] { return ms; }; }
  static void auto_scroll_step(PdfCanvas& c) { c.auto_scroll_step(); }
  static bool auto_scroll_running(const PdfCanvas& c) { return c.impl_->auto_scroll.running(); }
  static bool strip_pinned(const PdfCanvas& c) { return c.impl_->strip_view.pinned(); }
  static int  strip_extent_page_at(const PdfCanvas& c, double y) {
      return c.impl_->strip_view.extent_page_at(y).value_or(-1);
  }
  ```

- [ ] **Step 1: Write the failing tests.** Add to the file's `using` lines (`:19-21`):
  `using litepdf::ui::AutoScroll; using litepdf::ui::AutoScrollZone; using litepdf::ui::ScrollEdge;
  using litepdf::ui::auto_scroll_dy; using litepdf::ui::derive_current_page;
  using litepdf::ui::extent_moved; using litepdf::ui::kAutoScrollBandDip;
  using litepdf::ui::kAutoScrollMaxElapsedMs;` (keep any that `canvas_rig` already brings in;
  the compiler will say). Then add the helpers in a new anonymous namespace after PR 2's D11
  helpers (`page_under`, `check_extent_at`):
  ```cpp
  // The canvas client height. The rig is not DPI aware, so pixels are DIPs.
  int client_h(Rig& rig) {
      RECT rc{};
      REQUIRE(GetClientRect(rig.canvas().hwnd(), &rc));
      return rc.bottom - rc.top;
  }
  // The zone of client row y with both bands live: what a step reads there.
  AutoScrollZone zone_at(Rig& rig, int y) {
      AutoScroll a;
      return a.zone(static_cast<float>(y), static_cast<float>(client_h(rig)));
  }
  void move_at(Rig& rig, Px to, std::uint64_t t) {
      Access::set_now_ms(rig.canvas(), t);
      move(rig, to);
  }
  void step_at(Rig& rig, std::uint64_t t) {
      Access::set_now_ms(rig.canvas(), t);
      Access::auto_scroll_step(rig.canvas());
  }
  double scroll(Rig& rig) { return Access::strip_scroll_y(rig.canvas()); }
  ```
  Each row below starts with `Rig rig(kWidth, kHeight, Layout::Single, kStrip1000);` and
  `strip1000_at(rig, 0.4f, 3);`, unless it says otherwise, then declares
  `PdfCanvas& c = rig.canvas();`. `H` is `client_h(rig)`, and `x` is `line_start(rig, 3).x`. Every drag in this task presses with `Access::set_now_ms(c, 1000)` first.
  Tags: `[ui][canvas][selection]`.
  1. `"PdfCanvas auto-scroll below the canvas scrolls by speed times the time since the last step"`:
     - press `line_start(rig, 3)`;
     - `move_at({x, H + 40}, 1000)`: `auto_scroll_running` is true, and `scroll` is unchanged
       (PR3-R4);
     - `step_at(1040)`: `scroll` grew by `Approx(auto_scroll_dy(zone_at(rig, H + 40), 40)).margin(1e-6)`,
       and that dy is `> 0`.
  2. `"PdfCanvas auto-scroll two steps 15 ms apart scroll 15 ms each"`:
     - arm at 1000 with `{x, H + 40}`;
     - `step_at(1015)` and `step_at(1030)` each grow `scroll` by `auto_scroll_dy(z, 15)`.
  3. `"PdfCanvas auto-scroll a late step scrolls by the 100 ms clamp"`:
     - arm at 1000;
     - `step_at(1500)` grows `scroll` by `auto_scroll_dy(z, kAutoScrollMaxElapsedMs)`.
  4. `"PdfCanvas auto-scroll the band inside the bottom edge scrolls down"`:
     - press `mid_page(rig, 4)`, which is in the canvas middle;
     - `move_at({x, H - (int)(kAutoScrollBandDip / 2)}, 1000)`, then `step_at(1040)`;
     - `scroll` grew by `auto_scroll_dy(zone_at(rig, that y), 40)`, which is `> 0`.
  5. `"PdfCanvas auto-scroll the extent follows the scroll"`:
     - press `line_start(rig, 3)`;
     - `at = {x, H - (int)(kAutoScrollBandDip / 2)}`, then `move_at(at, 1000)`;
     - `before` = `{live_extent_page, live_extent}`; then `step_at(1100)`;
     - `REQUIRE(scroll grew)`;
     - `check_extent_at(rig, Access::strip_extent_page_at(c, at.y), at)`;
     - `extent_moved(before, now)` is true. (No `gesture_moved` check: the press-to-band move has
       already crossed the drag threshold, so it could not fail. A no-motion auto-scroll cannot
       happen: a press in a band leaves that band dead, PR3-R3.)
  6. `"PdfCanvas auto-scroll a pointer back out of the zone stops at the next step"`:
     - arm at 1000 with `{x, H + 40}`;
     - `move_at(mid_page(rig, 4), 1010)`: `scroll` unchanged, still running (a move out of the
       zone does not stop; spec §3.4);
     - `step_at(1020)`: `scroll` unchanged, and `auto_scroll_running` is false.
  7. `"PdfCanvas auto-scroll a move in the zone steps by the time since the previous step"`:
     - arm at 1000 with `{x, H + 40}`;
     - `move_at({x, H + 60}, 1030)` grows `scroll` by `auto_scroll_dy(zone_at(rig, H + 60), 30)`,
       with no step call;
     - `move_at({x, H + 60}, 1045)` grows it by `auto_scroll_dy(..., 15)`: not 0, not 45.
  8. `"PdfCanvas auto-scroll at a document end keeps the pin and the current page"`. Two
     sections, each with its own `Rig`.
     - **Short document.** `kMarker`, zoom 0.25, `rig.enter_strip()`, `rig.canvas().strip_navigate(2)`.
       - Premises: `REQUIRE` `scroll == Approx(strip_layout.total_height() - H)` (at the end),
         `strip_pinned`, `current_page() == 2`, and
         `derive_current_page(strip_layout, scroll, H) == 3`: an unpinned recompute would move
         it, because at max scroll `derive_current_page` returns the last page
         (`StripScroll.hpp:38-48`, spec 4.6 rule 1).
       - Press `mid_page(rig, 0)`, then `move_at({x0, H + 40}, 1000)`, then `step_at(1050)`.
         `x0` is the press's x.
       - Check: `scroll` unchanged, `strip_pinned`, `current_page() == 2`.
     - **Long document.** `strip1000_at(rig, 0.4f, 3)`.
       - Premises: `REQUIRE` `strip_pinned`, `current_page() == 3`.
       - Press `line_start(rig, 3)`, then `move_at({x, H + 200}, 1000)`, then `step_at(1100)`.
       - `REQUIRE(scroll grew by more than 16)`. Past that the derived page is 4, not 3; if Task 4's
         tuning makes the premise fail, move the pointer deeper.
       - Check: `strip_pinned` is false;
         `current_page() == derive_current_page(layout, scroll, H)`; and that page is not 3.
  9. `"PdfCanvas auto-scroll a press in the bottom band waits for the middle"`. Two sections.
     - **Band press.** `by = H - (int)(kAutoScrollBandDip / 2)`, `mx = mid_page(rig, 5).x`.
       - `REQUIRE(Access::strip_extent_page_at(c, by) >= 0)`.
       - Press `{mid x of page 5, by}`. `REQUIRE(gesture_live)`: the press is on page 5.
       - `move_at({mx + 40, by}, 1000)` and `move_at({mx + 80, by}, 1050)`: not running, and
         `scroll` unchanged.
       - `move_at(mid_page(rig, 4), 1060)` (the middle), then `move_at({mx, by}, 1070)`: running.
       - `step_at(1110)`: `scroll` grew by `auto_scroll_dy(zone_at(rig, by), 40)`.
     - **Leaving the canvas.** The same band press, then `move_at({mx, H + 20}, 1000)`: running.
       Then `step_at(1040)`: `scroll` grew by `auto_scroll_dy(zone_at(rig, H + 20), 40)`
       (PR3-R2: the same depth as a live band).
  10. `"PdfCanvas auto-scroll a stopped timer's late step does nothing after a resize"` (PR3-R5's
      running guard; the one way to reach the step stopped, in the zone, with a live drag):
      - press `line_start(rig, 3)`, then `move_at({x, H + 40}, 1000)` (armed);
      - `const Px mid = mid_page(rig, 4);`, then `move_at(mid, 1010)`, then `step_at(1020)`:
        `REQUIRE(!auto_scroll_running)` and `REQUIRE(gesture_live)`;
      - shrink the canvas under the still pointer:
        `SetWindowPos(rig.canvas().hwnd(), nullptr, 0, 0, kWidth, mid.y + 10, SWP_NOMOVE | SWP_NOZORDER)`.
        `REQUIRE(zone_at(rig, mid.y).edge == ScrollEdge::Bottom)`: the pointer is now in the
        bottom band;
      - `const double s0 = scroll(rig);`, then `step_at(1060)`, standing in for a `WM_TIMER`
        queued before the `KillTimer`. Check: `scroll(rig) == s0` and not running.

      The guard is in from this task, so this row passes at once. Its control is the mutant
      "drop the running guard" (Mutation).

- [ ] **Step 2: Build and see them fail.** Expected: compile errors for the accessors.

- [ ] **Step 3: Implement.**
  - `Impl`: `now_ms` and `auto_scroll` as in Interfaces; include `<functional>`.
  - `kAutoScrollTimerId`: `inline constexpr UINT_PTR kAutoScrollTimerId = 0xA5C1;` in
    `PdfCanvasImpl.hpp`, which both `PdfCanvas.cpp` and `PdfCanvasStrip.cpp` include. A timer id
    is per window, so it only has to differ from other timers on the canvas, and the canvas has
    none today (`git grep -n SetTimer src/ui`).
  - `begin_selection`: after `impl_->drag.last_y_px = y_px;`:
    1. `stop_auto_scroll();` (a defence; no timer can be running at a press);
    2. `impl_->auto_scroll.begin(y_dip, vp_h_dip)`, from `GetDpiForWindow` and `GetClientRect`.
  - `on_mouse_move`'s strip branch: `strip_extend_to(x_px, y_px); auto_scroll_on_move(); return;`.
    It runs on every strip move, in the zone or not, so a pass through the middle wakes the bands
    (PR3-R3).
  - `auto_scroll_zone_now()`:
    - the DPI from `GetDpiForWindow(hwnd_)`;
    - `y = client_px_to_dip(drag.last_y_px)`;
    - `vp_h = client_px_to_dip(rc.bottom - rc.top)` from `GetClientRect`;
    - return `impl_->auto_scroll.zone(y, vp_h)`.
  - `auto_scroll_on_move()`:
    1. If the gesture is not Selecting, or there is no `live_selection`, return.
    2. `const AutoScrollZone z = auto_scroll_zone_now();`. Always call it.
    3. If `z.edge == ScrollEdge::None`, return.
    4. If not running: `if (SetTimer(hwnd_, kAutoScrollTimerId, kAutoScrollIntervalMs, nullptr)) impl_->auto_scroll.arm(impl_->now_ms());`,
       then return.
    5. Else `auto_scroll_step()`.
  - `auto_scroll_step()`, in this order. Task 3 adds the stale check as the first step.
    1. `if (!impl_->auto_scroll.running()) return;` (PR3-R5).
    2. If the gesture is not Selecting, there is no `live_selection`, `layout() != LayoutKind::Strip`,
       or `!strip_active()`: `stop_auto_scroll(); return;`.
    3. `const AutoScrollZone z = auto_scroll_zone_now();`. If None: `stop_auto_scroll(); return;`.
    4. `const double dy = auto_scroll_dy(z, impl_->auto_scroll.take_elapsed(impl_->now_ms()));`.
    5. `if (dy == 0.0 || !impl_->strip_view.can_scroll_by(dy)) return;` (PR3-R6).
    6. `impl_->strip_view.scroll_by(dy); strip_after_change();`. Always both: the strip's
       scroll-input contract (spec §3.4 step 4). The D11 re-map inside `strip_after_change` moves
       the extent.
  - `stop_auto_scroll()`: `if (hwnd_) KillTimer(hwnd_, kAutoScrollTimerId); impl_->auto_scroll.stop();`.
  - `Rig`'s constructor, after `set_view`: `Access::set_now_ms(*canvas_, 0);` (PR3-R8).

- [ ] **Step 4: Run** `[selection]` to `build\test-t2-sel.log`, then the whole binary to
  `build\test-t2.log`. Expected: all pass. That includes PR 2's "below the canvas" and "above the
  canvas" rows, unchanged (PR3-R8).

- [ ] **Step 5: Commit**
```powershell
git add src/ui/PdfCanvasImpl.hpp src/ui/PdfCanvas.hpp src/ui/PdfCanvas.cpp src/ui/PdfCanvasStrip.cpp tests/unit/CanvasRig.hpp tests/unit/test_canvas_cross_page_selection.cpp
git commit -m "feat(ui): a strip selection drag past the canvas edge auto-scrolls (#168)"
```

---

## Task 3: Stops, the stale step, `WM_TIMER`, CHANGELOG

**Files:**
- Modify: `src/ui/PdfCanvas.cpp`:
  - `cancel_gesture` (`:878-887`);
  - `on_left_button_up` (`:1148-1180`);
  - `handle_message` (`:1354`), a `WM_TIMER` case.
- Modify: `src/ui/PdfCanvasStrip.cpp`: `auto_scroll_step`'s first step.
- Modify: `CHANGELOG.md`: the #168 entry under Unreleased > Added.
- Test: `tests/unit/test_canvas_cross_page_selection.cpp` (append).

- [ ] **Step 1: Write the failing tests.** Same setup and helpers as Task 2. Each row arms with a
  press on `line_start(rig, 3)`, then `move_at({x, H + 40}, 1000)`, then
  `REQUIRE(auto_scroll_running)`.
  1. `"PdfCanvas auto-scroll a stale drag cancels at the step and never scrolls"`:
     `lose_capture_silently(c)`, then `step_at(1050)`. Check: `gesture_live` false,
     `auto_scroll_running` false, `scroll` unchanged.
  2. `"PdfCanvas auto-scroll stops on release"`:
     - `release(rig, {x, H + 40})`. The clock is still 1000, so the release's move steps 0 ms.
     - `auto_scroll_running` is false.
     - Then `step_at(1100)`, standing in for a `WM_TIMER` queued before the `KillTimer`: `scroll`
       is unchanged (PR3-R5).
  3. `"PdfCanvas auto-scroll stops when the drag is cancelled"`. `ReleaseCapture()` from the test
     sends `WM_CAPTURECHANGED`, which runs `cancel_gesture`. Check: `gesture_live` false and
     `auto_scroll_running` false.
  4. `"PdfCanvas auto-scroll stops on a layout switch"`: `rig.view().set_continuous(false);`, then
     `rig.canvas().switch_layout(LayoutKind::PagedSingle, true);`. Check: `auto_scroll_running`
     is false.
  5. `"PdfCanvas auto-scroll runs from a real WM_TIMER"`:
     - `const double s0 = scroll(rig);`, then `Access::set_now_ms(c, 1050);`.
     - Pump until `scroll(rig) != s0`, with a 5 s deadline (`REQUIRE` inside the loop, as
       `land_strip_until` does). Each turn:
       `PeekMessageW(&m, hwnd, WM_TIMER, WM_TIMER, PM_REMOVE)` → `DispatchMessageW`, else sleep
       1 ms.
     - Check: the growth equals `auto_scroll_dy(zone_at(rig, H + 40), 50)`. Later timer
       messages step 0 ms, because the clock stays at 1050.
     - Release at the end.

- [ ] **Step 2: Build, run `[selection]` and see them fail.** Expected failures:
  - rows 1-4: running is still true; row 1 also scrolled and the gesture is still live;
  - row 5: the deadline expires, because no `WM_TIMER` case exists.

- [ ] **Step 3: Implement.**
  - `cancel_gesture`: `stop_auto_scroll();` as its **first** statement, after the `impl_` check
    and before the `abort()` early return. A step's guards may already have ended the gesture; the
    timer must still die.
  - `on_left_button_up`: `stop_auto_scroll();` beside `impl_->drag = Impl::DragText{};`, after the
    switch. That is after the release's own move, which may step once at the release position, as
    any move does.
  - `auto_scroll_step`: a new first step, `if (cancel_stale_gesture()) return;` (spec §3.4 step 1).
    It reaches `cancel_gesture`, which stops the timer.
  - `handle_message`:
    `case WM_TIMER: if (w == kAutoScrollTimerId) { auto_scroll_step(); return 0; } break;`.
    `DestroyWindow` destroys the timer; no `WM_DESTROY` case is needed (spec §3.4 Stops).
  - `CHANGELOG.md`, in the #168 entry. Before "While a selection is being dragged, Home and End
    do nothing", add: "Dragging past the top or bottom edge of the view scrolls the document, faster
    the farther the pointer goes, so the selection can reach pages that are not on screen."
    Re-wrap the paragraph to the file's width.

- [ ] **Step 4: Run** `[selection]` to `build\test-t3-sel.log`, then the whole binary to
  `build\test-t3.log`. Expected: all pass.

- [ ] **Step 5: Commit**
```powershell
git add src/ui/PdfCanvas.cpp src/ui/PdfCanvasStrip.cpp tests/unit/test_canvas_cross_page_selection.cpp CHANGELOG.md
git commit -m "feat(ui): every exit stops the selection auto-scroll; WM_TIMER drives it (#168)"
```

---

## Task 4: The real-input check and tuning (controller, with the user's yes first)

This task is run by the controller, not a subagent: real input takes the foreground.

- [ ] **Step 1: Ask the user** in chat, in 繁中. Say what the run does: it takes the mouse and the
  foreground for about a minute, opens `strip-1000.pdf` in a Release build of this branch, and
  overwrites `session.json` and the MRU unless wrapped. Wait for a clear yes.
- [ ] **Step 2: Run** the scripted SendInput recipe from `reference_litepdf_scripted_gui_smoke`.
  Follow its "Read first" list: DPI-aware capture, pixel-free oracles, the smoke-script wrapping
  rules. Steps:
  1. Open `tests\fixtures\strip-1000.pdf` in the strip.
  2. Press on page 3's line.
  3. Move the pointer 40 DIP below the canvas and hold it there until page 8's top is in view.
  4. Move back onto page 8's line, then release.
  5. Ctrl+C.
  6. Read the clipboard. Save the clipboard first and restore it afterwards, as smoke Row 19
     does.

  Pages here are the reader's 1-based numbers, as spec §5.4 counts them: "page 3" is the line
  `Strip page 3 of 1000.` (index 2), unlike Tasks 2-3's 0-based indexes. "In view" means page 8's
  line is above the bottom band, not just its top edge: keep holding until it is.

  Oracle: the clipboard equals `Strip page 3 of 1000.` … `Strip page 8 of 1000.` joined by CRLF,
  the first and last cut where the press and release fell.

  Record, from the run's log or timing:
  - how long the hold took to bring page 8 into view;
  - whether continuous pointer motion in the zone kept up (spec §6 item 3). A move in the zone
    runs a step and a re-map, and paint must not fall behind: the strip must not visibly lag the
    pointer, and the time to page 8 must be within 2× what the constants predict.
- [ ] **Step 3: Tune** with the user. They judge the feel:
  - the band's width;
  - the speed just past the edge;
  - the speed far below it.

  Change only the PR3-R9 constants. Keep `kAutoScrollMaxSpeed × kAutoScrollMaxElapsedMs` at or
  below 600 DIP (PR3-R9 explains what that bound does and does not promise). Re-run the whole
  binary to `build\test-t4.log` after each change: the rows read the constants, so they must stay
  green.
- [ ] **Step 4: Commit** the tuned constants, if they changed, with the measured figures in the
  message:
```powershell
git add src/ui/detail/SelectionDrag.hpp
git commit -m "tune(ui): auto-scroll constants from the real-input check (#168)"
```
  Record the outcome (oracle result, time to page 8, the paint observation, final constants) in
  the PR description.

---

## Mutation (at the PR-merge gate, per `mutation-test-hygiene`)

Each mutant must fail at least one named row:

| Mutant | Row that fails |
|---|---|
| drop the step's at-end guard (`can_scroll_by`), so it always scrolls and calls `strip_after_change` | Task 2 row 8, short document |
| drop the running guard at the top of the step | Task 2 row 10 |
| drop the step's `strip_after_change` | Task 2 row 8, long document; row 5 |
| drop the band-press rule (`begin` sets both bands live) | Task 2 row 9 |
| `take_elapsed` measures since `arm`, not since the previous step | Task 2 row 2 |
| re-arm on every in-zone move (`arm(now)` instead of a step) | Task 2 row 7 |
| drop the 100 ms clamp | Task 2 row 3 |
| drop the step's out-of-zone stop | Task 2 row 6 |
| drop the stale check in the step | Task 3 row 1 |
| drop `stop_auto_scroll` from `on_left_button_up` **and** move `cancel_gesture`'s stop after its `abort()` early return | Task 3 row 2 |
| drop `stop_auto_scroll` from `cancel_gesture` | Task 3 rows 3 and 4 |
| sign flip: Top scrolls down | Task 1 dy row |

Two mutants are not run:
- Spec §5.5's "skip `strip_after_change` when a step's `scroll_by` moved nothing" is equivalent
  under PR3-R6. The first and third mutants above replace it. Spec §5.5 was amended to say so at
  this plan's gate (`1b9d9bc`).
- Dropping `stop_auto_scroll` from `on_left_button_up` **alone** is masked. Its `ReleaseCapture()`
  sends `WM_CAPTURECHANGED` synchronously into `cancel_gesture`, whose first statement stops the
  timer even though `abort()` then finds nothing live. The two stops cover each other on the
  release path, so the mutant row above drops both. The explicit release stop stays: it does not
  depend on the capture still being held when the release runs.

## Not in this PR

- Horizontal auto-scroll; auto-scroll in the paged layouts (spec R4, D12).
- Whole-document Select All (#258).
- Cleanup of the merged #168 PR 1/PR 2 branches and worktrees (handoff 2026-12-09, item 3). That is
  housekeeping, done apart from this plan with the user's yes.
