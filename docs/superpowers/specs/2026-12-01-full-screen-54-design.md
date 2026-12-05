# Full screen (#54) — design

Status: designed in chat 2026-12-01; scope chosen by the user after one Fable design read against
`228e988` (origin/main). Every Fable anchor was re-read by the controller before this spec.
Spec gate (Full tier, routine): round 1 (Opus) fixed in place — real input only in row 29 with a
command fallback, row 32's oracle, `WM_MOVE` in the guard (D10, row 37), the two-outline fixture,
the missing probe actions (§5.2), plus D10a (exit across DPI), the iconic skip and un-maximize on entry.
Codex lens (terra, gpt-6.1-terra, luna, one commit `13470d0`) fixed in place — target monitor taken
before un-maximize (§3.3 step 2a), the re-fit message and its no-flag semantics (D10), iconic entry
ignored (row 38), every oracle waits, real ESC in row 31, `place` and client-coordinate
`splitter-drag` (§5.2), row 37's baseline, the copied second fixture, and the `[OK]` merge rule
(§5.6). Declined: `HWND_TOPMOST` for entry (§3.3).
Issue: #54. Related decisions: #59 (window-level UI state is not persisted,
`project_litepdf_status_bar_57_59`), #47 (ESC ownership, `reference_litepdf_esc_accelerator_ownership`),
Phase 12 (crash-safe session, restore whitelist).

## 1. Problem

LitePDF has no way to give the whole monitor to the document. The main window is always
`WS_OVERLAPPEDWINDOW` (`src/ui/MainWindow.cpp:2764-2768`) with a menu bar, a tab strip and a status
bar, and nothing in `src/` strips them (`rg -i "F11|full.?screen|presentation" src` has no hits).

## 2. Goal and non-goals

Goal: **F11** (and View > Full Screen) switches the main window to a borderless window that covers
its whole monitor, with no title bar, menu bar, tab strip or status bar. **F11** or **ESC** switches
back to exactly the window the reader had before (position, size, maximized or not, status bar
shown or not).

Non-goals (decided with the user):

- **Presentation mode.** No forced fit, no forced single page, no saved/restored view state. Page-at-a-time
  navigation already exists (PgDn/PgUp in paged single layout, `src/ui/PdfCanvas.cpp:2242`). The
  missing piece is a Fit Page command (§6), not a mode.
- **Hiding the side panes.** Outline (F5), thumbnails (F4) and the results panel (F6) stay as the
  reader left them, and their keys keep working in full screen. Their visibility is per-tab state that
  `on_tab_switch` snapshots from the live windows (`MainWindow.cpp:808`, `:817-818`) and re-shows
  (`:877-879`, `:892-916`); hiding them on entry would corrupt that state on the first Ctrl+Tab.
- **Persistence.** Full screen is never restored at launch and is not a session field. The session
  parser rejects unknown keys (`src/core/SessionState.cpp:220`, `:276`), so a field would need a
  schema bump that older builds refuse wholesale, and #59 already ruled that window-level UI state
  other than placement is not persisted. The restore whitelist (`MainWindow.cpp:1155`) is unchanged.
- **A mouse way out.** Exit is F11 or ESC, as in browsers. No hover strip, no context menu.
- **Work-area mode.** The window covers the monitor rect (`rcMonitor`), taskbar included, never the
  work area.

## 3. Design

### 3.1 Decisions

