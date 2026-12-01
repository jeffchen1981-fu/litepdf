# Full screen (#54) — design

Status: designed in chat 2026-12-01; scope chosen by the user after one Fable design read against
`228e988` (origin/main). Every Fable anchor was re-read by the controller before this spec.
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
| D2 | Enter: save placement → `SetMenu(nullptr)` → clear `WS_OVERLAPPEDWINDOW` bits → `SetWindowPos` to the monitor rect with `SWP_FRAMECHANGED`. Exit: restore the style → `SetMenu(menu_)` → `SetWindowPlacement(saved)` → `SetWindowPos(SWP_FRAMECHANGED \| SWP_NOMOVE \| SWP_NOSIZE \| SWP_NOZORDER \| SWP_NOOWNERZORDER)`. | The standard borderless-full-screen sequence; `SetWindowPlacement` restores the maximized state as well as the normal rect. |
| D3 | `capture_session()` writes the **saved** placement while `full_screen_` is set. | While full screen, `GetWindowPlacement().rcNormalPosition` is the monitor rect (Fable probe: `normal=200,150,840,630` before, `0,0,1920,1080` after). Without D3 a crash restore brings back a framed, monitor-sized window and loses the reader's rect (§4, H1). |
| D4 | The tab strip height is a single helper, `tab_strip_height(dpi)`, returning 0 in full screen, used by both `on_layout()` (`:512`) and `clamp_results_panel_height()` (`:641-643`). | `on_layout` re-shows the strip on every pass (`tabs_->set_visible(tab_h > 0)`, `:515`), and `TabManager::strip_height` is never 0 while the HWND exists (`TabManager.cpp:458-462`). Two copies of the term would drift (H3). |
| D5 | The status bar is hidden with `set_status_bar_visible(false)` on entry; its previous visibility is saved and re-applied on exit. | `StatusBar::height_px()` is already 0 when hidden (`StatusBar.cpp:650-651`), so `on_layout`, the results clamp and the splitter-drag clamp (`:1368`) all follow without new terms, and `StatusBar::set_visible` already moves a focused page box's focus away. The only two routes that could show the bar during full screen are View > Status Bar (unreachable: the menu is detached and it has no accelerator) and Ctrl+G (D6). |
| D6 | **Ctrl+G in full screen exits full screen first**, then runs as today (shows the bar if hidden, focuses the page box). | The page box lives in the status bar. Showing the bar inside full screen breaks D5's save/restore; focusing an invisible box would let `page_box_has_focus()` claim the next ESC (H4). Leaving full screen is the one outcome that is visible and consistent. |
| D7 | Key: **F11**, bare (`{ FVIRTKEY, VK_F11, IDM_VIEW_FULL_SCREEN }`), id `40069` (the first id of the 40069-40070 reservation, `resources/MainMenu.rc.h:82`). Menu item `&Full Screen\tF11` in View, after Status Bar. | F11 is the convention and unbound (`MainWindow.cpp:2777-2822`). |
| D8 | ESC exits full screen as the **last** branch of the `IDM_FIND_CLOSE` arm (`MainWindow.cpp:2080-2123`): page box, then results panel, then find bar, then full screen. | ESC reaches only that arm (bare accelerator). Last place means ESC closes the find bar or the results panel first, as it does today. |
| D9 | The View > Full Screen item carries **no checkmark** and is never grayed. | The menu is detached whenever the flag is set, so a checkmark could only ever be read unchecked. Never grayed, because a grayed item eats its own accelerator (`reference_litepdf_esc_accelerator_ownership`). |
| D10 | **Geometry guard.** In full screen, after any `WM_SIZE` (not `SIZE_MINIMIZED`), `WM_DPICHANGED` or `WM_DISPLAYCHANGE`, the window is re-fitted to `rcMonitor` of `MonitorFromWindow(MONITOR_DEFAULTTONEAREST)` if its rect differs. The re-fit is posted (`WM_APP` message), not run inside `WM_SIZE`. `WM_DPICHANGED` in full screen skips the suggested-rect `SetWindowPos` (`:1551-1555`) and relies on the re-fit; everything else in that arm runs unchanged. | A suggested DPI rect, a resolution change, Win+Shift+Arrow (move to another monitor), or Win+Down from a maximized entry all leave a borderless window that no longer matches a monitor (H6). Posting avoids re-entering `WM_SIZE`. |
| D11 | Closing the last tab, opening a file from a second instance (`on_copydata`, `:2701-2722`), Ctrl+O, Ctrl+P and the restore prompt all leave full screen alone. | Each works on a borderless window; the canvas shows the new document. `on_copydata`'s `SW_RESTORE` only runs when iconic and restores to the monitor rect, which the guard accepts. |
| D12 | `WM_DESTROY` while `full_screen_` is set destroys the detached menu. | A menu not attached to a window is not freed with it. |

### 3.2 `MainWindow` state

```cpp
// MainWindow.hpp, private
HMENU           menu_ = nullptr;          // owned by the window when attached
bool            full_screen_ = false;
WINDOWPLACEMENT pre_full_screen_{};       // valid only while full_screen_
bool            status_bar_before_full_screen_ = false;

void enter_full_screen();
void exit_full_screen();
void toggle_full_screen();
void refit_full_screen();                 // D10, runs from the posted message
int  tab_strip_height(UINT dpi) const;    // D4
```

`run()` keeps the `LoadMenuW` result in `menu_` (today it is the local `menu`, `:2758`).

### 3.3 Enter / exit

`enter_full_screen()`:

