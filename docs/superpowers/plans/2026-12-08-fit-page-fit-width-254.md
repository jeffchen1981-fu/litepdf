# Fit Page and Fit Width (#254) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** View > Fit Page (Ctrl+\) and View > Fit Width (Ctrl+0, formerly Reset Zoom), each checked when its mode is active.

**Architecture:** Two menu items and one accelerator route to one private helper, `MainWindow::apply_fit_mode`, which sets the `DocumentView` zoom mode, refits through `PdfCanvas::apply_viewport`, kicks a Zoom render and schedules a session save. The View popup's existing `WM_INITMENUPOPUP` arm sets the two check marks. No core change: the fit arithmetic and session fields already exist. A new probe action reads the status bar's zoom readout; new smoke rows 39-45 prove the commands, the key, the check marks and the save.

**Tech Stack:** C++20, Win32, PowerShell 5.1 (`scripts/ux-probe.ps1`, `scripts/smoke-test.ps1`), CMake + VS 2022 BuildTools.

**Spec:** `docs/superpowers/specs/2026-12-07-fit-page-fit-width-254-design.md` (gate-passed at `45420c2`). Decision and row numbers below (D1-D9, rows 39-45, §5.4 mutations) are the spec's.

## Global Constraints

- Build **Release** only. `cmake` / `ctest` mean the BuildTools copies, never the bare names: `$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"`, `$ctest` = `ctest.exe` in the same folder. ctest **serial**, from PowerShell (`reference_litepdf_build_test_commands`).
- Worktree build: junction `third_party\mupdf` to the main checkout and configure `build\` per that memory's "Building in a Claude worktree" section; `git add <paths>` (never `commit -a`) while the junction exists; remove it with `cmd /c rmdir` before cleanup.
- Do not bump `VERSION`. CHANGELOG: one line under `[Unreleased]` → `### Added` (Task 3).
- `*.ps1` runs on Windows PowerShell 5.1: no `?.`, `??`, ternary (`reference_litepdf_powershell_51_only`).
- Every local smoke run (green, RED, mutant) is wrapped: rename `%LOCALAPPDATA%\LitePDF\session.json` and `running.lock` aside and `reg export HKCU\Software\LitePDF\MRU` first; restore all three in a `finally`; list the **names** in `%LOCALAPPDATA%\LitePDF\crashes\` before and after and fail on any new name. Template: `C:\Users\User\.claude\compact-dumps\issue-165-36f011\held-page\run-smoke.ps1` (point its `Push-Location` at this worktree). Redirect smoke output to a file; never pipe it (`reference_litepdf_smoke_script_rules`).
- Every deliberate mutation follows the `mutation-test-hygiene` skill: `git add` the task's intended changes first; after restoring, `git diff` (working tree vs index) is empty.
- Memory files cited by name live in `C:\Users\User\.claude\projects\C--Users-User-projects-litepdf\memory\`.
- Command ids: `IDM_ZOOM_FIT_WIDTH 40012` (renamed from `IDM_ZOOM_RESET`), `IDM_ZOOM_FIT_PAGE 40070` (new), `IDM_ZOOM_IN 40010`, `IDM_VIEW_DUAL_PAGE 40062`, `IDM_VIEW_CONTINUOUS 40066`, `IDM_VIEW_ROTATE_CW 40067`, `IDM_VIEW_ROTATE_CCW 40068`, `IDM_TAB_CLOSE 40030`, `IDM_TAB_NEXT 40031`. Ctrl+\ is `VK_OEM_5` (0xDC).
- Menu text, verbatim (D1-D4): `"Fit Wi&dth\tCtrl+0"` and `"Fit &Page\tCtrl+\\"` (the `.rc` `\\` is one backslash), after Zoom Out, in that order. Both items are never grayed (D8).
- Fixture constants for the rows: `large.pdf` is 500 pages of 612 x 792 pt; the spread gutter is 8 DIP; `Get-StripExpectedHeight -Zoom z` = `8 + 500 * (792 z + 8)`.

## Review Focus

Inputs the spec implies but no spec row exercises; each has a test in the owning task.

1. **Fit Page with no document open** (all tabs closed): Ctrl+\ and Ctrl+0 must do nothing and not crash, and both items stay enabled (a grayed item eats its key, D8). Test: Task 2, row 45 tail: the real Ctrl+\ chord (falling back to `send-cmd 40070` on exit 2) and `send-cmd 40012`, then the process is alive and both items are found, not grayed, neither checked. With no document the handler does nothing, so whether the key reached it is not observable; the not-grayed read is what guards D8.
2. **Fit Page, then a window resize**: the mode must stay Fit Page and refit to the new size (the Layout kick re-derives a fit mode), not freeze the old zoom as Custom or fall back to Fit Width. Test: Task 2, row 43: at least one resize always runs, then the readout must settle on the new size's value **and** the menu must still show Fit Page checked. The check mark is what discriminates: in the slot-bound spread, Fit Page and Fit Width read the same number (`fit_percentage` returns `fit_w` for both), so the readout alone cannot tell them apart.
3. **Fit Page then Zoom Out**: the mode becomes Custom and neither item is checked; a later Fit Page returns. Test: Task 2, row 41's Zoom Out arm. Zoom In and Zoom Out are separate command arms (`MainWindow.cpp:2177-2189`), so the Zoom In arm does not cover it.
4. **Fit Page on a tab, then switch to another tab and back**: each tab keeps its own mode and check mark. Test: Task 2, row 45 tail.
5. **Fit Page in full screen** (menu detached): the key must still work. Manual checklist (Task 3), since the full-screen launch is a separate section.

---

### Task 1: Probe action `zoom-readout` — `scripts/ux-probe.ps1`

**Files:**
- Modify: `scripts/ux-probe.ps1` (usage header lines 1-30; `switch ($Action)`, next to `'page-box'` at ~640; reuse `Find-ChildByClass` ~405 and the `Read-PageBoxText` pattern ~459)

**Interfaces:**
- Produces: `ux-probe.ps1 zoom-readout` → one line of JSON via `Write-Output`, `{"present":true,"text":"<readout>"}`; `{"present":false,"text":""}` and exit 0 when the main window, the `msctls_statusbar32` child or its control id 3 (`kIdZoom`, `src/ui/StatusBar.cpp:118`) is missing. The control is found with `GetDlgItem(statusbar, 3)` (add the P/Invoke if absent); its text is read with `WM_GETTEXT` into a `StringBuilder`, never a pointer into litepdf.

- [ ] **Step 1: Set up the worktree build** (Global Constraints), build all targets `& $cmake --build build --config Release`, run `& $ctest --test-dir build -C Release` serial → all pass; record the count.
- [ ] **Step 2: Write the self-check driver** `probe254.ps1` in the session scratchpad (not committed), wrapped: launch `build\Release\litepdf.exe tests\fixtures\large.pdf`, then poll `zoom-readout` until `present` and `text` matches `^\d+%$`; post `40010` (Zoom In) and poll until `text` changes to the next preset as a percentage; `Stop-Process -Force` litepdf and `WaitForExit(5000)` on it (as `Stop-LitePDF` does, `smoke-test.ps1:182-184`), then poll `zoom-readout` (100 ms, 5 s) until `{"present":false,"text":""}`, exit 0.
- [ ] **Step 3: Run it** → fails (`Unknown action: zoom-readout`).
- [ ] **Step 4: Implement** the action and its usage line (`ux-probe.ps1 zoom-readout - JSON: present/text of the status bar's zoom readout`).
- [ ] **Step 5: Run it** → every assertion passes.
- [ ] **Step 6: Commit** `test(probe): zoom-readout action (#254)`.

