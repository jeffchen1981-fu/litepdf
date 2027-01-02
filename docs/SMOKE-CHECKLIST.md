# LitePDF Pre-Release Smoke Checklist

Run on a **Release** build before every `vX.Y.Z` tag. Record pass/fail + notes in
the release PR description (this file is the reusable template — leave the boxes
unchecked in git). Any FAIL blocks the tag: fix and re-run.

Build: `cmake --build build --target litepdf --config Release` → `build\Release\litepdf.exe`.

## Core viewer (design §6)
- [ ] Double-click a `.pdf` in Explorer opens it correctly
- [ ] Drag-and-drop a PDF onto the window opens it
- [ ] Open multiple tabs, switch, close the middle one; no leak (Task Manager memory stable)
- [ ] Cross-tab search (Ctrl+Shift+F) finds hits and click-to-navigate works
- [ ] Zoom (Ctrl +/-), scroll, PgUp/PgDn keyboard nav
- [ ] Cold-start to first page < 1 s on an HDD-class machine
- [ ] Open encrypted.pdf (password `test`), epub, cbz — all render

## Continuous scroll (#55)
- [ ] With no `HKCU\SOFTWARE\LitePDF\Settings\ContinuousScroll` value, a PDF opens as a vertical strip with a scroll bar, and View → Continuous Scroll is checked
- [ ] View → Continuous Scroll off shows the same page one at a time; relaunch → still off; on again → the strip at the same page
- [ ] Wheel, PgDn/PgUp, Home/End and the arrow keys scroll; the page box follows the page in view
- [ ] Drag the scroll bar thumb from top to bottom of `tests\fixtures\strip-1000.pdf` with the thumbnails pane (F4) open: the last page shows within 5 s and the window stays responsive
- [ ] Ctrl+wheel zoom keeps the top of the window on the same place in the document
- [ ] Ctrl+Shift+D in a strip tab shows the paged spread while Continuous Scroll is off for two-page view; pressing it again returns to the strip at the same page
- [ ] Two-Page Spread on, then View → Continuous Scroll on: two columns, the cover alone on the left (#167)
- [ ] In two columns, drag a selection from a left page to the right page of the next row, Ctrl+C: the text of every page in between is copied (#167)
- [ ] In two columns, Two-Page Spread off and on again keeps the page (#167)
- [ ] Relaunch: Two-Page Spread is off, and turning it on goes straight to two columns (#167)
- [ ] Two-Page Spread on, View → Right to Left: page 2 is on the right of page 3 and the cover is on the right, with Continuous Scroll on and off; the page stays (#276)
- [ ] Right to Left in two columns, zoomed until wider than the window: it starts at the right edge, and the Left and Right arrows move the view the way they point (#276)
- [ ] Find highlights the hits on every page on screen; F3 moves through hits on later pages
- [ ] A drag selection that runs into the next page selects across both; Ctrl+C copies them in page order (#168)
- [ ] Thumbnail and outline clicks jump to the top of the page
- [ ] Two strip tabs keep their own positions across tab switches
- [ ] `tests\fixtures\xps-sizing.xps` opens in continuous scroll; the scroll bar reaches its last page (#227)
- [ ] A `.cbz` file opens in continuous scroll (#176)
- [ ] `tests\fixtures\strip-chapters.fb2` opens in continuous scroll; the scroll bar reaches its last page (#169)

## Phase 12 hardening
- [ ] session.json appears under %LOCALAPPDATA%\LitePDF after opening a doc + 2 s
- [ ] Change ONLY zoom (no page change), wait 2 s => new zoom persisted in session.json
- [ ] Force-kill with tabs open (mixed sizes), relaunch => restore prompt appears
- [ ] Restore Yes => same tab ORDER, pages, zooms, window placement, active tab
- [ ] Restore with an encrypted tab => re-prompted for password, then restored
- [ ] Restore with one file deleted => missing tab skipped silently (no dialog storm)
- [ ] Normal File→Exit, relaunch => NO restore prompt
- [ ] Restart Windows with tabs open, relaunch => NO restore prompt
- [ ] Launch a 2nd instance (open another PDF) while 1st shows the restore prompt => no deadlock / no double-restore
- [ ] Launch a 2nd instance forwarding a NEW PDF DURING the restore chain => it opens as its own tab with its own page/zoom; restore still completes correctly
- [ ] Close the window while the restore chain is still opening tabs; relaunch => full session is re-offered (no partial-clobber)
- [ ] Forced crash (debug trigger) writes a .dmp under crashes\ that opens with a stack
- [ ] crashes\ keeps only the newest 5 dumps after repeated crashes
- [ ] Uninstall prompts to keep/delete %LOCALAPPDATA%\LitePDF; "No" keeps the dir
