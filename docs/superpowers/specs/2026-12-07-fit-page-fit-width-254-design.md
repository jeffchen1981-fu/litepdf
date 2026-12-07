# View > Fit Page and Fit Width (#254) — design

Status: designed in chat 2026-12-07 against `5df7a00` (origin/main). One Fable design read
(read-only, 4-field contract) checked every claim in §1 and §3 against the code and the registry;
the controller re-verified its anchors that this spec relies on (the mnemonic collision, the
Ctrl+Shift+0 hot key, README line 72). Scope approved by the user in chat.
Spec gate (routine Full tier): round 1 (Opus) fixed in place — `apply_viewport` is defensive, not
load-bearing, and its mutation is dropped (§3.2, §5.4); the rows get their own launch (§5.2); `cw`
and `ch` are re-read after every layout change and resize; row 43 narrows to a margin and no longer
claims to catch a dropped pair (the unit test does); row 45 polls instead of sleeping; Spread and
Rotate kicks also refit the strip (§3.4).
Codex lens (terra, gpt-6.1-terra, luna, one commit `7a763ea`) fixed in place — the helper's local
`ZoomMode` alias, header declaration and `assert` (§3.2); the strip fit wording (§3.4); row 45
waits out any pending save timer; rows 41 and 44 get preconditions; every read after a posted
command polls (§5.2). Declined: luna's "rows 40-44 read without waiting" — the spec already
required `Wait-UxProbeState`; the wording is now explicit.
Issue: #254. Related: #54 (full screen detaches the menu), #53 (rotation), #55 (continuous strip),
#48 (a grayed item eats its accelerator, `reference_litepdf_esc_accelerator_ownership`),
v1.3.0 zoom spec (`project_zoom_pagenav_spec_shipped`).

## 1. Problem

A reader cannot ask for "the whole page in the window". The View menu has Zoom In, Zoom Out and
Reset Zoom (`resources/litepdf.rc.in:81-83`). Reset Zoom (Ctrl+0) returns to Fit Width and is the
only control that selects a fit mode (`src/ui/MainWindow.cpp:2191-2207`). Zoom In, Zoom Out and
Ctrl+wheel change the mode too, but only to Custom (`src/core/DocumentView.cpp:461-475`).
`DocumentView::set_zoom_mode_fit_page()` (`DocumentView.cpp:451`) has one production caller,
session restore (`MainWindow.cpp:1347`), reached when `session.json` says `fit_page`. There is no
context menu (`TrackPopupMenu` has no hits in `src/`).

