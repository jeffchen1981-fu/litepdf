# Two-column strip (#167) PR 4 — mode, menu and strip → strip carry — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let the reader reach the two-column strip: with Two-Page Spread on, View > Continuous
Scroll turns the paged spread into two columns that scroll as one strip, and back.

**Architecture:** A second registry preference, `TwoPageContinuous` (default off), and
`effective_layout` returning `{kind, columns}` decide the layout. One header, `ApplyLayout.hpp`,
applies it to the view and the canvas, so `MainWindow` and the canvas rig run the same code.
`switch_layout` learns the strip → strip case: the carried page keeps its screen x and a thumb
drag's flags survive.

**Tech Stack:** C++17, MSVC (VS 2022 BuildTools), CMake, Catch2, Win32 + Direct2D, PowerShell 5.1.

**Spec:** `docs/superpowers/specs/2026-12-12-two-column-strip-167-design.md` §4.1, §4.8, §5.4, §5.5,
the PR 4 mutant of §5.6, and §6–§9, **as amended with this plan** (next section).

**Base:** `origin/main` at `6b7edaa`. The anchors below are that commit's.

## Spec amendments made with this plan

- **A1 — a page that cannot be sized takes its row partner's size in two columns** (§4.2). This is
  the item owed since PR 2: a pair with one unsizable page fits by its partner
  (`DocumentView.cpp:523-527`) but the strip lays that page out at page 0's size, so the row can be
  wider than the viewport at Fit Width. The layout changes, not the fit: #198's ruling is that a
  good page never shrinks for a page that shows nothing. With both pages of a row unsizable, the
  fit and the layout both use page 0's size already. One column is unchanged.
- **A2 — the page observer is not called at all** by a Two-Page toggle inside the strip (§5.4 said
  "called once"). The carried page is already the view's current page.
- **A3 — the horizontal carry's two edge cases** (§4.8). In one column a page that fits the viewport
  is centred whatever the pan, so there the pan becomes 0. In two columns, if the clamp or a
  smaller page width leaves the carried page off screen, the §4.7 pin rule brings it back. Leaving
  two columns for the paged single page also carries the page's own x: the strip's pan places the
  spine there, so handing it on would throw a right page to its right edge. (Two columns with
  `ContinuousScroll` off, then Two-Page off, reaches it.)
- **A4 — `ApplyLayout.hpp`** (§4.1). `MainWindow` is not in the unit-test binary. The L1 cap on every
  call and the Two-Page handler's snap rule move to functions the rig can call.
- **A5 — smoke "sets the default" by removing the value** (§5.4), as it does for `ContinuousScroll`:
  a missing value is the default.
- **A6 — the measurement** (§5.5): `large.pdf` is US Letter, not A4, and each arm scrolls 3 rows, not
  10 pages, because the cost repeats once per row.

§4.1's anchors moved: `effective_layout` is `EffectiveLayout.hpp:37`, `apply_effective_layout`
`MainWindow.cpp:1107`, the menu arm `:1916`, `IDM_VIEW_DUAL_PAGE` `:2086`, `IDM_VIEW_CONTINUOUS`
`:2124`. §5.4's: smoke Row 22 `smoke-test.ps1:1921`, Row 43 `:2427`, `Set-SmokeDefaultPref` `:124`,
called at `:172` and `:2571`.

## Global Constraints

- **Build Release only**, from PowerShell at the worktree root:
  `& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target litepdf_unit_tests --config Release`.
  `ctest.exe` is in the same directory. Every "Run" builds first and reads the build's exit code
  before the test's.
- **`third_party/mupdf` is empty in a worktree.** Junction it to
  `C:\Users\User\projects\litepdf\third_party\mupdf` (memory `reference_litepdf_build_test_commands`)
  and check that `third_party\mupdf\platform\win32\mupdf.sln` exists before configuring.
- Run tests with `build\tests\Release\litepdf_unit_tests.exe "<filter>"`. No comma in a test name;
  ASCII names only.
- Commit with `git add <paths>`, never `-a`; never bare `git stash`.
- **One column's behaviour and numbers do not change.** No existing test's expected value is edited,
  except the two `test_effective_layout.cpp` cases and the two `test_strip_overlay.cpp` cases named
  in Task 4.
- `TwoPageContinuous`: REG_DWORD under `HKCU\SOFTWARE\LitePDF\Settings`, non-zero = on, missing or
  wrong type = **off**. Neither menu item changes the other's state.
- L1 entry cap: 10 for `{Strip, 2}`, 5 otherwise, set on every `apply_layout` call.
- Every smoke or GUI run goes through a wrapper that saves and restores `session.json`,
  `running.lock`, the MRU key **and both preference values** (memory
  `reference_litepdf_smoke_script_rules`).