| # | Decision | Why |
|---|---|---|
| D1 | One window-level flag, `full_screen_`, plus the `WINDOWPLACEMENT` saved on entry. Not per tab. | Full screen is a property of the frame, like the status bar (#59). |
| D2 | Enter: save placement → **un-maximize if maximized** → `SetMenu(nullptr)` → clear `WS_OVERLAPPEDWINDOW` bits → `SetWindowPos` to the monitor rect with `SWP_FRAMECHANGED`. Exit: restore the style → `SetMenu(menu_)` → `SetWindowPlacement(saved)` → `SetWindowPos(SWP_FRAMECHANGED \| SWP_NOMOVE \| SWP_NOSIZE \| SWP_NOZORDER \| SWP_NOOWNERZORDER)`. | The standard borderless-full-screen sequence; `SetWindowPlacement` restores the maximized state as well as the normal rect. Un-maximizing first means the full-screen window never carries `WS_MAXIMIZE`, so the system's special handling of maximized windows (taskbar, Win+Down, `showCmd` pinned at 3) never meets a borderless one. (Spec gate: Opus raised the taskbar question; un-maximizing first is the controller's recollection of Chromium's `FullscreenHandler`, not verified here. The row 32 oracle tests the outcome either way.) |
| D3 | `capture_session()` writes the **saved** placement while `full_screen_` is set. | While full screen, `GetWindowPlacement().rcNormalPosition` is the monitor rect (Fable probe: `normal=200,150,840,630` before, `0,0,1920,1080` after). Without D3 a crash restore brings back a framed, monitor-sized window and loses the reader's rect (§4, H1). |
| D4 | The tab strip height is a single helper, `tab_strip_height(dpi)`, returning 0 in full screen, used by both `on_layout()` (`:512`) and `clamp_results_panel_height()` (`:641-643`). | `on_layout` re-shows the strip on every pass (`tabs_->set_visible(tab_h > 0)`, `:515`), and `TabManager::strip_height` is never 0 while the HWND exists (`TabManager.cpp:458-462`). Two copies of the term would drift (H3). |
| D5 | The status bar is hidden with `set_status_bar_visible(false)` on entry; its previous visibility is saved and re-applied on exit. | `StatusBar::height_px()` is already 0 when hidden (`StatusBar.cpp:650-651`), so `on_layout`, the results clamp and the splitter-drag clamp (`:1368`) all follow without new terms, and `StatusBar::set_visible` already moves a focused page box's focus away. The only two user routes that could show the bar during full screen are View > Status Bar (unreachable: the menu is detached and it has no accelerator) and Ctrl+G (D6). A posted `WM_COMMAND 40064` is a third, test-only route; no smoke row posts it while in full screen. |
| D6 | **Ctrl+G in full screen exits full screen first**, then runs as today (shows the bar if hidden, focuses the page box). | The page box lives in the status bar. Showing the bar inside full screen breaks D5's save/restore; focusing an invisible box would let `page_box_has_focus()` claim the next ESC (H4). Leaving full screen is the one outcome that is visible and consistent. |
| D7 | Key: **F11**, bare (`{ FVIRTKEY, VK_F11, IDM_VIEW_FULL_SCREEN }`), id `40069` (the first id of the 40069-40070 reservation, `resources/MainMenu.rc.h:82`). Menu item `&Full Screen\tF11` in View, after Status Bar. | F11 is the convention and unbound (`MainWindow.cpp:2777-2822`). |
| D8 | ESC exits full screen as the **last** branch of the `IDM_FIND_CLOSE` arm (`MainWindow.cpp:2080-2123`): page box, then results panel, then find bar, then full screen. | ESC reaches only that arm (bare accelerator). Last place means ESC closes the find bar or the results panel first, as it does today. |
| D9 | The View > Full Screen item carries **no checkmark** and is never grayed. | The menu is detached whenever the flag is set, so a checkmark could only ever be read unchecked. Never grayed, because a grayed item eats its own accelerator (`reference_litepdf_esc_accelerator_ownership`). |
| D10 | **Geometry guard.** In full screen, after any `WM_SIZE` (not `SIZE_MINIMIZED`), `WM_MOVE`, `WM_DPICHANGED` or `WM_DISPLAYCHANGE`, a re-fit is posted: `PostMessageW(hwnd_, WM_USER_FULL_SCREEN_REFIT, 0, 0)`, a new private message `WM_USER + 19` next to the others at `MainWindow.cpp:59-80` (the highest offset in use in `src/` is `WM_USER + 18`). There is **no pending flag and no coalescing**: every trigger posts, and every posted message runs the same idempotent check in `refit_full_screen()` — return unless `full_screen_`; return if `IsIconic(hwnd_)`; otherwise, if `full_screen_needs_refit(window rect, rcMonitor of MonitorFromWindow(MONITOR_DEFAULTTONEAREST), false)`, `SetWindowPos` to that `rcMonitor`. A message left in the queue across an exit or a re-entry therefore reads the state at the time it runs. `WM_DPICHANGED` in full screen skips the suggested-rect `SetWindowPos` (`:1551-1555`) and relies on the re-fit; everything else in that arm runs unchanged. | A suggested DPI rect, a resolution change, or Win+Shift+Arrow (move to another monitor) all leave a borderless window that no longer matches a monitor (H6). `WM_MOVE` is required: a move between two monitors at the same scale changes neither size nor DPI, so it sends no `WM_SIZE` and no `WM_DPICHANGED`. Iconic is skipped because `WM_DISPLAYCHANGE` reaches minimized windows, whose rect (-32000, …) never matches. Posting avoids re-entering `WM_SIZE`. |
| D10a | **Exit across a DPI boundary.** `exit_full_screen()` sets `placing_` around its `SetWindowPlacement`; `WM_DPICHANGED` with `placing_` set skips the suggested-rect `SetWindowPos`, like full screen does. | After a monitor move, the exit's `SetWindowPlacement` lands on a monitor at another scale and Windows sends `WM_DPICHANGED` with a DPI-scaled suggested rect. Applying it would move the reader's saved rect. |
| D11 | Closing the last tab, opening a file from a second instance (`on_copydata`, `:2701-2722`), Ctrl+O, Ctrl+P and the restore prompt all leave full screen alone. | Each works on a borderless window; the canvas shows the new document. `on_copydata`'s `SW_RESTORE` only runs when iconic and restores to the monitor rect, which the guard accepts. |
| D12 | `WM_DESTROY` while `full_screen_` is set destroys the detached menu. | A menu not attached to a window is not freed with it. |

### 3.2 `MainWindow` state

```cpp
// MainWindow.hpp, private
HMENU           menu_ = nullptr;          // owned by the window when attached
bool            full_screen_ = false;
WINDOWPLACEMENT pre_full_screen_{};       // valid only while full_screen_
bool            status_bar_before_full_screen_ = false;
bool            placing_ = false;         // D10a, set only around exit's SetWindowPlacement

void enter_full_screen();
void exit_full_screen();
void toggle_full_screen();
void refit_full_screen();                 // D10, runs from the posted message
int  tab_strip_height(UINT dpi) const;    // D4
```

`run()` keeps the `LoadMenuW` result in `menu_` (today it is the local `menu`, `:2758`).

### 3.3 Enter / exit

`enter_full_screen()`:

1. Return if `full_screen_`, or if `IsIconic(hwnd_)` (a posted command can arrive while minimized;
   entering there would set the flag on a window D10 never re-fits — the command is ignored).
2. `pre_full_screen_ = {}; pre_full_screen_.length = sizeof(pre_full_screen_);`
   `GetWindowPlacement(hwnd_, &pre_full_screen_)`; on failure, return (stay windowed). (`length` must
   be set first, as at `:1019` and `:1156`.)
2a. `HMONITOR target = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);` — **before** step 3.
   A window maximized on monitor B can have its normal rect on monitor A; `SW_RESTORE` moves it
   back to A, and full screen must open on B, where the reader sees it.
3. If `IsZoomed(hwnd_)`, `ShowWindow(hwnd_, SW_RESTORE)` (D2). This runs before the flag is set, so
   its `WM_SIZE` is an ordinary windowed one; the debounced save it arms fires after step 4 and reads
   the saved placement (D3).
3a. `status_bar_before_full_screen_ = status_bar_ && status_bar_->visible();`
4. `full_screen_ = true;` (before any call that lays out, so every `on_layout` pass sees it).
5. `set_status_bar_visible(false)`.
6. `SetMenu(hwnd_, nullptr)`.
7. Clear `WS_OVERLAPPEDWINDOW` from `GWL_STYLE` (keep `WS_CLIPCHILDREN` and `WS_VISIBLE`;
   `WS_MAXIMIZE` is not set, step 3).
8. `GetMonitorInfoW(target)` (step 2a) →
   `SetWindowPos(hwnd_, HWND_TOP, rcMonitor…, SWP_NOOWNERZORDER | SWP_FRAMECHANGED)`.
9. `on_layout()` and one `kick_render(..., KickReason::Layout)` for the active view.

`exit_full_screen()` reverses it: clear the flag first, restore the style bits, `SetMenu(hwnd_, menu_)`,
`placing_ = true; SetWindowPlacement(hwnd_, &pre_full_screen_); placing_ = false;` (D10a; `length`
is already set from step 2), `SetWindowPos(... SWP_FRAMECHANGED ...)`, then
`set_status_bar_visible(status_bar_before_full_screen_)`, `on_layout()`, one kick, and
`schedule_session_save()`.

Because the flag is set before step 6, the `WM_SIZE` from `SetMenu(nullptr)` arrives in full screen
with the window not yet monitor-sized and posts a D10 re-fit. That is harmless: `refit_full_screen()`
re-reads the live state (D10): after step 8 the window already matches, so it does nothing, and after
an exit `full_screen_` is false, so it does nothing.

Step 8 uses `HWND_TOP`, not `HWND_TOPMOST`. A topmost window would stay above other programs after
Alt+Tab. Whether the taskbar hides is the shell's decision for a foreground window that covers its
monitor; it is checked by hand (§5.4), not asserted from a rect (spec gate: terra and 6.1 both noted
that `window == monitor` says nothing about z-order).

Exit placement: `SetWindowPlacement` itself moves a rect that would be completely off-screen (for
example, its monitor was disconnected while in full screen). That adjusted rect is accepted as is.

The `WM_SIZE` arm's existing `schedule_session_save()` (`:1537`) may fire during either transition;
D3 makes those saves correct, so no suppression is added.

### 3.4 Commands — `MainWindow` and resources

- `resources/MainMenu.rc.h`: `#define IDM_VIEW_FULL_SCREEN 40069   // F11`; move the "Next free ID"
  comment to 40070.
- `resources/litepdf.rc.in`: `MENUITEM "&Full Screen\tF11", IDM_VIEW_FULL_SCREEN` after Status Bar.
- Accelerator table: `{ FVIRTKEY, VK_F11, IDM_VIEW_FULL_SCREEN }`.
- `WM_COMMAND`: `IDM_VIEW_FULL_SCREEN` → `toggle_full_screen()`.
- `IDM_FIND_CLOSE`: after the find-bar branch, `if (full_screen_) { exit_full_screen(); return 0; }`.
- `on_goto_page()`: after the enable guard (`:713`), `if (full_screen_) exit_full_screen();`.

**Menu-gate audit.** With the menu detached, `TranslateAcceleratorW` sends no `WM_INITMENUPOPUP`, so
an accelerator whose only guard is a grayed item would fire unguarded. Fable read every handler that
relies on graying and found each has its own guard (goto `:713`, rotate `:1896`, continuous `:1909`,
print `:1950`, copy `PdfCanvas.cpp:823`, select-all `PdfCanvas.cpp:789`). The implementation
re-checks this list against the final accelerator table; a new unguarded one is a defect of this
change.

## 4. Hazards this design closes (from the Fable read, anchors re-verified)

| # | Hazard | Closed by |
|---|---|---|
| H1 | Session saves in full screen record the monitor rect as the normal rect; a crash restore returns a framed, monitor-sized window. | D3 |
| H2 | Hiding panes on entry: Ctrl+Tab writes `outline_visible=false` into the outgoing tab and re-shows the incoming tab's pane inside full screen. | Non-goal: panes are untouched |
| H3 | A one-shot `tabs_->set_visible(false)` is undone by the next `on_layout`; a flag in `on_layout` only leaves the results clamp subtracting a hidden strip. | D4 |
| H4 | Ctrl+G re-shows the bar inside full screen, or focuses an invisible page box that then claims ESC. | D5, D6 |
| H5 | Focus left in a hidden outline keeps turning arrow keys into page jumps. | Not introduced: full screen hides no pane. The windowed F5 path may already have it (§6). |
| H6 | `WM_DPICHANGED`'s suggested rect, a resolution change, or a monitor move leaves the borderless window mis-sized. | D10 |

## 5. Testing

`MainWindow` is not in the unit-test binary, so the smoke rows are what prove the binding and the
window state. Every local run is wrapped per `reference_litepdf_smoke_script_rules` (session backup,
`running.lock` cleanup, `crashes\` count).

### 5.1 Pure — `src/ui/detail/FullScreenMath.hpp`, new `tests/unit/test_full_screen_math.cpp`

- `bool full_screen_needs_refit(RECT window, RECT monitor, bool iconic)` — false when `iconic`,
  otherwise false only on an exact match. Rows: exact match; off by one on each edge; same size on
  another monitor's origin; a maximized-style rect inset by the frame; the minimized rect
  (-32000, -32000, …) with `iconic` true (false) and false (true).
- `const WINDOWPLACEMENT& session_placement(bool full_screen, const WINDOWPLACEMENT& live, const WINDOWPLACEMENT& saved)`
  (normal rect and show command together) — the D3 choice as a pure function, so the session path is
  unit-tested without a window. Rows: windowed returns live; full screen returns saved (normal and
  maximized saved states).

Test names are ASCII and prefixed `full_screen:` (`reference_litepdf_ctest_ascii_test_names`).

### 5.2 Probe — `scripts/ux-probe.ps1 window-state`

New action, JSON: `has_caption` (`WS_CAPTION` in `GWL_STYLE`), `has_menu` (`GetMenu != 0`),
`window` rect, `monitor` rect (`rcMonitor` of the nearest monitor), `show` and `normal` from
`GetWindowPlacement`, `status_bar_visible`, `tab_strip_visible`, `outline_visible`, `thumbs_visible`,
`canvas` rect, `client` size. `window`, `monitor` and `canvas` are screen coordinates (as in
`find-bar-state`); `normal` is work-area coordinates. All values in physical pixels (the probe is
per-monitor aware). (Plan gate: the plan's Task 2 is the authoritative field list.)

`page-box` gains a `focused` field: `GetGUIThreadInfo(thread).hwndFocus == edit` for litepdf's UI
thread (a cross-process read, no pointer passed to the target).

Five more actions (the four below and `sys-command`, §5.3), none of which exist today (`ux-probe.ps1:812` is the unknown-action default):

- `maximize` — `ShowWindow(main, SW_MAXIMIZE)`.
- `move <dx> <dy>` — `SetWindowPos(main, 0, x+dx, y+dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)`.
  Positive deltas only in the smoke (memory rule 19: a negative first argument binds as a parameter
  name under `powershell -File`).
- `splitter-drag <client_y>` — `client_y` is a y in the **main window's client** coordinates. Find
  the horizontal splitter child, post `WM_LBUTTONDOWN` at its centre, then `WM_MOUSEMOVE` and
  `WM_LBUTTONUP` at `client_y - splitter_top` (splitter-relative, so usually negative, packed as a
  signed 16-bit value in `lParam`), back to back. The splitter maps its own client point to the
  parent's client (`Splitter.cpp:93-100`), so `splitter-drag 0` targets the main client's top. The
  posted UP lands before any capture-synthesised move (memory, #93 recipe).
- `place <x> <y> <w> <h>` — `SetWindowPlacement(main)` with `showCmd = SW_SHOWNORMAL` and
  `rcNormalPosition = {x, y, x+w, y+h}`, the same work-area coordinates as `window-state`'s `normal`.
  Restores a known baseline from a maximized or moved window without negative arguments.

### 5.3 GUI smoke — `scripts/smoke-test.ps1`, rows 29-38

Each row names what would make it fail; each has a control that must move.

**Real input only where a binding is under test: F11 in row 29, ESC in row 31.** Both follow the
smoke's convention for real-input rows (`smoke-test.ps1:1987-1993`): `send-chord` exit 2 (litepdf not
in front) prints `[SKIP]`, and the row then performs the same step by command (`send-cmd 40069`,
`send-cmd 40047`), so later rows always start from the state they expect. A skipped binding row is
not a pass: §5.6 requires one run where both print `[OK]`. Every other step uses commands, per memory
rule 5: `send-cmd 40069` (the F11 command), `40047` (`IDM_FIND_CLOSE`, the command ESC produces),
Ctrl+Tab `40031`, F5 `40013`, F6 `40046`, Ctrl+F `find-open`.

**Every oracle waits.** `send-cmd` posts and returns (`PostMessage` does not wait for the target), so
no row reads state right after a post. Each oracle runs through `Wait-UxProbeState`
(`smoke-test.ps1:476`) with the row's expected predicate and the default timeout; a timeout throws
with the last reading.

**Fixture: `bookmarks.pdf` and a copy of it** (two tabs). It is the only fixture with `/Outlines`, and
`on_tab_switch` hides the outline for an incoming tab with no entries (`MainWindow.cpp:875-882`).
Opening the same path twice yields one tab — single-instance IPC dedups by path
(`smoke-test.ps1:526-529`) — so the row copies it to `bookmarks-copy.pdf` in a fresh temp folder
the script removes at the end, and opens both paths.

| Row | Steps | Oracle |
|---|---|---|
| 29 | Two tabs, status bar on, window normal; `resize 40 30` (positive delta, memory rule 19); read the baseline `window-state` (`B`). Real F11 (`send-chord 0x7A`). | Before: `has_caption`, `has_menu`. After: neither; `window == monitor`; tab strip and status bar hidden; `canvas == window` (screen coordinates: the canvas fills the borderless window). Proves the accelerator (or `[SKIP]`, then entered by command). |
| 30 | From 29, wait 2.5 s (debounce 1.5 s). Read `session.json`. Then exit (`send-cmd 40069`). | `window` x/y/w/h equal `B.normal` (`rcNormalPosition`, the same work-area coordinates the session stores), `show` = 1. Fails without D3 (it would read the monitor rect). After the exit: `has_caption`, `window == B.window`. |
| 31 | Enter (`send-cmd 40069`); `find-open`; ESC; ESC. Each ESC is real (`send-chord 0x1B`), or `send-cmd 40047` on `[SKIP]`. | First: find bar hidden, still full screen (`has_caption` false). Second: `has_caption`, `has_menu`, `normal == B.normal`, `window == B.window`, status bar visible, tab strip visible. With real input, proves ESC reaches the new branch through the accelerator. |
| 32 | `maximize`; read `window-state` (`M`, `show` = 3). `send-cmd 40069`; read; `send-cmd 40069`; read. Then `place` `B.normal`. | During: `has_caption` false, `window == monitor`, `show` = 1 (D2 un-maximized). After: `show` = 3, `window == M.window`, `has_caption`. Control: `M.window != monitor` (a maximized window stops at the work area; if the work area equals the monitor, e.g. an auto-hide taskbar, the row prints `[SKIP]`). Fails on an exit that drops `SetWindowPlacement` (`window` stays the monitor rect). After `place`: `normal == B.normal`, `show` = 1. |
| 33 | `send-cmd 40064` (Status Bar off, windowed); enter; exit. | Status bar still hidden after exit. Control: row 31 shows it restored when it was on. Then `send-cmd 40064` again (on). |
| 34 | `send-cmd 40013` (F5, outline) on tab 1, `send-cmd 40060` (F4, thumbnails) on tab 2; enter; `send-cmd 40031` twice; exit. | Each tab keeps its own pane throughout (`outline_visible` / `thumbs_visible` of the active tab), no tab strip during full screen, strip back after. |
| 35 | Enter; `send-cmd 40065` (Ctrl+G's command). | `has_caption`, status bar visible, `page-box` `focused`. |
| 36 | Enter; `send-cmd 40046` (F6, results panel); `splitter-drag 0`. | The panel's top stops exactly 100 DIP + splitter below the client top (`clamp_bottom_panel_height`, `SplitterMath.hpp:62`), and its bottom is the client bottom. Fails if `clamp_results_panel_height` still subtracts the hidden tab strip (it would stop one strip height lower). Exit; F6 off. |
| 37 | Control first, windowed: `move 100 0`; `window.left` grows by 100; read `window-state` (`P`). Enter; `move 100 0`. Exit. Then `place` `B.normal`. | In full screen after the move: `window == monitor` again (the D10 re-fit on `WM_MOVE`). Fails if the guard listens only to `WM_SIZE` (a pure move sends none). After exit: `window == P.window` (the placement saved at this entry, not `B`). After `place`: `normal == B.normal`. |
| 38 | `sys-command F020` (`SC_MINIMIZE`); `send-cmd 40069`; `sys-command F120` (`SC_RESTORE`). | After the restore: `has_caption`, `has_menu` — the command was ignored while iconic (§3.3 step 1). Fails if entry sets the flag on a minimized window (the restored window would be borderless and not monitor-sized). |

Rows 29-38 run in one launch; row 30 needs no kill. `ux-probe` gains `sys-command <SC_value_hex>`
for row 38 (posts `WM_SYSCOMMAND` to the main window).

### 5.4 Manual — PR checklist (no automation on this machine)

- Two monitors at different scale: F11 on A, Win+Shift+Right; `window == monitor B`. Then F11: the
  window returns at its saved rect on A, not a DPI-scaled one (D10a). Then change A's scale while in
  full screen (user-driven setting change; the agent never changes it).
- Two monitors at the same scale, different resolution: Win+Shift+Right in full screen;
  `window == monitor B` (the `WM_MOVE` path row 37 covers on one monitor).
- Resolution change while in full screen: window re-fits.
- Minimize (Win+D) in full screen, change resolution, restore: window re-fits, no stray rect while
  minimized.
- Alt+F4 in full screen, relaunch with a forced restore: window returns at the pre-full-screen rect.
- Taskbar: in full screen with LitePDF in front, the taskbar is not visible on that monitor; after
  Alt+Tab to another program it may reappear (shell behaviour), and LitePDF must not stay above the
  other program.
- Two monitors: normal rect on A, then maximized on B; F11 opens full screen on B (§3.3 step 2a);
  F11 again returns maximized on B.
- For the D10a check above, log the order of `WM_DPICHANGED` against the exit's
  `SetWindowPlacement` (a temporary `OutputDebugString`, removed before commit): the skip only works if
  the message arrives inside the `placing_` interval. If it arrives after, D10a is redesigned before
  merge.

### 5.5 Mutation

- D3 off in `capture_session()` (it stops calling `session_placement` and reads the live placement)
  → row 30 fails; the unit rows stay green, because they test only the pure function. D3 broken
  inside `session_placement` → its unit rows fail.
- `exit_full_screen()` without `SetWindowPlacement` → row 30 fails first (its exit check reads the
  monitor rect), and rows 31 and 32 would fail the same way. (Plan gate: every row now checks its own
  exit, so the first failure moved from 32 to 30; the plan's Task 6 lists first failures.)
- D10 without `WM_MOVE` → row 37 fails.
- D4 applied only in `on_layout` (the clamp keeps its own `tab_h`) → row 36 fails.
- D4 not applied in `on_layout` → row 29 fails (tab strip visible, `canvas` top below 0).
- ESC branch moved first → row 31's first ESC exits full screen with the find bar still open.
- The new full-screen branch removed from the `IDM_FIND_CLOSE` arm → row 31's second ESC leaves
  the window in full screen.
- §3.3 step 1's iconic return removed → row 38 fails.

### 5.6 Full run

`ctest --test-dir build -C Release` serial, then the smoke script wrapped, then `crashes\` count unchanged.

Before merge, one run (CI's `build-windows` log, or a local run with LitePDF in front) must show
rows 29 and 31 as `[OK]`, not `[SKIP]`: a skipped binding row proves nothing about F11 or ESC.

## 6. Out of scope, follow-ups

- **View > Fit Page command** (new issue). `set_zoom_mode_fit_page()` has one caller, the restore
  path (`MainWindow.cpp:1223`), and the View menu has no Fit Width / Fit Page items (`:2037`). In full
  screen on a 16:9 monitor, FitWidth shows about a third of a portrait page; F11 + Fit Page + paged
  layout is presentation by composition.
- **Focus left in a hidden outline / thumbnail pane** (check on current main, file if it reproduces):
  F5 with the tree focused hides it without moving the focus (`MainWindow.cpp:655-656`,
  `OutlinePane.cpp:139-142`), and arrow keys may keep jumping pages.
- No `VERSION` bump in this change. CHANGELOG: an `### Added` section under `[Unreleased]` with
  "View > Full Screen (F11) gives the whole monitor to the document; F11 or Esc returns to the window
  you had (#54)."