### Task 2: Fit Page / Fit Width commands and smoke rows 39-45

**Files:**
- Modify: `resources/MainMenu.rc.h` (rename `IDM_ZOOM_RESET` → `IDM_ZOOM_FIT_WIDTH` at :10; add `#define IDM_ZOOM_FIT_PAGE 40070   // Ctrl+\ (#254)` after `IDM_VIEW_FULL_SCREEN`; reword the "Next free ID: 40070 / Reserve 40070" lines and the `#52` "(now 40070)" note: the Phase 8.x reservation is used up)
- Modify: `resources/litepdf.rc.in:83` (Reset Zoom item → the two items, Global Constraints)
- Modify: `src/ui/MainWindow.hpp` (`#include "core/DocumentView.hpp"` in place of the forward declaration `namespace litepdf::core { class DocumentView; }` at :28: `ZoomMode` is a nested enum and cannot be named through a forward declaration, MSVC C2027. The header is MuPDF-free and its `core/Document.hpp` is already in the closure. Then the private declaration beside `kick_render`, :66-72)
- Modify: `src/ui/MainWindow.cpp` (View arm ~1850-1893: two `CheckMenuItem` calls; `case IDM_ZOOM_RESET` ~2191-2207 → two cases + helper; accelerator table ~2958-2960 and its header comment ~2945-2950)
- Modify: `scripts/smoke-test.ps1` (new launch after row 28's `Stop-LitePDF -Process $procStrip -Step "rotate accelerator"` at ~1998, inside the same `try`, before its `} finally {`)

**Interfaces:**
- Consumes: Task 1's `zoom-readout`; existing `Start-StripLaunch`, `Stop-LitePDF`, `Wait-UxProbeState` (:476, takes a probe name with no arguments), `Read-MenuState -Ids` (:808), `Get-StripExpectedHeight` (:832), `$largeFixture`, `$uxProbe`; probe actions `canvas-scroll`, `menu-state`, `send-cmd`, `send-chord`, `resize`, `window-state`, `place`.
- Produces: `void MainWindow::apply_fit_mode(litepdf::core::DocumentView::ZoomMode mode)` (private). Body is the spec §3.2 block verbatim (local `using ZoomMode`, `assert` with `<cassert>`, null guard, setter, `canvas_->apply_viewport()`, `kick_render(view->current_page(), litepdf::ui::KickReason::Zoom)`, `schedule_session_save()`).

- [ ] **Step 1: Write rows 39-45** in `smoke-test.ps1`, one launch: `$procStrip = Start-StripLaunch -Fixture $largeFixture -Step "fit modes"` … `Stop-LitePDF -Process $procStrip -Step "fit modes"`. Local helpers, defined at the top of the block:
  - `Get-FitGeometry` → `{ cw, ch }` in DIPs from one `canvas-scroll` reading (`client_w * 96 / dpi`, `client_h * 96 / dpi`). Called again after every layout change and resize; never reuse a value across one.
  - `Wait-FitMenu -Width <bool> -Page <bool> -What <string>` → polls `Read-MenuState -Ids 40012,40070` (100 ms, 5 s) until both items are found, not grayed, and checked as given; throws with the last reading.
  - `Wait-FitReadout -Pct <int> -What <string>` → `Wait-UxProbeState -Probe zoom-readout` until `text` is within ±1 of `"$Pct%"`; throws with the last reading.
  - `Wait-FitStrip -Zoom <double> -What <string>` → `Wait-UxProbeState -Probe canvas-scroll` until `|max + 1 - Get-StripExpectedHeight -Zoom z| <= 2`; throws.
  - `Read-FitSessionZoom` → `tabs[active].zoom_mode` from `%LOCALAPPDATA%\LitePDF\session.json`, `$null` when unreadable; `Get-FitSessionStamp` → its `LastWriteTimeUtc.Ticks`, 0 when absent (the row 30 pattern, :2190-2198).

  Rows, each printing `[OK] fit modes row N: …` (all reads are the polls above; spec §5.2 has the oracles):
  - **39:** precondition (spec §5.2): `cw/612 - ch/792 >= 0.03`; if not, `& $uxProbe resize 0 <negative px>` sized from the shortfall, re-read, and throw `precondition:` if still short. `Wait-FitMenu -Width $true -Page $false`.
  - **40:** `$global:LASTEXITCODE = 0`; `& $uxProbe send-chord 0x11 0xDC`; exit 2 → `[SKIP] fit modes row 40: litepdf is not the foreground window` and `send-cmd 40070`; other non-zero → throw (the row-28 pattern, :1987-1997). `Wait-FitStrip -Zoom ([Math]::Min(cw/612, ch/792))`; assert that differs from `Get-StripExpectedHeight -Zoom (cw/612)` by more than 2; `Wait-FitMenu -Width $false -Page $true`.
  - **41:** precondition `cw/612 < 8.0`. `send-cmd 40010` → `Wait-FitMenu -Width $false -Page $false`. `send-cmd 40012` → `Wait-FitStrip -Zoom (cw/612)`; `Wait-FitMenu -Width $true -Page $false`. **Zoom Out arm (Review Focus 3):** precondition `min(cw/612, ch/792) > 0.25` (above the bottom preset, `kZoomPresets[0]`, so Zoom Out moves). `send-cmd 40070` → `Wait-FitMenu -Width $false -Page $true`; `send-cmd 40011` (Zoom Out) → `Wait-FitMenu -Width $false -Page $false`; `send-cmd 40070` → `Wait-FitStrip -Zoom ([Math]::Min(cw/612, ch/792))` and `Wait-FitMenu -Width $false -Page $true` (a later Fit Page returns); `send-cmd 40012` → `Wait-FitStrip -Zoom (cw/612)`; `Wait-FitMenu -Width $true -Page $false` (row 42 starts from Fit Width, as before).
  - **42:** `send-cmd 40066`; poll `canvas-scroll` until `vscroll` is false; re-read geometry (paged `cw`); re-check row 39's margin. `send-cmd 40070` → `Wait-FitReadout -Pct round(100*min(cw/612, ch/792))`. `send-cmd 40012` → `Wait-FitReadout -Pct round(100*cw/612)`. `send-cmd 40070` again (back to Fit Page; same readout as the first).
  - **43:** `send-cmd 40062`; `window-state` → `$P`; re-read geometry; `Wait-FitReadout -Pct round(100*min(((cw-8)/2)/612, ch/792))` (spread on, old size, still Fit Page from row 42) and keep that value as `$before`. Target `cw <= 8 + 1224 * (ch/792 - 0.03)`; `resize` by the shortfall in physical px (`ceil(dip * dpi / 96) + 2`, negative), **or by -60 px width when the target is already met** (at least one resize always runs, for Review Focus 2; narrower keeps the target met), re-read geometry, up to 3 tries, else throw `precondition:`. Review Focus 2: wait for the readout to settle on the Fit Page value of the new size, `round(100 * ((cw - 8)/2)/612)`, throw if that value is within 1 point of `$before` (the resize did not move the fit, so the row proves nothing), and `Wait-FitMenu -Width $false -Page $true` (the resize kept the mode Fit Page). Then `send-cmd 40070` and `Wait-FitReadout` on the same value. `send-cmd 40062`; `place $P.normal.l $P.normal.t ($P.normal.r - $P.normal.l) ($P.normal.b - $P.normal.t)`; re-read geometry.
  - **44:** precondition `|min(cw/792, ch/612) - min(cw/612, ch/792)| >= 0.03`. `send-cmd 40067` → `Wait-FitReadout -Pct round(100*min(cw/792, ch/612))`. `send-cmd 40068` → `Wait-FitReadout -Pct round(100*min(cw/612, ch/792))`.
  - **45:** poll (100 ms, 5 s) until `Read-FitSessionZoom` is `fit_page`; then poll `Get-FitSessionStamp` until unchanged for 2 s (10 s deadline). `send-cmd 40012`; poll until `fit_width`. `send-cmd 40066` (Continuous Scroll back on, spec row 45; it must run here, with a tab open: the handler returns early with no active view, `MainWindow.cpp:2067-2069`, so after the tail it would do nothing); poll `canvas-scroll` until `vscroll` is true. **Tail (Review Focus 4):** copy `large.pdf` to a fresh temp folder (a distinct file, so the second tab cannot be mistaken for the first in `tab-enum`) and forward the copy with `Send-ForwardedFile` (:817); poll `tab-enum` until 2 tabs with the second active; on tab 2 `send-cmd 40070` → `Wait-FitMenu -Width $false -Page $true`; `send-cmd 40031` (next tab) → `Wait-FitMenu -Width $true -Page $false`; `send-cmd 40031` → page checked again. **Tail (Review Focus 1):** `send-cmd 40030` twice (close both tabs); poll `tab-enum` until `count` is 0 **and** `$procStrip.HasExited` is false (`tab-enum` also reports 0 for a missing window). Then the real Ctrl+\ (`send-chord 0x11 0xDC`; exit 2 → `send-cmd 40070`, as row 40) and `send-cmd 40012`; `Wait-FitMenu -Width $false -Page $false` (found, not grayed, neither checked); then `$procStrip.HasExited` is still false. Remove the temp copy in a `finally`.
- [ ] **Step 2: RED run** (wrapped) against the Task 1 build → the run fails at row 39 (`40070` not found). Earlier sections stay green.
- [ ] **Step 3: Implement** the resources, header declaration, helper, two `case` arms, the D5 accelerator entry `{ FCONTROL | FVIRTKEY, VK_OEM_5, IDM_ZOOM_FIT_PAGE }` next to the renamed `IDM_ZOOM_FIT_WIDTH` entry, and the D7 check marks inside the View arm before its `return 0`:
  `CheckMenuItem(popup, IDM_ZOOM_FIT_WIDTH, MF_BYCOMMAND | (v && v->zoom_mode() == FitWidth ? MF_CHECKED : MF_UNCHECKED))`, the same for `IDM_ZOOM_FIT_PAGE` with `FitPage`. No `EnableMenuItem` for either id. Delete the old handler with its comment (`MainWindow.cpp:2193-2196`).
- [ ] **Step 4: Build** `& $cmake --build build --config Release` → no warnings in the touched files; `& $ctest --test-dir build -C Release` serial → Task 1's count, all pass.
- [ ] **Step 5: Green run** (wrapped) → rows 39-45 `[OK]` (row 40 may be `[SKIP]` locally if litepdf is not in front; Task 3 requires one `[OK]`), the whole script passes, no new name in `crashes\`.
- [ ] **Step 6: Commit** `feat(ui): View > Fit Page (Ctrl+\) and Fit Width (Ctrl+0) (#254)`.

### Task 3: Mutations, docs, final run, PR checklist

**Files:**
- Modify: `README.md` (:44 Zoom bullet; keyboard table :72, add a `Ctrl+\` row after it)
- Modify: `CHANGELOG.md` (`[Unreleased]` → `### Added`, below the #54 line)

- [ ] **Step 1: Mutation runs** (spec §5.4), one at a time, each wrapped, restored, `git diff` empty before the next (`mutation-test-hygiene`). The script stops at its first failure, so each mutant is judged by its first failing row:
  - `apply_fit_mode` always calls `set_zoom_mode_fit_width()` → 40.
  - The Fit Page check compares against `FitWidth` → 39.
  - Fit Width checked as `zoom_mode() != FitPage` → 41.
  - `schedule_session_save()` removed from the helper → 45.
  - The `VK_OEM_5` accelerator entry removed → 40, **only with real input**; run it with litepdf in front, and if row 40 prints `[SKIP]` the mutant is not judged — say so.
  - `PdfCanvas::apply_viewport`'s dual branch passes `cw_px` instead of `slot_px` (`PdfCanvas.cpp:351`) → 43, or an earlier spread row first (shared code, spec §5.4). Record which row.
  - Not a mutant (spec §3.2): removing the helper's `apply_viewport()` call; do not run it.
  A mutant whose first failure is none, or a row before 39 other than the shared-code case, is a defect of the rows: fix the row, re-run.
- [ ] **Step 2: Docs.** README :44: Zoom In / Out, Fit Width and Fit Page, with keys `Ctrl+= / Ctrl+- / Ctrl+0 / Ctrl+\`. Table: `| Ctrl+0 | Fit width |` and `| Ctrl+\ | Fit page |`. CHANGELOG: "View > Fit Page (Ctrl+\\) and Fit Width (Ctrl+0, formerly Reset Zoom), with a check mark on the active mode (#254)." (Markdown: escape the backslash so it renders as `Ctrl+\`. This applies to the README bullet too, where `Ctrl+\` is followed by `,` and `\,` is an escaped comma in CommonMark: write `Ctrl+\\` there (two backslashes in the file). The table cell `| Ctrl+\ |` needs no escape: a backslash before a space is literal.)
- [ ] **Step 3: Final run.** `& $cmake --build build --config Release`; `& $ctest --test-dir build -C Release` serial (Task 1's count); wrapped smoke with litepdf in front so row 40 prints `[OK]`; no new name in `crashes\`. If row 40 cannot print `[OK]` locally, say so: CI's `build-windows` log must show it before merge (spec §5.5). If row 40 **fails** (not skips) with real input while `send-cmd 40070` passes, suspect the IME (a TSF preserved key) before the accelerator: re-run with the keyboard switched to an English (US) layout; if it then passes, stop and report to the user, since that is a key-choice problem (spec D5), not a test defect.
- [ ] **Step 4: Commit** `docs: README and CHANGELOG for Fit Page / Fit Width (#254)`.
- [ ] **Step 5: PR checklist text** (for the PR body): spec §5.3's manual items (Bopomofo IME active in Chinese mode, then Ctrl+\; again with the IME switched to English mode, then Ctrl+\; F11 then Ctrl+\, then F11 and the View menu shows Fit Page checked; Alt, V, D runs Fit Width and Alt, V, W still runs Rotate Counterclockwise), Review Focus 5, the §5.5 rule that row 40 must show `[OK]` in CI before merge, and the §6 residual (the spread's pair argument at `PdfCanvas.cpp:351` has no failing test).