- Mutants: break one thing, build, see the named test fail, restore, `touch` the file, rebuild.

## Review Focus

1. **Two-Page pressed many times quickly in a two-column tab** → it ends where the count says, with
   no crash and a stable scroll range. Task 5, Row 22 step e.
2. **A background two-page tab when the preference is turned off in another tab** → switching to it
   shows the paged spread on its own pair. Task 5, Row 22 step f.
3. **Two-Page pressed while a selection is being dragged** → the drag ends cleanly and the new layout
   takes clicks. Task 2, "a live drag ends at a strip to strip switch".
4. **A one-page document with two columns on** → the page shows in the left column; Home, End and a
   toggle back do nothing harmful. Task 4, "a one-page document in two columns".
5. **Rotating while a right page is current in two columns** → that page stays current and on screen.
   Task 4, "a rotation keeps a right page current".

## File Structure

| File | Change |
|---|---|
| `src/core/ViewPrefs.{hpp,cpp}` | the second value |
| `src/ui/detail/StripViewport.hpp` | `place_page_x` |
| `src/ui/PdfCanvasStrip.cpp`, `PdfCanvas.hpp` | strip → strip carry, thumb flags, partner sizes |
| `src/ui/detail/StripLayout.hpp` | `use_partner_sizes` |
| `src/core/DocumentView.{hpp,cpp}` | `has_own_size` |
| `src/ui/detail/EffectiveLayout.hpp` | `{kind, columns}`, menu state, `continuous_toggle` deleted |
| `src/ui/detail/ApplyLayout.hpp` (new) | `apply_layout`, `two_page_kick_page` |
| `src/ui/MainWindow.{hpp,cpp}` | wiring |
| `tests/unit/test_apply_layout.cpp` (new) | rig tests of the wiring |
| `scripts/smoke-test.ps1`, `docs/SMOKE-CHECKLIST.md`, `CHANGELOG.md`, `README.md` | Tasks 5, 6 |

---

## Task 1: The `TwoPageContinuous` preference

**Files:**
- Modify: `src/core/ViewPrefs.hpp`, `src/core/ViewPrefs.cpp`
- Test: `tests/unit/test_view_prefs.cpp`

**Interfaces:**
- Produces: `static constexpr bool kTwoPageContinuousDefault = false;`
  `bool two_page_continuous() const noexcept;` `void set_two_page_continuous(bool on) noexcept;`

- [ ] **Step 1: Write the failing tests**, in the file's own style (`kTestKey`, `delete_test_key()`
  first and last):

```cpp
TEST_CASE("ViewPrefs: two-page continuous is off when missing", "[view_prefs]")
    // load() on no key: CHECK_FALSE(two_page_continuous()); CHECK(continuous_scroll());
TEST_CASE("ViewPrefs: the two values round trip apart", "[view_prefs]")
    // save (scroll false, two-page true), load in a fresh object: false / true.
    // Then save (true, false), load: true / false.
TEST_CASE("ViewPrefs: a two-page value of the wrong type is ignored", "[view_prefs]")
    // TwoPageContinuous = REG_SZ L"1" (4 bytes, reads as non-zero), ContinuousScroll = DWORD 0:
    // CHECK_FALSE(two_page_continuous()); CHECK_FALSE(continuous_scroll());
```

- [ ] **Step 2: Build; expect a compile failure** on `two_page_continuous`.
- [ ] **Step 3: Implement.** One file-local `read_flag(HKEY, name, default)` and one
  `write_flag(HKEY, name, bool)` serve both values. `load` resets both to their defaults first.
  `save` attempts both writes even when the first fails, and returns true only when both succeed.
  Add the value to the header's "Values" table:
  `TwoPageContinuous (REG_DWORD)  the same choice for a tab in two-page view: non-zero = two-column strip; missing = paged spread (#167).`
  Change `ContinuousScroll`'s line to say it applies to a tab that is not in two-page view.
- [ ] **Step 4: Run** `"[view_prefs]"`: PASS.
- [ ] **Step 5: Commit** `feat(core): TwoPageContinuous preference, default off (#167)`.

## Task 2: Strip → strip switch in the canvas

**Files:**
- Modify: `src/ui/detail/StripViewport.hpp` (beside `set_desired_pan_x`, `:477`),
  `src/ui/PdfCanvasStrip.cpp:199-306` and `:447-482`, `src/ui/PdfCanvas.hpp:789-791` and the
  `switch_layout` comment