1. Return if `full_screen_`.
2. `GetWindowPlacement(hwnd_, &pre_full_screen_)`; on failure, return (stay windowed).
3. `status_bar_before_full_screen_ = status_bar_ && status_bar_->visible();`
4. `full_screen_ = true;` (before any call that lays out, so every `on_layout` pass sees it).
5. `set_status_bar_visible(false)`.
6. `SetMenu(hwnd_, nullptr)`.
7. Clear `WS_OVERLAPPEDWINDOW` from `GWL_STYLE` (keep `WS_CLIPCHILDREN`, `WS_VISIBLE`, and
   `WS_MAXIMIZE` if set).
8. `GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST))` →
   `SetWindowPos(hwnd_, HWND_TOP, rcMonitor…, SWP_NOOWNERZORDER | SWP_FRAMECHANGED)`.
9. `on_layout()` and one `kick_render(..., KickReason::Layout)` for the active view.

`exit_full_screen()` reverses it: clear the flag first, restore the style bits, `SetMenu(hwnd_, menu_)`,
`SetWindowPlacement(hwnd_, &pre_full_screen_)`, `SetWindowPos(... SWP_FRAMECHANGED ...)`, then
`set_status_bar_visible(status_bar_before_full_screen_)`, `on_layout()`, one kick, and
`schedule_session_save()`.

Because the flag is set before step 6, the `WM_SIZE` from `SetMenu(nullptr)` arrives in full screen
with the window not yet monitor-sized and posts a D10 re-fit. That is harmless: `refit_full_screen()`
returns at once unless `full_screen_` is still set and `full_screen_needs_refit` is true, so after
step 8 it is a no-op, and after an exit it does nothing.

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

- `bool full_screen_needs_refit(RECT window, RECT monitor)` — false only on an exact match. Rows:
  exact match; off by one on each edge; same size on another monitor's origin; a maximized-style rect
  inset by the frame.
- `RECT session_normal_rect(bool full_screen, const WINDOWPLACEMENT& live, const WINDOWPLACEMENT& saved)`
  and the matching show command — the D3 choice as a pure function, so the session path is
  unit-tested without a window. Rows: windowed returns live; full screen returns saved (normal and
  maximized saved states).

Test names are ASCII and prefixed `full_screen:` (`reference_litepdf_ctest_ascii_test_names`).

### 5.2 Probe — `scripts/ux-probe.ps1 window-state`

New action, JSON: `has_caption` (`WS_CAPTION` in `GWL_STYLE`), `has_menu` (`GetMenu != 0`),
`window` rect, `monitor` rect (`rcMonitor` of the nearest monitor), `show` and `normal` from
`GetWindowPlacement`, `status_bar_visible`, `tab_strip_visible`, `canvas` rect in client coordinates,
`client` rect. All values in physical pixels (the probe is per-monitor aware).

`page-box` gains a `focused` field: `GetGUIThreadInfo(thread).hwndFocus == edit` for litepdf's UI
thread (a cross-process read, no pointer passed to the target).

### 5.3 GUI smoke — `scripts/smoke-test.ps1`, rows 29-36

Each row names what would make it fail; each has a control that must move.

| Row | Steps | Oracle |
|---|---|---|
| 29 | Two tabs, status bar on, window normal; `resize 40 30` (positive delta, memory rule 19) and read the baseline rect from `window-state`. Real F11 (`send-chord 0x7A`). | Before: `has_caption`, `has_menu`. After: neither; `window == monitor`; tab strip and status bar hidden; `canvas == client`. Proves the accelerator. |
| 30 | From 29, wait 2.5 s (debounce 1.5 s). Read `session.json`. | `window` x/y/w/h equal the rect set in 29, `show` = 1. Fails without D3 (it would read the monitor rect). |
| 31 | From 29, `find-open`; real ESC; real ESC. | First ESC: find bar hidden, still full screen. Second ESC: `has_caption`, `has_menu`, `window` == the rect from 29, status bar visible, tab strip visible. |
| 32 | Maximize; F11; F11. | After exit `show` = 3 (`SW_SHOWMAXIMIZED`). |
| 33 | Status bar off (View > Status Bar); F11; F11. | Status bar still hidden after exit. Control: row 31 shows it restored when it was on. |
| 34 | F5 (outline) on both tabs; F11; Ctrl+Tab; Ctrl+Tab; F11. | Outline visible on both tabs throughout (`children`), no tab strip during full screen, strip back after. |
| 35 | F11; `send-cmd 40065` (Ctrl+G's command). | `has_caption`, status bar visible, `page-box` `focused`. |
| 36 | F11; F6 (results panel); post a splitter drag to the client top (posted DOWN/MOVE/UP trio to the splitter, memory #93 recipe). | The panel's top stops exactly 100 DIP + splitter below the client top, and its bottom is the client bottom. Fails if `clamp_results_panel_height` still subtracts the hidden tab strip (it would stop one strip height lower). |

Rows 29-36 run in one launch where state allows; row 30 needs no kill.

### 5.4 Manual — PR checklist (no automation on this machine)

- Two monitors at different scale: F11 on A, Win+Shift+Right; `window == monitor B`. Then change A's
  scale while in full screen (user-driven setting change; the agent never changes it).
- Resolution change while in full screen: window re-fits.
- Win+Down from a maximized entry: window re-fits to the monitor.
- Alt+F4 in full screen, relaunch with a forced restore: window returns at the pre-full-screen rect.

### 5.5 Mutation

- D3 off (capture the live placement in full screen) → row 30 fails, `session_normal_rect` unit rows fail.
- D4 applied only in `on_layout` (the clamp keeps its own `tab_h`) → row 36 fails.
- D4 not applied in `on_layout` → row 29 fails (tab strip visible, `canvas` top below 0).
- ESC branch moved first → row 31's first ESC exits full screen with the find bar still open.

### 5.6 Full run

`ctest --test-dir build -C Release` serial, then the smoke script wrapped, then `crashes\` count unchanged.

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