Full screen (#54) makes this sharper. Entry calls `SetMenu(hwnd_, nullptr)` (`MainWindow.cpp:751`),
so a command with no accelerator cannot be reached there. Fit Width on a 16:9 monitor shows about a
third of a portrait page.

## 2. Goal and non-goals

Goal: View > Fit Page and View > Fit Width, each a menu item with a check mark on the active mode,
and Fit Page on a key that also works in full screen.

Non-goals:

- **A toggle key.** Ctrl+\ selects Fit Page; it does not flip between the two modes. A toggle on a
  checked item would make the key and the check mark disagree, and Ctrl+0 already selects Fit Width.
- **Changing Ctrl+0.** It stays Fit Width. Acrobat and SumatraPDF bind Ctrl+0 to Fit Page; this is a
  deliberate divergence, because Ctrl+0 = Fit Width is shipped behaviour since v1.3.0 and documented
  in README.
- **Actual Size (100%).** Not asked for. Zoom In / Out reach 100% through the preset ladder.
- **A strip refit while scrolling.** See §3.4.
- **A session schema change.** `SessionZoom` already has `fit_width` and `fit_page`; capture
  (`MainWindow.cpp:1166-1174`) and restore (`:1339-1347`) already handle both.

## 3. Design

### 3.1 Decisions

| # | Decision | Why |
|---|---|---|
| D1 | Rename "&Reset Zoom\tCtrl+0" to **"Fit Wi&dth\tCtrl+0"**, same command id 40012. Rename the macro `IDM_ZOOM_RESET` to `IDM_ZOOM_FIT_WIDTH`. | Reset Zoom already selects Fit Width. A separate Fit Width item would give two items for one action. Scripts and tests address commands by number (40012), not by macro or menu text; "Reset Zoom" has no hits in `scripts/`, `tests/`, `installer/` or `.github/`. |
| D2 | Mnemonic **D** in "Fit Wi&dth", not W. | "Rotate Counterclock&wise" already owns W, and mnemonics ignore case. Two W items would make Alt+V, W highlight instead of run. D is unused in the View popup. |
| D3 | Add **"Fit &Page\tCtrl+\\"**, `IDM_ZOOM_FIT_PAGE` = **40070**. | 40070 is the last free id of the Phase 8.x reservation (`resources/MainMenu.rc.h:85`). P is unused in the View popup. |
| D4 | Menu order: Zoom In, Zoom Out, Fit Width, Fit Page, between the existing separators. | The zoom group stays one group. |
| D5 | Accelerator **Ctrl+\\**: `{ FCONTROL \| FVIRTKEY, VK_OEM_5, IDM_ZOOM_FIT_PAGE }`. | Free in the app (no `VK_OEM_5` / `0xDC` in `src/`). Not an IMM hot key on this machine: none of the 11 entries under `HKCU\Control Panel\Input Method\Hot Keys` has virtual key `DC`. It is the key Chrome's and Edge's PDF viewers use for fit-to-page (convention, not checked here). `VK_OEM_5` is a different physical key on some non-US layouts (German `^`), the same limitation Ctrl+= already has. |
| D6 | Rejected keys. **Ctrl+Shift+0**: `Hot Keys\00000104` on this machine is Ctrl+Shift+'0' (modifiers `06C00000`, virtual key `30`), a direct switch-to-IME hot key. **Ctrl+1 / Ctrl+2** (Acrobat, SumatraPDF): Ctrl+1..9 are tab jumps (`MainWindow.cpp:2978-2986`). **No key**: unreachable in full screen. | Facts read with `reg query` and from the accelerator table. |
| D7 | Check marks: Fit Width is checked when the active tab's mode is FitWidth, Fit Page when it is FitPage. Custom, no tab, or a failed tab checks neither. | One expression per item, `v && v->zoom_mode() == ...`, in the View popup's `WM_INITMENUPOPUP` arm (`MainWindow.cpp:1850-1893`). |
| D8 | Both items are **never grayed**. | A grayed item swallows its own accelerator (#48 comment at `MainWindow.cpp:1867-1871`). The handler's null guard already makes the command a no-op with no document. Graying them later must use the handler's exact predicate. |
| D9 | One helper, `MainWindow::apply_fit_mode(ZoomMode)`, serves both commands (§3.2). It refits through `canvas_->apply_viewport()`, not a hand-built full-client `set_viewport`. | `apply_viewport` is the canvas's single fit entry: it uses the half-slot width and the pair page in spread, and the full client otherwise (`PdfCanvas.cpp:318-352`). Today's Reset handler fits the full client width without the pair, and only the dual branch's later refit corrects it (§4, H1). |

### 3.2 The command handler

```cpp
// MainWindow.cpp, WM_COMMAND
case IDM_ZOOM_FIT_WIDTH:
    apply_fit_mode(litepdf::core::DocumentView::ZoomMode::FitWidth);
    return 0;
case IDM_ZOOM_FIT_PAGE:
    apply_fit_mode(litepdf::core::DocumentView::ZoomMode::FitPage);
    return 0;

void MainWindow::apply_fit_mode(litepdf::core::DocumentView::ZoomMode mode) {
    using ZoomMode = litepdf::core::DocumentView::ZoomMode;
    assert(mode != ZoomMode::Custom);   // <cassert>; Custom is not a fit mode
    auto* view = active_view();
    if (!view || !canvas_) return;
    if (mode == ZoomMode::FitPage) view->set_zoom_mode_fit_page();
    else                           view->set_zoom_mode_fit_width();
    canvas_->apply_viewport();
    kick_render(view->current_page(), litepdf::ui::KickReason::Zoom);
    schedule_session_save();
}
```

- `apply_fit_mode` is declared private in `src/ui/MainWindow.hpp`, beside `kick_render`
  (`MainWindow.hpp:66-72`). The header includes `core/DocumentView.hpp` (MuPDF-free) in place of
  its forward declaration of `DocumentView` (`:28`): a nested enum cannot be named through a forward
  declaration (plan gate, Opus). `MainWindow.cpp` has no `ZoomMode` alias at file scope (the existing
  code spells `litepdf::core::DocumentView::ZoomMode` in full, `:1167-1170`), hence the local one.
- It is called only with FitWidth or FitPage; the `assert` documents that in debug builds. Release
  builds take the `else` arm for Custom, which no caller passes.
- The explicit `apply_viewport()` is **defensive, not load-bearing**. `set_zoom_mode_fit_page()` and
  `set_zoom_mode_fit_width()` already refit from the stored viewport (`DocumentView.cpp:446-454`),
  and the stored viewport is current in every layout: the main window's `WM_SIZE` kicks a Layout
  refit (`MainWindow.cpp:1649-1655`, `:360`), and Layout, Spread, TabSwitch, Restore and Rotate kicks
  refit too. In the strip the Zoom kick itself does not refit (`strip_kick_actions(KickReason::Zoom)`
  has `refit = false`, `src/ui/detail/EffectiveLayout.hpp:128-131`); in the paged layouts it is
  redundant with `kick_render`'s own `apply_viewport` (`MainWindow.cpp:401`, `:420`). It stays
  because `apply_viewport` is the canvas's one fit entry (D9) and costs one `GetClientRect`, so a
  future path that leaves the stored viewport stale still gets a correct fit. No smoke row can guard
  it: none can set up a stale stored viewport (§5.4).
- A command repeated while its mode is already active still refits and re-kicks, as Ctrl+0 does
  today. It is not short-circuited: the refit is what recovers a view whose stored viewport is stale.
- The comment at `MainWindow.cpp:2193-2196` ("The View menu ships no Fit Width / Fit Page items, so
  this is the only mode control the user has") is removed with the old handler.

### 3.3 Resources and documentation

- `resources/MainMenu.rc.h`: rename `IDM_ZOOM_RESET` to `IDM_ZOOM_FIT_WIDTH` (40012); add
  `#define IDM_ZOOM_FIT_PAGE 40070   // Ctrl+\ (#254)`; reword the "Next free ID: 40070" lines and
  the `#52` block's "(now 40070)" note, since the Phase 8.x reservation is used up.
- `resources/litepdf.rc.in`: the two items in D1, D3, D4. The `\\` in an `.rc` string is one
  backslash.
- `MainWindow.cpp` accelerator table: the D5 entry next to `IDM_ZOOM_FIT_WIDTH`'s, and the table's
  header comment updated.
- `README.md`: line 44's Zoom bullet names Fit Width and Fit Page; the keyboard table's line 72
  becomes `Ctrl+0 | Fit width` and gains `Ctrl+\ | Fit page`.
- `CHANGELOG.md`, `[Unreleased]` → `### Added`: one line: View > Fit Page (Ctrl+\) and Fit Width
  (Ctrl+0, formerly Reset Zoom), with a check mark on the active mode (#254). No `VERSION` bump.

### 3.4 Behaviour in each layout (no new logic)

- **Single page:** the page fits the canvas in both directions, `min(w / page_w, h / page_h)`
  (`src/core/detail/ZoomMath.hpp:34-42`).
- **Two-page spread:** `apply_viewport` passes the half slot `(client_w - 8 DIP) / 2` and the right
  page as `pair_page`; `set_viewport` fits `max(w)` x `max(h)` of the pair
  (`DocumentView.cpp:437-443`). Both pages show whole. A pair with no right page fits the left page
  alone in its slot.
- **Continuous strip:** the whole strip has one zoom, fitted to the page that is current at the fit
  event, so that page fits the viewport whole: its height fills it in a window wider than the page's
  aspect, its width in a narrower one (`min(fit_w, fit_h)`). Scrolling onto a page of another size does not
  refit: only Layout, TabSwitch, Restore, Spread and Rotate kicks refit the strip
  (`EffectiveLayout.hpp:120-170`), and no scroll path calls `apply_viewport`. A document with mixed page sizes can therefore show a
  page that does not fit until the next resize, tab switch or Fit Page. This is existing behaviour
  (#55, spec §4.3), recorded here, not changed.
- **Rotation (#53):** the fit uses the turned size (`DocumentView.cpp:437-439`).
- **Zero-page document:** `set_viewport` sets the zoom to 1.0 and returns (`DocumentView.cpp:418`);
  the readout shows nothing. Same as Ctrl+0 today.
- **Full screen:** the menu is detached, so no `WM_INITMENUPOPUP` refreshes the check marks; nothing
  shows them either. After exit, `SetMenu(hwnd_, menu_)` (`MainWindow.cpp:785`) reattaches the menu
  and the next popup re-runs the View arm. The accelerator reaches `WM_COMMAND` with no menu
  attached, as F11 and Esc already do in full screen.

## 4. Hazards checked (from the Fable read, anchors re-verified)

- **H1, spread intermediate.** `set_zoom_mode_fit_page()` refits from the stored viewport without the
  pair before `apply_viewport` refits with it. Nothing reads the wrong value in between: only
  `apply_viewport` follows in the helper, the readout refreshes inside `kick_render` after its own
  `apply_viewport` (`MainWindow.cpp:403`, `:423`, and `:362` for the strip), the session save runs on a
  1500 ms timer, and painting happens after the handler returns. D9 removes the larger intermediate
  today's Reset handler has (full client width, no pair).
- **H2, mnemonic collision.** Closed by D2.
- **H3, grayed accelerator.** Closed by D8.
- **H4, stale check marks in full screen.** Not visible (§3.4, full screen).

## 5. Testing

`MainWindow` is not in the unit-test binary, so smoke rows prove the commands, the binding and the
check marks. The fit arithmetic is already unit-tested in `tests/unit/test_document_view.cpp`
(FitPage at `:121`, `:252`, `:291`, `:320`, `:342`, `:403`, `:908`) and needs no new unit test.
Local runs are wrapped per `reference_litepdf_smoke_script_rules`.

### 5.1 Probe — `scripts/ux-probe.ps1 zoom-readout`

New action, one line of JSON: `{ "present": bool, "text": string }`, the window text of the status
bar's zoom STATIC, found as the child of the `msctls_statusbar32` window with control id 3
(`kIdZoom`, `src/ui/StatusBar.cpp:118`), read with `WM_GETTEXT` (the system marshals it across
processes; no pointer is passed to the target). A missing window or control reports
`present = false`, exit 0, as `page-box` does. It reads the value the readout was set to, not
pixels: it proves the zoom, not the painting.

### 5.2 GUI smoke — `scripts/smoke-test.ps1`, rows 39-45

The rows get **their own launch**, `Start-StripLaunch -Fixture $largeFixture -Step "fit modes"`
(`large.pdf`, 500 US Letter pages, 612 x 792 pt), closed with `Stop-LitePDF` after row 45, placed
after the last existing `large.pdf` strip launch so `Get-StripExpectedHeight` is defined. No
existing launch ends in the state row 39 needs (one tab, strip, FitWidth): the row-1 launch closes
its tab, "strip transitions" ends at a Custom zoom, and "continuous menu item" ends with no
document. The plan pins the exact line.

**Every read after a posted command is a poll.** `send-cmd` only posts `WM_COMMAND`
(`ux-probe.ps1:615-630`), so each `menu-state`, `canvas-scroll` and `zoom-readout` in the table runs
through `Wait-UxProbeState` with that row's oracle as its predicate (100 ms step, 5 s deadline); a
timeout fails the row with the last reading. Row 45 polls `session.json` the same way.

`cw` and `ch` are the canvas client size in DIPs from `canvas-scroll` (`client_w * 96 / dpi`),
**re-read after every layout change and every resize**, never carried across one: the strip canvas
has `WS_VSCROLL` and the paged one does not, so the strip's `client_w` is a scroll bar narrower.

**Precondition for rows 40-44:** the window must be height-bound for a Letter page with a margin,
`cw/612 - ch/792 >= 0.03`, in both the strip and the paged layout, or Fit Page and Fit Width read
within the ± 1 point tolerance of each other and the rows prove nothing. CI's 1024 x 768 window is
(about 1.6 against 0.8). If a local window is not, row 39 `resize`s it shorter first (a negative
height delta: a shrink, since CI can only shrink the window, `project_litepdf_full_screen_54`).
Two more conditions, checked where the row runs (a failed check throws as a precondition, not a
pass):

- **Row 41:** `cw/612 < 8.0`, so Fit Width sits below the top preset and Zoom In moves to Custom
  (`next_preset` returns its input at the top rung, `ZoomMath.hpp:45-50`, and `zoom_in` then
  reports no change). CI is about 1.6.
- **Row 44:** `|min(cw/792, ch/612) - min(cw/612, ch/792)| >= 0.03` on the paged reading, so the
  turned and unturned Fit Page values are more than the tolerance apart. A near-square canvas
  fails it (600 x 600 DIP gives about 0.758 both ways); CI's paged canvas gives about 1.1 against
  0.8.

| Row | Steps | Oracle |
|---|---|---|
| 39 | After open (strip, default FitWidth). `menu-state 40012 40070`. | 40012 found, checked, not grayed; 40070 found, not checked, not grayed. Fails if the item is missing or the check pass is not wired. |
| 40 | Real Ctrl+\\ (`send-chord 0x11 0xDC`); on exit 2, `[SKIP]` and `send-cmd 40070`. Then `menu-state 40012 40070`. | Strip range `max + 1` = `Get-StripExpectedHeight(min(cw/612, ch/792))` ± 2, which by the precondition differs from the FitWidth range `Get-StripExpectedHeight(cw/612)`. 40070 checked, 40012 not. Fails if the command is not wired or does not set FitPage (the range stays at FitWidth), or the accelerator is missing (with real input). |
| 41 | `send-cmd 40010` (Zoom In). `menu-state`. Then `send-cmd 40012`. `menu-state`. | After Zoom In: neither checked (Custom). After 40012: strip range back to the FitWidth value `Get-StripExpectedHeight(cw/612)` ± 2; 40012 checked, 40070 not. |
| 42 | `send-cmd 40066` (Continuous Scroll off, paged single); wait for the scroll bar to go; re-read `cw`, `ch`. `send-cmd 40070`. `zoom-readout`. Then `send-cmd 40012`; `zoom-readout`; `send-cmd 40070` again. | `text` = `round(100 * min(cw/612, ch/792))` + `%`, ± 1 point, with the paged `cw`. Control: after 40012 it reads `round(100 * cw/612)%`, a different value by the precondition. |
| 43 | Paged; `send-cmd 40062` (Two-Page Spread on); `window-state` (`P`); `resize` the window narrower, re-reading `cw` and `ch` after each step, until `ch/792 - ((cw - 8)/2)/612 >= 0.03`; `send-cmd 40070`; `zoom-readout`. | `text` = `round(100 * ((cw - 8)/2)/612)%` ± 1 (slot-bound by the margin). Fails if the spread fit uses the full client width (it would read the height-bound `round(100 * ch/792)%`, at least 3 points higher). Then `send-cmd 40062` (spread off) and `place` `P.normal`. Whether the fit includes the pair page is not observable on `large.pdf` (every page is the same size); `test_document_view.cpp:243` covers `DocumentView`'s side with Fit Page. That `PdfCanvas::apply_viewport` passes the right page (`PdfCanvas.cpp:351`) is covered by no row: a pre-existing gap this change does not touch, recorded in §6. |
| 44 | Paged single, Fit Page; re-read `cw`, `ch`; check the row-44 precondition; `send-cmd 40067` (Rotate Clockwise); `zoom-readout`; `send-cmd 40068` back. | Turned: `round(100 * min(cw/792, ch/612))%` ± 1. Control: the unturned Fit Page value `round(100 * min(cw/612, ch/792))%`, more than the tolerance away by the precondition, so a rotation that does not refit fails. |
| 45 | Poll `session.json` (100 ms step, 5 s deadline, as row 30 polls its stamp) until the active tab's `zoom_mode` is `fit_page`. Then poll its last-write stamp until it has not changed for 2 s. `send-cmd 40012`; poll until `zoom_mode` is `fit_width`. Then `send-cmd 40066` (Continuous Scroll back on). | Both polls end in time. The quiet 2 s outlast the 1500 ms debounce, so no save timer is pending when 40012 posts: the save is captured when the timer fires, not when it is armed, and firing kills it (`MainWindow.cpp:1182-1184`, `:2519-2521`), and rows 42-44's resizes and commands may have armed one. Fails if the helper drops `schedule_session_save`: nothing then saves after 40012, so the last poll times out on `fit_page`. |

`send-chord` refuses (exit 2) when LitePDF is not in front, as in rows 28, 29 and 31. A skipped row
40 proves nothing about the binding: §5.5 requires one run where it prints `[OK]`.

### 5.3 Manual — PR checklist

- With the Microsoft Bopomofo IME active in LitePDF, press Ctrl+\\: the view fits the page.
  Repeat with the IME in English mode. (Whether a TSF preserved key claims Ctrl+\\ is registered at
  run time and cannot be read from the registry.)
- F11, then Ctrl+\\: the page fits the monitor. F11 again: the View menu shows Fit Page checked.
- Alt, V, D runs Fit Width; Alt, V, W still runs Rotate Counterclockwise in one keystroke.

### 5.4 Mutation

- Not a mutation: the helper's `apply_viewport` call removed. The mode setters refit from a stored
  viewport that is current in every reachable state, so no row fails, by design (§3.2).
- `apply_fit_mode` ignores `mode` and always sets FitWidth → row 40 fails.
- The Fit Page check uses `FitWidth` (copy-paste) → rows 39 and 40 fail.
- Custom checks Fit Width (`zoom_mode() != FitPage`) → row 41 fails.
- The accelerator entry removed → row 40 fails with real input (with `[SKIP]` it falls back and
  passes, hence §5.5's rule).
- `schedule_session_save()` removed from the helper → row 45 fails.
- Spread fit computed from the full client width (`PdfCanvas::apply_viewport`'s dual branch passes
  `cw_px` instead of `slot_px`) → row 43 fails, unless an earlier spread row of the smoke fails
  first: the mutant is in code those rows share, and the script stops at its first failure. Either
  first failure catches it; the plan records which.

### 5.5 Full run

`ctest --test-dir build -C Release` serial, then the smoke script wrapped, then the `crashes\` count
unchanged. Before merge, one run (CI's `build-windows` log, or a local run with LitePDF in front)
shows row 40 as `[OK]`, not `[SKIP]`.

## 6. Out of scope, follow-ups

- **Strip refit on scrolling into a page of another size** (§3.4). File only if a reader reports it;
  it would re-lay out the strip under the reader mid-scroll, which the #55 spec rejected.
- **Actual Size (100%).** No request yet.
- **The spread's pair argument at the canvas call site** (`PdfCanvas.cpp:351`) has no test that
  fails when it is dropped; `DocumentView`'s side is unit-tested (`test_document_view.cpp:243`).
  Pre-existing; the canvas test rig (PR #200) could cover it on `spread-unequal.pdf`. Not filed by
  this spec.