- Test: `tests/unit/test_strip_columns.cpp`, `tests/unit/test_canvas_two_column_strip.cpp`,
  `tests/unit/CanvasRig.hpp`

**Interfaces:**
- Produces: `void StripViewport::place_page_x(int page, double x)`; `apply_layout_carry` gains a last
  parameter `std::optional<double> page_x`; rig readers `Access::thumb_drag_live(c)` and
  `Access::thumb_drag_dead(c)`.

- [ ] **Step 1: Write the failing viewport tests** (`test_strip_columns.cpp`, `[ui][strip]`):

```cpp
TEST_CASE("StripColumns: place_page_x puts the page's left edge at x", "[ui][strip]")
    // make2(same(3, 1200, 400), 1000, 400): W = 2408, pan in [-1408, 0].
    // navigate(2); place_page_x(2, -150): page_rect(2).x == Approx(-150); pinned(); current_page() == 2.
    // navigate(1); place_page_x(1, 50): clamped, page_rect(1).x == Approx(0).
TEST_CASE("StripColumns: place_page_x brings a page the clamp leaves off screen back", "[ui][strip]")
    // sizes {100x400, 100x400, 2000x400}, vp 1000 x 400: navigate(1); place_page_x(1, -500):
    // page_rect(1).x >= 0 and page_rect(1).x + 100 <= 1000; pinned().
TEST_CASE("StripViewport: place_page_x in one column", "[ui][strip]")
    // one column, vp 1000 x 400. sizes {1500x400}: navigate(0); place_page_x(0, -200):
    //   page_rect(0).x == Approx(-200).
    // sizes {300x150, 1500x150}: navigate(0); place_page_x(0, 40): pan_x_eff() == 0 (page 0 fits, so
    //   it is centred whatever the pan).
```

- [ ] **Step 2: Write the failing canvas tests** (`test_canvas_two_column_strip.cpp`,
  `[ui][canvas][strip]`). `to_columns(rig, n)` = `view().set_dual_page(n == 2)`,
  `switch_layout(LayoutKind::Strip, n, true)`, `strip_kick(KickReason::Spread)`.

```cpp
TEST_CASE("PdfCanvas strip to strip: a right page and its offset survive a round trip", ...)
    // Rig (kPairs, Fit Width); enter_strip(); strip_scroll_to(c, {2, 300.0}); z1 = view().zoom_pct().
    // to_columns 2: z2 = zoom; strip_position.page == 2; offset == Approx(300 * z2 / z1);
    //   strip_pinned; view().current_page() == 2.
    // to_columns 1: page 2, offset Approx(300).margin(0.01), current 2.
TEST_CASE("PdfCanvas strip to strip: the page keeps its screen x at a custom zoom", ...)
    // zoom 3.0 (page 1260 wide, viewport about 983); enter_strip(); strip_navigate(2);
    // pan_by(-200, 0): strip_page_rect(2).x == Approx(-200).
    // to_columns 2: x == Approx(-200). to_columns 1: x == Approx(-200).
TEST_CASE("PdfCanvas two-column: leaving for a single page keeps the page's x", ...)
    // zoom 3.0; enter_two_column_strip(); strip_navigate(2): x == Approx(0). pan_by(-100, 0):
    //   x == Approx(-100). view().set_dual_page(false); view().set_continuous(false);
    //   switch_layout(PagedSingle, 1, true): rig.pan_x() == Approx(-100) (today: the clamp's
    //   1000 - 1260 = -260).
TEST_CASE("PdfCanvas strip to strip: a live thumb drag is ignored until it ends", ...)
    // enter_strip(); strip_navigate(2). Positive control: SendMessageW(hwnd, WM_VSCROLL,
    //   SB_THUMBTRACK, 0) ends the pin (CHECK_FALSE strip_pinned) and sets live.
    // to_columns 2: live and dead both true, pinned. SB_THUMBTRACK again: still pinned (ignored).
    // SB_ENDSCROLL: both false. SB_THUMBTRACK: the pin ends.
TEST_CASE("PdfCanvas strip to strip: a tab switch keeps a dead thumb drag dead", ...)
    // enter_strip(); SB_THUMBTRACK; DocumentView& b = rig.second_view(kPairs);
    // b.set_dual_page(true); b.set_continuous(true); canvas.set_view(&b);
    // switch_layout(Strip, 2, false); canvas.apply_viewport(); canvas.strip_kick(
    //   strip_kick_actions(KickReason::TabSwitch), nullptr).
    // dead is true; SB_THUMBTRACK leaves strip_pinned true.
TEST_CASE("PdfCanvas: entering the strip from a paged layout clears a dead thumb drag", ...)
    // enter_strip(); SB_THUMBTRACK; view().set_continuous(false); view().set_dual_page(true);
    // switch_layout(PagedSpread, 1, true): dead. view().set_dual_page(false);
    // view().set_continuous(true); switch_layout(Strip, 1, true): live and dead both false.
TEST_CASE("PdfCanvas strip to strip: a live drag ends at a strip to strip switch", ...)
    // selection.pdf, Layout::Single, enter_strip(), a press on page 1's text (gesture_live true);
    // to_columns 2: gesture_live false; a new press on page 1 is live again.
```

- [ ] **Step 3: Build; expect a compile failure** on `place_page_x`; stub it as a no-op and run:
  the canvas tests for x, the thumb drag and the dead drag FAIL. The offset, paged-entry and
  selection cases may already pass; they pin behaviour this task must not break.
- [ ] **Step 4: Implement `place_page_x`.** One column with `width(page) <= vp_w_ + kStripFitTolDip`:
  `desired_pan_x_ = 0`. Otherwise
  `desired_pan_x_ = effective_pan_x(pan_x_eff() + x - page_rect(page).x, content_width(), vp_w_)`,
  then `keep_pin_on_screen()`. A no-op without a layout or for a page out of range. Not an input:
  it never ends the pin itself.
- [ ] **Step 5: Implement the switch.** In `switch_layout`:
  - after `carried` is captured, when `was_strip`, the strip view has a layout, and either
    `next == LayoutKind::Strip` or the outgoing `strip_columns` is 2, keep
    `page_x = impl_->strip_view.page_rect(carried.page).x` (before `strip_columns` is overwritten);
  - the flags are cleared only when `impl_->strip && !was_strip`; a strip → strip switch touches
    neither (`strip_kick`'s relayout then marks a live drag dead); leaving the strip is unchanged;
  - pass `page_x` to `apply_layout_carry`, whose `Strip` case calls `sv.place_page_x(c.page, *page_x)`
    when it has a value, else today's `set_desired_pan_x(pan)` + `bring_page_on_screen_x(c.page)`.
    Clamp `c.page` before both, as today. Its `PagedSingle` case clamps `*page_x` instead of `pan`
    when it has a value; `PagedSpread` ignores it (pan 0, as today).

  Update the comments that say a strip entry always clears the flags, and `switch_layout`'s header
  comment ("into or out of the strip") to name the one ↔ two column switch.
- [ ] **Step 6: Run** `"[strip]"`, `"[canvas]"`: PASS.
- [ ] **Step 7: Mutants:** the pan scaled instead of `place_page_x` → "keeps its screen x"; the flags
  cleared on every strip entry → both thumb cases; the flags never cleared → "entering the strip
  from a paged layout"; `page_x` kept for strip → strip only → "leaving for a single page";
  no `keep_pin_on_screen` → "brings a page the clamp leaves off screen back".
- [ ] **Step 8: Commit** `feat(strip): carry the reader between one and two columns (#167)`.

## Task 3: An unsizable page takes its row partner's size (A1)

**Files:**
- Modify: `src/ui/detail/StripLayout.hpp`, `src/core/DocumentView.{hpp,cpp}`,
  `src/ui/PdfCanvasStrip.cpp:308-317`
- Test: `tests/unit/test_strip_layout_rows.cpp`, `tests/unit/test_canvas_two_column_strip.cpp`

**Interfaces:**
- Produces: `void use_partner_sizes(std::vector<StripPageSize>& sizes, const std::function<bool(int)>& has_own_size)`
  (two-column rows only; the caller checks the column count);
  `bool DocumentView::has_own_size(int page) const noexcept`: true when the size cache holds a usable
  size for `page`. It reads the cache and never the document, so it is meaningful after
  `page_sizes()`.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST_CASE("StripLayout: an unsized page takes its row partner's size", "[ui][strip]")
    // 8 sizes, all distinct; own size for 0, 1, 4, 7 only (kDamaged's shape).
    // After: size[2] == size[1]; size[3] == size[4]; 5 and 6 unchanged (neither has one);
    // 0, 1, 4 and 7 unchanged.
    // An odd tail with no own size (6 sizes, page 5 unsized) is unchanged.
TEST_CASE("PdfCanvas two-column: a row with an unsizable page fits the viewport", "[ui][canvas][strip]")
    // Rig(kWidth, kHeight, Layout::Single, kDamaged); enter_two_column_strip(); strip_navigate(4);
    // set_zoom_mode_fit_width(); apply_viewport(); strip_kick(KickReason::Zoom).
    // rect(4).w == Approx(slot_w(c)) (the good page is not shrunk); rect(3).w == Approx(rect(4).w);
    // rect(3).h == Approx(rect(4).h); strip_pan_x(c) == 0; hwheel(c, 120) leaves strip_pan_x 0.
    // rig.rotate(true): rect(4).w == Approx(800 * view().zoom_pct()); rect(3).w == Approx(rect(4).w).
TEST_CASE("PdfCanvas strip: an unsizable page keeps page 0's size in one column", "[ui][canvas][strip]")
    // Same fixture, enter_strip(), zoom 1.0 + strip_kick(Zoom): rect(3).w == Approx(420),
    // rect(3).h == Approx(595).
```

- [ ] **Step 2: Build; expect a compile failure**; with a no-op `use_partner_sizes` the first two
  FAIL and the one-column case passes.
- [ ] **Step 3: Implement.** Rows are the pairs `(2r−1, 2r)`. `strip_build_layout` calls it when
  `impl_->strip_columns == 2`, after filling `strip_sizes` from `page_sizes()` (already turned, so a
  rotated view needs nothing more). Do not touch `set_viewport` or `fill_page_sizes`.
- [ ] **Step 4: Run** `"[strip]"`, `"[canvas]"`, `"[core][view]"`: PASS.
- [ ] **Step 5: Mutant:** the call made for one column too → the one-column case.
- [ ] **Step 6: Commit** `fix(strip): size an unreadable page like its row partner (#167)`.

## Task 4: The mode, the menu and the wiring

**Files:**
- Modify: `src/ui/detail/EffectiveLayout.hpp:14-70`, `src/ui/MainWindow.cpp:1107-1136`,
  `:1916-1925`, `:2086-2106`, `:2124-2144`, `src/ui/MainWindow.hpp:159-173`
- Create: `src/ui/detail/ApplyLayout.hpp`, `tests/unit/test_apply_layout.cpp`
- Test: `tests/unit/test_effective_layout.cpp:29-47`, `tests/unit/test_strip_overlay.cpp:147-175`,
  `tests/CMakeLists.txt`, `tests/unit/CanvasRig.hpp`

**Interfaces:**
- Consumes: Task 1's accessors; Task 2's strip → strip switch.
- Produces:

```cpp
// EffectiveLayout.hpp
friend bool operator==(const EffectiveLayout&, const EffectiveLayout&);   // and !=, defined inline
EffectiveLayout effective_layout(bool has_view, bool spread, bool pref_continuous,
                                 bool pref_two_page_continuous, bool format_ok) noexcept;
ContinuousMenuState continuous_menu_state(bool has_view, bool format_ok, bool spread,
                                          bool pref_continuous, bool pref_two_page_continuous) noexcept;
// ApplyLayout.hpp, namespace litepdf::ui
void apply_layout(PdfCanvas& canvas, litepdf::core::DocumentView* view,
                  const EffectiveLayout& target, bool carry_position);
int two_page_kick_page(PdfCanvas& canvas, litepdf::core::DocumentView& view);
```

- [ ] **Step 1: Rewrite the pure tests.** Replace "spread wins over the preference" and "the strip
  needs the preference and a format that passed" with one case that checks **all 32 inputs** of
  `effective_layout` against the spec's five rows:

| Condition | Result |
|---|---|
| no view | `{PagedSingle, 1}` |
| spread, `pref_two_page_continuous`, `format_ok` | `{Strip, 2}` |
| spread, otherwise | `{PagedSpread, 1}` |
| no spread, `pref_continuous`, `format_ok` | `{Strip, 1}` |
| otherwise | `{PagedSingle, 1}` |

  Write the rows out as literals for the 16 inputs with a view; a loop checks the 16 without one.
  Rewrite "continuous menu state": enabled is `has_view && format_ok`; checked is
  `pref_two_page_continuous` in a spread tab and `pref_continuous` otherwise, each case with the
  other preference set the opposite way, plus both on and both off. Delete "continuous toggle".
- [ ] **Step 2: Write the failing wiring tests** (`test_apply_layout.cpp`, `[ui][canvas][strip]`;
  register it in `tests/CMakeLists.txt` after `test_canvas_two_column_text.cpp`):

```cpp
TEST_CASE("apply_layout: one column to two and back", ...)
    // Rig single; apply {Strip,1}, strip_kick(Layout); view().set_dual_page(true); apply {Strip,2}:
    // strip_columns 2, view().continuous(), view().two_column(), l1_capacity 10.
    // view().set_dual_page(false); apply {Strip,1}: columns 1, not two_column, capacity 5.
TEST_CASE("apply_layout: the same target switches nothing", ...)
    // in {Strip,2}: render_epoch() is unchanged by a second apply {Strip,2} with carry true.
TEST_CASE("apply_layout: a tab switch sets the incoming view's cap", ...)
    // canvas in {Strip,1} with the rig's view; second_view(kPairs).set_l1_capacity(10);
    // canvas.set_view(&second); apply_layout(canvas, &second, {Strip,1}, false):
    // second.l1_capacity() == 5 and second.continuous().
TEST_CASE("apply_layout: no view is paged single", ...)
    // from {Strip,2}: set_view(nullptr); apply_layout(canvas, nullptr, {PagedSingle,1}, false):
    // layout() == PagedSingle.
TEST_CASE("two_page_kick_page: a strip is not snapped to the left page", ...)
    // {Strip,1}, strip_navigate(2), count observer calls from here; view().set_dual_page(true);
    // apply {Strip,2} with carry; two_page_kick_page == 2; strip_kick(Spread);
    // current_page 2, strip_pinned, observer calls 0.
TEST_CASE("two_page_kick_page: the paged spread is snapped", ...)
    // Rig single; canvas.change_current_page(2); view().set_dual_page(true);
    // apply {PagedSpread,1} with carry; two_page_kick_page == 1; current_page 1; one observer call.
TEST_CASE("apply_layout: a one-page document in two columns", ...)
    // blank-1page.pdf, Layout::Single: view().set_dual_page(true); apply {Strip,2}; strip_kick(Layout).
    // rect(0).x + rect(0).w <= viewport_w / 2; key(VK_END), key(VK_HOME): current_page 0.
    // set_dual_page(false); apply {Strip,1}; strip_kick(Spread): current_page 0.
TEST_CASE("apply_layout: a rotation keeps a right page current", ...)
    // {Strip,2}, strip_navigate(2); rig.rotate(true): current_page 2 and 2 is in strip_on_screen.
```

- [ ] **Step 3: Build; expect a compile failure.**
- [ ] **Step 4: Implement `EffectiveLayout.hpp`.** Delete `ContinuousToggle` and `continuous_toggle`.
  Rewrite the comments that say the spread wins, that the check mark comes "from the preference
  alone", and that the kind is returned alone "until the two-column mode ships".
- [ ] **Step 5: Implement `ApplyLayout.hpp`** (inline; includes `PdfCanvas.hpp`, `DocumentView.hpp`,
  `EffectiveLayout.hpp`). `apply_layout`, in this order:
  1. with a view: `set_continuous(target.kind == Strip)`, then
     `set_l1_capacity(l1_capacity_for(target))`, on every call;
  2. `current = {canvas.layout(), canvas.strip_columns()}`;
  3. if either kind is `Strip` and `target != current`:
     `canvas.switch_layout(target.kind, target.columns, carry_position)`;
  4. else `canvas.set_dual_page(target.kind == PagedSpread)`.

  `two_page_kick_page`: when `canvas.layout() == PagedSpread`, `change_current_page` to the pair's
  left page and return it; otherwise return `view.current_page()` and change nothing.
- [ ] **Step 6: Wire `MainWindow`.**
  - `apply_effective_layout` computes the target with both preferences and calls `apply_layout`.
  - `continuous_item_state` passes `v && v->dual_page()` and both preferences.
  - `IDM_VIEW_DUAL_PAGE`: toggle the flag, `apply_effective_layout(tab, true)`, then
    `kick_render(two_page_kick_page(*canvas_, *v), KickReason::Spread)`; return early when `canvas_`
    is null.
  - `IDM_VIEW_CONTINUOUS`: after the unchanged enabled check, flip `TwoPageContinuous` when
    `v->dual_page()`, else `ContinuousScroll`; `save()`; `apply_effective_layout(tab, true)`;
    `kick_render(v->current_page(), KickReason::Spread)`. It never calls `set_dual_page`.
  - Update the comments at each site and in `MainWindow.hpp`, and the rig's "No MainWindow wiring
    yet (PR 4)".
- [ ] **Step 7: Build every target** (no `--target`): no new warning. Run `"[effective_layout]"`,
  `"[canvas]"`, `"[strip]"` and `"EffectiveLayout*"`: PASS.
- [ ] **Step 8: Mutants:** the snap done for every `dual_page()` view (§5.6's PR 4 mutant) → "a strip
  is not snapped"; the cap set only when switching → "sets the incoming view's cap"; `target != current`
  comparing kinds only → "one column to two and back".
- [ ] **Step 9: Commit** `feat(ui): continuous scroll in two-page view (#167)`.

## Task 5: Smoke rows

**Files:**
- Modify: `scripts/smoke-test.ps1:94-147`, `:818-830`, `:855-861`, `:1921-1940`

- [ ] **Step 1: Own both preferences.** The capture, `Get-ContinuousPref`, `Set-SmokeDefaultPref`,
  `Restore-ContinuousPref` and `Wait-ContinuousPref` handle `ContinuousScroll` **and**
  `TwoPageContinuous`: captured with kind before the first launch
  (`GetValue(name, $null, 'DoNotExpandEnvironmentNames')`, so a wrong-typed value is put back as it was), both removed by
  `Set-SmokeDefaultPref`, both restored (or removed) by the one latched restore, and the key deleted
  only when the run created it and it is empty. `Get-ContinuousPref` and `Wait-ContinuousPref` take
  `-Name` with default `ContinuousScroll`, so existing calls stay as they are.
- [ ] **Step 2: Add `Get-TwoColumnExpectedHeight -Zoom`** beside `Get-StripExpectedHeight`: 500 pages
  make 251 rows (the cover, then 250), so `8.0 + 251.0 * (792.0 * $Zoom + 8.0)`.
- [ ] **Step 3: Rewrite Row 22.** It starts from Row 21's state: page 30, zoom `$zMenu`, a one-column
  strip. The range tells one column from two; `vscroll` alone cannot. Every wait uses
  `Wait-StripState` on the range, pos or page box; check marks are read after it. Each failure prints
  the last reading. The second tab is a copy of `large.pdf` in its own temp directory, removed in a
  `finally` (Row 45's pattern, `:2519`); it opens at 100 %, so its ranges are the two formulas at 1.0.
  - **a.** 40062 → no scroll bar; 40062 checked, 40066 **unchecked**.
  - **b.** 40066 → two-column range (±2), page box 30; `TwoPageContinuous` 1, `ContinuousScroll` still
    1; both items checked.
  - **c.** `page-box-go 31` (a right page) → pos `15 × (792 × $zMenu + 8)` (±1). 40062 → one-column
    range, page box 31, pos `30 × (792 × $zMenu + 8)` (±1); 40062 unchecked, 40066 checked. 40062 →
    two-column range, page box 31, the first pos again.
  - **d.** Forward the copy → tab 2 active, one-column range at 1.0; 40062 unchecked, 40066 checked. 40033 →
    tab 1: two-column range, page box 31, its pos (±1).
  - **e.** 40062 posted 10 times, then 40064 (Status Bar) as Row 23's FIFO barrier: once `client_h` has
    changed, all ten have run. 40064 again restores it. Then: two-column range, page box 31, the same
    pos (±1); five readings 100 ms apart agree; the process is alive.
  - **f.** 40034 → tab 2; 40062 → two-column range at 1.0 at once (`TwoPageContinuous` is 1), both
    items checked;
    40066 → no scroll bar, `TwoPageContinuous` 0, 40066 unchecked, 40062 checked. 40033 → tab 1: no
    scroll bar, page box 30 (the pair's left page).
  - **g.** 40034, 40062 → tab 2 back to the one-column range at 1.0, `ContinuousScroll` still 1. 40030 (Tab Close) → `tab-enum`
    reads one tab, tab 1. Row 23 then runs unchanged.
- [ ] **Step 4: Run the whole script through the wrapper**, `-ExpectDev`, in the background with file
  redirects. Expect every row `[OK]`, and both registry values, `session.json` and the MRU as before.
- [ ] **Step 5: Prove the row can fail:** with the exe built from Task 4's "comparing kinds only"
  mutant, Row 22 step c fails on the range. Restore and rebuild.
- [ ] **Step 6: Commit** `test(smoke): two-column strip rows; own both layout preferences (#167)`.

## Task 6: Documents

**Files:**
- Modify: `CHANGELOG.md` (`[Unreleased]`), `README.md:41`, `docs/SMOKE-CHECKLIST.md:18-31`,
  `docs/superpowers/specs/2026-10-22-continuous-scroll-design.md`

- [ ] **Step 1: CHANGELOG**, under `### Added`:

  > - Continuous scroll now works in two-page view. With Two-Page Spread on (Ctrl+Shift+D), choose
  >   View > Continuous Scroll to scroll the pages as two columns, the cover on its own row and then
  >   the pairs side by side. Text selection, Select All and search highlights work as they do in one
  >   column. The choice is remembered apart from the one for single pages and starts off, so
  >   two-page view opens as before (#167).

  and under `### Changed`:

  > - In two-page view, View > Continuous Scroll no longer turns Two-Page Spread off. Its check mark
  >   now shows the choice for the view the tab is in, single pages or two-page (#167).
  > - A background tab in the new two-column layout keeps up to 10 rendered pages in memory instead of
  >   5, within the same 1 GiB limit (#167).

- [ ] **Step 2: README.** The Continuous scroll bullet's last sentence becomes: "With two-page spread
  on, the same menu item scrolls the pages in two columns, remembered separately and off by default
  (Unreleased)." The Two-page spread bullet and the shortcut table keep their text.
- [ ] **Step 3: SMOKE-CHECKLIST.** Add: two-page on, Continuous Scroll on → two columns, cover alone
  on the left; drag a selection from a left page to the next row's right page and copy; Two-Page off
  and on keeps the page; relaunch → Two-Page off, and turning it on goes straight to two columns. Fix
  the Ctrl+Shift+D line (`:24`): it holds while Continuous Scroll is off for two-page view.
- [ ] **Step 4: The #55 spec** (`docs/superpowers/specs/2026-10-22-continuous-scroll-design.md`): one
  "Amended by #167" line each at U3 and §7.3, pointing at this spec's §4.1 and §8.
- [ ] **Step 5: Commit** `docs: two-column continuous scroll (#167)`.

## Task 7: Verify, measure, ask, and open the PR

- [ ] **Step 1: Full test run.** Build all targets, then `ctest` in four concurrent serial shards
  (each its own TEMP; the MruList, ViewPrefs and Clipboard tests in one shard; the `selftest` tests
  in the foreground). The sum must equal `ctest -N`. Then `check-version-sync.ps1 -ExpectDev`.
- [ ] **Step 2: Neutrality.** `git diff origin/main -- tests/unit` edits existing cases only where
  Task 4 names them.
- [ ] **Step 3: The memory driver** (§5.5; local, not committed). Adapt
  `~/.claude/compact-dumps/issue-165-36f011/gate-memory.ps1`: this worktree's paths; the zoom through
  `ux-probe zoom-box-set 800` and `zoom-readout` (the readout is an Edit since #261, so the old
  `Static` walk finds nothing); both preferences set by the driver and restored in its `finally`.
  Window 1600×1200 physical at 200 %; per PgDn step, once idle: private bytes, GPU dedicated and
  shared, CPU time. Arms (b) and (c) then post 40062 and wait for the two-column range, because every
  launch opens with Two-Page off; each command's effect is waited for before the next. Every arm starts
  at pos 6344 (one row is 792 × 8 + 8 = 6344 DIP), presses PgDn unrecorded until pos ≥ 12688, then
  records every step up to and including the first with pos ≥ 31720 (3 rows). The driver asserts 192 dpi. Record the GPU's name and dedicated memory.
  - **(a)** one column, from page 2.
  - **(b)** two columns, `page-box-go 2`: a page wider than the viewport lands with its left edge at
    x = 0, so the right column is off screen and beyond the retain margin.
  - **(c)** two columns, `page-box-go 3`, then `canvas-key 0x25` (Left, `kStripArrowStepDip` = 100 DIP) 4
    times: page 3's left edge is at x = 400 and the spine at 396 of about 770 DIP. The driver asserts
    a client width of 600 to 1000 DIP, or stops.

  Assert `canvas-scroll`'s `max + 1` at 800 %: 3172008 in (a), 1592352 in (b) and (c). Capture the window at the first
  recorded step of each (b) and (c) run, DPI-aware: one column in (b), both in (c). Dry-run one arm first and check that private bytes
  move by at least 100 MiB on the zoom.
- [ ] **Step 4: Run a, b, c, a, b, c**, in the background through the wrapper. Frozen before the first
  run: with a1, a2, b1, b2 = each run's largest per-step private bytes and A = max(a1, a2), **(b) passes**
  when max(b1, b2) ≤ A + max(0.05 × A, |a1 − a2|), and the
  same holds for GPU process memory (dedicated + shared). On a miss, stop and report; no rerun and no
  change to the driver. (c) has no pass mark.
- [ ] **Step 5: Record** the readings in spec §5.5 as a table, and commit
  `docs(spec): two-column strip memory measurement (#167)`.
- [ ] **Step 6: PR-merge gate (Full), then push and open**
  "Continuous scroll in two-page view (#167, PR 4/4)". The body may say `Closes #167`; it states the
  §5.5 table and that the merge waits for the user's ruling on (c). No version change.
- [ ] **Step 7: Ask the user**, in Traditional Chinese, with the table: accept (c) as §6 describes, or
  not. **Do not merge before the answer.** If it is not accepted, §9's row-pair P1 is the candidate,
  with its own plan.
- [ ] **Step 8: File the RTL issue** (§9), after the user agrees to its text: no layout reads the
  document's `/Direction`, so right-to-left books pair and order their pages left to right in both the
  paged spread and the two-column strip.
