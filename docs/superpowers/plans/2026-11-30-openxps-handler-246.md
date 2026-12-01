# OpenXPS opens as XPS through a litepdf-side handler (#246) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An OpenXPS package (MXDW's default `.oxps`, also renamed `.xps`) opens as XPS with all
its pages on every open path, and `.oxps` is accepted everywhere `.xps` is, without modifying
MuPDF.

**Architecture:** A new `detail::OpenXpsHandler` registers one extra `fz_document_handler` on the
root context right after `fz_register_document_handlers`. Its `recognize_content` scores 100 when
`_rels/.rels` names the OpenXPS start part; its `open` delegates to MuPDF's
`xps_document_handler.open`, so the document is MuPDF's `xps_document` and #227's
`XpsPageSizer` applies unchanged. Render and search contexts are clones of that root and share
its handler list. `.oxps` joins the allowlist, `is_xps_path`, `strip_format_ok`, drag and drop and
the installer's association.

**Tech Stack:** C++17 (`char8_t` off), MSVC v143, Release /MT only, MuPDF 1.27.2 (static,
submodule, unmodified), Catch2 v3.5.4, Python 3 standard library (fixture generator),
PowerShell 5.1 (smoke), Inno Setup (installer).

**Spec:** `docs/superpowers/specs/2026-11-30-openxps-handler-246-design.md` (spec gate passed
2026-11-30 at 509ef76). Section numbers below (§3.1 etc.) are that spec's.

**Amended 2026-12-01:** executed through Task 6 on 5cdb1dc, then main bumped MuPDF
to 1.28.7, which recognises OpenXPS itself (spec section 9). The branch was rebased
onto 150eaee and Task 2's handler removed in its own commit; the tests of Task 2 were
replaced by one "MuPDF itself opens the fixture" case in `tests/unit/test_openxps.cpp`.
Tasks 1 and 3-6 stand; Task 4's gate and Task 6's checks were re-run on the 1.28.7
build.

**Plan gate** (not a task): Tier Full (src/core, CMake), routine — Opus slot-1, then
gpt-5.6-terra, gpt-6.1-terra, gpt-5.6-luna on one commit (`risk-tiered-review`). Before it,
`bash <task-brief> <this plan> N <scratch>` for N = 1..6 (`reference_plan_task_headings_numeric`).

## Global Constraints

- **Read the spec** for every section a task cites. A task's own text wins where they differ.
- Build and test **Release only**, cmake/ctest from BuildTools, never the `cmake`/`ctest` on PATH:
  `$cmake = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"`
  (`ctest.exe` beside it). Run tests **from the worktree root, from PowerShell**:
  `.\build\tests\Release\litepdf_unit_tests.exe "<name or [tag]>"`. Full suite serially (no `-j`):
  `& "<BuildTools>\ctest.exe" --test-dir build -C Release`.
- **Every "Run" step builds first**: `& $cmake --build build --target litepdf_unit_tests --config Release`
  (Task 4 and 6 also `--target litepdf litepdf-cli`). A run without the build executes the
  previous binary. "Expected: build fails" means this build step fails.
- The worktree's `third_party\mupdf` is an empty directory until Task 1 junctions it to the main
  checkout's built submodule. While the junction exists, stage with `git add <paths>`
  (`git commit -a` fails). Remove it only with `cmd /c rmdir third_party\mupdf`, then
  `New-Item -ItemType Directory third_party\mupdf` — never a recursive delete through it.
- MuPDF is **not modified**. `xps_document_handler` is declared in litepdf as
  `extern "C" fz_document_handler xps_document_handler;` in `src/core/OpenXpsHandler.cpp` only.
- `fz_try` bodies hold no object with a destructor, throw no C++ exception, and are never left by
  `return`, `break` or `continue` (#179). Every `fz_catch` marks its error handled or rethrows
  (#146). `fz_var` every variable assigned inside a `fz_try` and read after it (#178).
- OpenXPS strings (spec §1, §5.1), verbatim:
  - start-part rel type `http://schemas.openxps.org/oxps/v1.0/fixedrepresentation`
  - page namespace `http://schemas.openxps.org/oxps/v1.0`
  - thumbnail rel type `http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail`
- Fixture `tests/fixtures/oxps-sizing.oxps`: 3 pages, roots 400 x 300, 816 x 1056, 640 x 480
  (1/96 inch) = `page_size` 300 x 225, 612 x 792, 480 x 360 points.
- `TEST_CASE` names are ASCII and start with the subsystem (`OpenXPS:`, `XpsPageSizer:`,
  `EffectiveLayout:`). New cases carry `[core][xps][oxps]` (strip ones keep the file's tags).
  Size equality is bitwise (`same_bits` / `std::memcmp`), never `float ==`.
- Non-ASCII paths in tests come from wide `\u` literals (`fs::path(L"...\u6e2c...")`), never
  `u8"..."`; UTF-8 for MuPDF via `utf8_of(path)` (`tests/unit/chapter_test_kit.hpp`).
- **Any GUI run (smoke script or by hand) is wrapped** (`reference_litepdf_smoke_script_rules`):
  before the first launch rename `%LOCALAPPDATA%\LitePDF\session.json` and `running.lock` aside
  and `reg export HKCU\Software\LitePDF\MRU <scratch>\mru.reg`; restore all three in a `finally`.
- Commits stage explicit paths (`git add <the task's files>`), never `-A` / `-a`, while the
  junction exists.
- `installer/litepdf.iss` is UTF-8 **with BOM**: edit in place, keep the BOM
  (`reference_litepdf_installer_encoding_gotchas`).
- All artifacts in English. Commit messages end with
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

Inputs the spec implies that no §5 test names, most likely to bite first; each has its test in the
task named.

1. **MXDW's zip layout: every entry carries a data descriptor** (general-purpose flag bit 3, zero
   sizes in the local header). The sizer's direct route must still bind. The fixture is written
   that way and the sizer test runs on it. Task 1 (fixture) + Task 3 (test).
2. **A Microsoft-type XPS saved as `.oxps`** (Word's "XPS Document" type picked with an `.oxps`
   name): must open as XPS through MuPDF's own handler, all pages. Task 3.
3. **An OpenXPS file in a CJK folder** (a Traditional Chinese user's Documents): opens with all
   pages. Task 3.
4. **Backslash part names** (`\_rels\.rels`): the recognizer tries that exact name second,
   as MuPDF 1.27.2's own recognizer does (xps-doc.c:555-557). Task 2. *Amended 2026-12-01
   (final review, Minor 1):* with the handler retired on MuPDF 1.28.7 this case is MuPDF's;
   1.28.7 recognises `_rels\.rels` but its reader looks up `/_rels/.rels` only, so no
   backslash form opens with its pages (a leading-backslash name still opens as the
   thumbnail CBZ). No producer writing such names has been observed (the 1,004-page MXDW
   file has none); not covered by this change.
5. **A drag-and-dropped `.oxps`**: the drop handler accepts it and opens a tab (no unit test
   reaches `WM_DROPFILES`; the change is one comparison). Covered by Task 6's GUI acceptance,
   which drops the real file onto the window.

## File Structure

| File | Responsibility |
|---|---|
| `scripts/generate-xps-sizing-fixture.py` (modify) | also writes and checks `oxps-sizing.oxps` |
| `tests/fixtures/oxps-sizing.oxps` (create) | the OpenXPS fixture (§5.1) |
| `src/core/detail/OpenXpsHandler.hpp`, `src/core/OpenXpsHandler.cpp` (create) | the handler and its registration (§3.1) |
| `CMakeLists.txt`, `tests/CMakeLists.txt` (modify) | new source, new test file |
| `src/core/Document.cpp` (modify) | registration, allowlist, PK check, `is_xps_path` (§3.2, §3.3) |
| `tests/unit/test_openxps_handler.cpp` (create), `tests/unit/test_xps_page_sizer.cpp`, `tests/unit/test_strip_helpers.cpp` (modify) | tests (§5.2) |
| `src/ui/detail/EffectiveLayout.hpp`, `src/ui/MainWindow.cpp`, `scripts/smoke-test.ps1` (modify) | strip and drag and drop (§3.3, §5.3) |
| `installer/litepdf.iss`, `README.md`, `CHANGELOG.md`, `cmake/ImportMuPDF.cmake` (comment only) (modify) | §3.4, §3.5 |

## Task 1: Build setup and the OpenXPS fixture

**Files:**
- Modify: `scripts/generate-xps-sizing-fixture.py` (module docstring :1-48, constants :64-81, `main` :393-401)
- Create: `tests/fixtures/oxps-sizing.oxps`

**Interfaces:**
- Produces: `tests/fixtures/oxps-sizing.oxps` (constants in Global Constraints), and in the generator `OXPS_NAME = "oxps-sizing.oxps"`, `make_oxps() -> bytes`, `check_oxps(blob: bytes) -> None`.

- [ ] **Step 1: Junction MuPDF and build the baseline.** From PowerShell at the worktree root: remove the **empty directory** (not yet a junction, so the `cmd /c rmdir` rule for junctions does not apply) with `Remove-Item third_party\mupdf` (alone, no flags; it fails safely if not empty), then `cmd /c mklink /J third_party\mupdf C:\Users\User\projects\litepdf\third_party\mupdf`. `build/` is already configured for this worktree (`CMAKE_HOME_DIRECTORY` = the worktree, Catch2 from `build\_deps`). Build `litepdf_unit_tests`, then run the full suite serially. Expected: all pass; record the count from `& "<BuildTools>\ctest.exe" --test-dir build -C Release -N` (if `mupdf_ext` fails once with MSB8066, re-run `--target mupdf_ext`, then the full build).

- [ ] **Step 2: Add `make_oxps()` and `check_oxps()`** per spec §5.1. Package (entry order): `_rels/.rels`, `FixedDocumentSequence.fdseq`, `Documents/1/FixedDocument.fdoc`, `Documents/1/Pages/1.fpage` .. `3.fpage`, `Documents/1/Metadata/Page1_Thumbnail.JPG` (stored). `_rels/.rels` holds two `Relationship`s with **relative** Targets: `R0` start part → `FixedDocumentSequence.fdseq`, `R1` thumbnail → `Documents/1/Metadata/Page1_Thumbnail.JPG`. fdseq, fdoc and every FixedPage use the OpenXPS namespace; each FixedPage root is `<FixedPage Width=".." Height=".." xmlns="http://schemas.openxps.org/oxps/v1.0" xml:lang="und">` with one `<Path Data="M 10,10 L 90,10 90,90 10,90 Z" Fill="#FF000000"/>` and no `Glyphs`. The thumbnail is a hard-coded bytes literal of a valid baseline JPEG (any 1 x 1 or 8 x 8 image; generate once with any encoder and paste the bytes). **Every entry carries a data descriptor** (Review Focus 1): write the zip through a `BytesIO` subclass whose `seek()` and `tell()` raise `OSError` (zipfile ignores `seekable()`; it switches to data descriptors only when `tell()`/`seek()` raise — measured on this machine's Python: flag `0x8`, zero local sizes), keeping the written bytes in the underlying buffer. Same `ZIP_DATE_TIME` as the other fixtures.
  `check_oxps` asserts: rels holds exactly the two types above with relative Targets; every `.fpage`, the fdoc and the fdseq carry the OpenXPS namespace; the three root sizes; no `Glyphs` anywhere; the JPG is the only entry whose extension is in MuPDF's `cbz_ext_list` (mucbz.c:30-52, verbatim: `.bmp .gif .hdp .j2k .jb2 .jbig2 .jp2 .jpeg .jpg .jpx .jxr .pam .pbm .pgm .pkm .png .pnm .ppm .tif .tiff .wdp`, case-insensitive) and starts `FF D8`, ends `FF D9`; flag bit 3 is set on every entry in the central directory, and every local header has flag bit 3 and zero CRC-32, compressed and uncompressed size fields (the existing `central_records` / `local_fields` helpers read them). `main()` also writes `OXPS_NAME`; update the module docstring's file list.

- [ ] **Step 3: Generate.** `python -I scripts/generate-xps-sizing-fixture.py`. Expected: three lines, the new one `...oxps-sizing.oxps: <n> bytes, 3 pages`. Then `git status --short tests/fixtures`: only `?? tests/fixtures/oxps-sizing.oxps`. If `xps-sizing.xps` or `xps-escaped-name.xps` show as modified, `git checkout -- tests/fixtures/xps-sizing.xps tests/fixtures/xps-escaped-name.xps` (spec §5.1).

- [ ] **Step 4: Prove the fixture reproduces the bug.** Build `litepdf-cli`, then copy the fixture to `$env:TEMP\oxps-probe.xps` and run `.\build\Release\litepdf-cli.exe $env:TEMP\oxps-probe.xps --bench-page-sizes`. Expected: `pages=1` (the CBZ thumbnail) — today's binary, no handler. And on the `.oxps` name: `Open error: 1` (UnsupportedFormat). Delete the temp copy.

- [ ] **Step 5: Commit** — `git add scripts/generate-xps-sizing-fixture.py tests/fixtures/oxps-sizing.oxps`; `test(fixtures): OpenXPS fixture with an MXDW-style thumbnail and data descriptors (#246)`.

## Task 2: The OpenXPS handler

**Files:**
- Create: `src/core/detail/OpenXpsHandler.hpp`, `src/core/OpenXpsHandler.cpp`
- Create: `tests/unit/test_openxps_handler.cpp`
- Modify: `CMakeLists.txt:65` (add `src/core/OpenXpsHandler.cpp      # #246` after `XpsPageSizer.cpp`), `tests/CMakeLists.txt:33` (add `unit/test_openxps_handler.cpp        # #246`)

**Interfaces:**
- Consumes: Task 1's fixture.
- Produces (namespace `litepdf::core::detail`, header comment text from spec §3.1):
  - `const fz_document_handler* openxps_handler() noexcept;`
  - `void register_openxps_handler(fz_context* ctx);`

- [ ] **Step 1: Write the failing tests** in `tests/unit/test_openxps_handler.cpp` and add `unit/test_openxps_handler.cpp        # #246` to `tests/CMakeLists.txt` after line 33 (the core `CMakeLists.txt` line is added in Step 3, with the source). Tags `[core][xps][oxps]`. Every test context is created with `fz_new_context` + `fz_register_document_handlers` + `register_openxps_handler`, except item 1's context A. A local helper opens a file as an `fz_stream*` with `fz_open_file` on its own context and calls `openxps_handler()->recognize_content(ctx, openxps_handler(), stm, nullptr, &state, &free_state)`; small zips are written to a temp dir by a helper using MuPDF's `fz_new_zip_writer` / `fz_write_zip_entry` / `fz_close_zip_writer` / `fz_drop_zip_writer` (archive.h:337-369)):
  - `OpenXPS: MuPDF alone opens the fixture as one page, the handler as three` (spec §5.2 item 1) — context A: `fz_new_context` + `fz_register_document_handlers`, `fz_open_document(fixture)`, `fz_count_pages == 1`. Context B: same plus `register_openxps_handler(ctxB)`: `fz_count_pages == 3`, and `fz_bound_page` of page 2 is 480 x 360.
  - `OpenXPS: recognize_content scores the OpenXPS rel type only` (item 9) — fixture → 100; `tests/fixtures/xps-sizing.xps` → 0; `tests/fixtures/annot.pdf` (not a zip) → 0; a zip with one entry `a.txt` and no rels → 0 (Review Focus 5); a zip whose only rels entry is named `\_rels\.rels` (leading backslash, C literal `"\\_rels\\.rels"`) holding the OpenXPS start-part relationship → 100 (Review Focus 4). `state` / `free_state` come back null in every case.
  - `OpenXPS: malformed rels throws a syntax error from the recognizer` (item 9) — zip whose `_rels/.rels` is `<Relationships><Relationship Type="x"></Relationships>`: inside the test's own `fz_try`, `recognize_content` throws; in `fz_catch`, `fz_caught(ctx) == FZ_ERROR_SYNTAX` is read before `fz_convert_error(ctx, nullptr)`; afterwards the same context (which has both handler sets) opens the fixture with `fz_open_document` and counts 3 pages (no leaked error state).

- [ ] **Step 2: Run** `"[oxps]"`. Expected: build fails (`OpenXpsHandler.hpp` missing).

- [ ] **Step 3: Implement** per spec §3.1, and add `src/core/OpenXpsHandler.cpp      # #246` to `CMakeLists.txt` after line 65: the static handler table (`recognize` null, `open`, extensions `{"oxps", "xps", nullptr}`, mimetypes `{nullptr}`, `recognize_content`, `wants_dir`/`wants_file` 0, `fin` null); `openxps_recognize_content` exactly steps 1-5 of §3.1 with the hygiene paragraph (score in a `fz_var` int returned after `fz_catch`; no-archive skips the parse by `if`); `openxps_open` returns `xps_document_handler.open(ctx, &xps_document_handler, file, accel, dir, nullptr)`; `register_openxps_handler` calls `fz_register_document_handler(ctx, openxps_handler())`. File comment: #246 and the upstream fix 86e35f2a4. The retirement note of §3.5 goes in the comment directly above the `register_openxps_handler` definition (and its declaration in the header): when MuPDF carries 86e35f2a4, drop this file, its call in `Document::Impl`, and test item 1's "MuPDF alone" half.

- [ ] **Step 4: Run** `"[oxps]"`. Expected: the three cases pass. Then `& "<BuildTools>\ctest.exe" --test-dir build -C Release -N -R OpenXPS` lists the three cases (spec §5.2).

- [ ] **Step 5: Commit** — `git add src/core/detail/OpenXpsHandler.hpp src/core/OpenXpsHandler.cpp tests/unit/test_openxps_handler.cpp CMakeLists.txt tests/CMakeLists.txt`; `feat(core): an OpenXPS document handler that delegates to MuPDF's XPS reader (#246)`.

- [ ] **Step 6: Mutation check** (`mutation-test-hygiene`): change the rel-type string in `OpenXpsHandler.cpp` to the Microsoft type, build, run `"[oxps]"` — expected: the "three pages" and "scores" cases fail. Restore with `git checkout -- src/core/OpenXpsHandler.cpp`, rebuild, re-run: pass; `git status` clean.

## Task 3: Document opens OpenXPS

**Files:**
- Modify: `src/core/Document.cpp` (`Impl()` :138-142; `kAllowedExts` :190-192; PK branch :206; `is_xps_path` :245-251 and its comment)
- Modify: `tests/unit/test_xps_page_sizer.cpp` (`OwnDocument` ctor :89-100, its registration at :97; new case)
- Test: `tests/unit/test_openxps_handler.cpp`

**Interfaces:**
- Consumes: Task 2's `register_openxps_handler`, Task 1's fixture.
- Produces: no new API. `Document::open` accepts `.oxps`; `Document::read_ahead_page_sizes()` returns true on its first call for an OpenXPS file.

- [ ] **Step 1: Write the failing tests** in `test_openxps_handler.cpp` (each copies the fixture to a temp name as needed; temp files removed at scope end):
  - `OpenXPS: Document opens the .oxps fixture with its three pages` (item 2) — `open` returns no error; `page_count() == 3`; `page_size(0..2)` bitwise equal to 300 x 225, 612 x 792, 480 x 360; `read_ahead_page_sizes()` true.
  - `OpenXPS: renamed .xps opens the same way` (item 3) — same assertions on a `.xps` copy.
  - `OpenXPS: renamed .cbz stays a one-page CBZ` (item 4, regression control) — `page_count() == 1`.
  - `OpenXPS: a Microsoft-type XPS is unchanged, also named .oxps` (item 5 + Review Focus 2) — `xps-sizing.xps` and a copy named `ms.oxps`: both 16 pages, page 0 equal between them.
  - `OpenXPS: upper-case extension and the zip check` (item 8) — a copy named `X.OXPS` opens with 3 pages; a file `bad.oxps` holding the bytes `%PDF-1.4\n` gives `OpenError::UnsupportedFormat`.
  - `OpenXPS: a CJK folder` (Review Focus 3) — copy into `temp / L"litepdf-oxps-\u6e2c\u8a66" / L"\u6587\u4ef6.oxps"`: 3 pages, `read_ahead_page_sizes()` true.
  - `OpenXPS: a render worker draws the third page` (item 7) — `RenderEngine engine(doc, 1)`; `engine.submit({2, 0, 1.0f, cb})` as in `test_render_engine_output.cpp:34-60`; within 5 s the callback gets a non-null pixmap whose width > height (480 x 360 page).
  In `test_xps_page_sizer.cpp`: `OwnDocument`'s ctor calls `detail::register_openxps_handler(ctx)` right after `fz_register_document_handlers(ctx)` (include `core/detail/OpenXpsHandler.hpp`), and a new case `XpsPageSizer: an OpenXPS file takes the direct route` (item 6 + Review Focus 1) — `OwnDocument own(utf8_of(oxps fixture))`, `own.sizer(3)` non-null, `prepare_all()` true, every page `Route::Direct` and bitwise equal to `loaded_size(own, i, &threw)` with `threw` false.

- [ ] **Step 2: Run** `"[oxps]"` and `"[xps]"`. Expected: the `.oxps`, renamed-`.xps`, upper-case, CJK, Microsoft-type-as-`.oxps` and render cases fail (`.oxps` → `UnsupportedFormat`; renamed `.xps` → 1 page). These pass already and that is expected: the `.cbz` regression control, the Microsoft-type `.xps` half of item 5, the `bad.oxps` → `UnsupportedFormat` half of item 8, and the `XpsPageSizer` OpenXPS case (its harness registers the handler; it guards the sizer, not `Document`).

- [ ] **Step 3: Implement** per spec §3.2/§3.3: `register_openxps_handler(ctx)` after `fz_register_document_handlers(ctx)` in `Impl()`; `L".oxps"` in `kAllowedExts`; `.oxps` in the zip-magic branch; `is_xps_path` true for `.xps` and `.oxps` (comment: "...is .xps or .oxps (OpenXPS, #246), in any case").

- [ ] **Step 4: Run** `"[oxps]"`, `"[xps]"`, `"[formats]"`, then the full suite serially. Expected: all pass; count = Task 1's + the new cases.

- [ ] **Step 5: Commit** — `git add src/core/Document.cpp tests/unit/test_openxps_handler.cpp tests/unit/test_xps_page_sizer.cpp`; `feat(core): open OpenXPS (.oxps) as XPS (#246)`.

- [ ] **Step 6: Mutation checks:** (a) remove `.oxps` from `is_xps_path` → the `.oxps` Document case fails on `read_ahead_page_sizes()`; (b) remove the `register_openxps_handler` call → the renamed-`.xps`, render and CJK cases fail. Restore each with `git checkout -- src/core/Document.cpp`, rebuild, re-run: pass; `git status` clean.

## Task 4: Real-file acceptance and the strip

**Files:**
- Modify: `src/ui/detail/EffectiveLayout.hpp:72-80` (comment + `.oxps`), `src/ui/MainWindow.cpp:1503-1509` (drag and drop)
- Modify: `tests/unit/test_strip_helpers.cpp:98-114`
- Modify: `scripts/smoke-test.ps1` (after row 0c, :897-907)

**Interfaces:**
- Consumes: Task 3's `Document` behaviour; `litepdf-cli`.
- Produces: **the gate outcome, PASS or MISS**, which Tasks 5 and 6 consume; `strip_format_ok` true for `.oxps` only on PASS.

- [ ] **Step 1: Measure the real file** (spec §6). Build `litepdf-cli`. `C:\Users\User\Documents\test.oxps` (not committed). For each cold reading make a genuinely cold copy, `robocopy /J C:\Users\User\Documents <scratch>\cold<k> test.oxps` (k = 1..3, a fresh directory each time), and time that copy, pinned to the P-cores through cmd (PowerShell's `start` is `Start-Process`): `cmd /c start "" /b /wait /affinity FFFF .\build\Release\litepdf-cli.exe <scratch>\cold<k>\test.oxps --bench-page-sizes --iterations 1` (`--iterations 1`: the default is 9 samples, cli_args.cpp:71, and every sample after the first reads a warm cache). The reading is the line's `median_ms` (with one sample it equals `max_ms`). Then one warm run on `cold3` the same way. Expected: `pages=1004`, every cold reading <= 100 ms (`reference_litepdf_bench_machine_noise`). Record all four readings for the PR body; delete the copies. **On a MISS: report to the controller and follow the miss branch below**, then the controller files the follow-up issue the spec names (title: `OpenXPS from Microsoft XPS Document Writer misses the continuous-scroll sizing gate (<cold ms> cold on 1,004 pages)`, body: the four readings and that renamed `.xps` stays in the strip).
  - PASS → Steps 2-5 as written.
  - MISS → skip Step 2 and the `strip_format_ok` half of Step 3 (drag and drop is still done: spec §3.3 does not depend on the gate); Step 4's row 0d launches with `Start-StripLaunch -Fixture $oxpsFixture -Step "OpenXPS paged" -Paged` and skips the Continuous Scroll menu check, keeping the End → page box `3` check; Step 5's commit title is `feat(ui): drag and drop accepts OpenXPS (#246)`.

- [ ] **Step 2: Write the failing test.** In `EffectiveLayout: strip_format_ok accepts the measured formats` add `CHECK(strip_format_ok(std::filesystem::path("g.oxps"), 1)); CHECK(strip_format_ok(std::filesystem::path("g.OXPS"), 1));` with the comment `// OpenXPS passes since #246: the same XPS reader and sizer.` Run `"EffectiveLayout: strip_format_ok accepts the measured formats"`. Expected: fails.

- [ ] **Step 3: Implement.** `strip_format_ok`: `|| extension_is(ext, ".oxps")`, and the comment above it gains the #246 line. Drag and drop (`MainWindow.cpp:1503-1509`): accept `ext == L".oxps"`; the comment lists `.oxps`; the message text is unchanged. Run the strip test and the full suite. Expected: pass.

- [ ] **Step 4: Smoke row 0d** after row 0c, same shape: `$oxpsFixture = Join-Path $repoRoot "tests/fixtures/oxps-sizing.oxps"`, `Start-StripLaunch -Fixture $oxpsFixture -Step "OpenXPS in the strip"`, the same `Read-MenuState -Ids @("40066")` check, then `& $uxProbe canvas-key 0x23 | Out-Null` and `$st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "3" }`; throw `"OpenXPS in the strip: expected page box 3 after End: $(Format-StripState $st)"` unless `$st.pb.text -eq "3"`; `Stop-LitePDF`; `Write-Host "[OK] continuous strip: an OpenXPS document opens in the strip with all three pages"`. Build `litepdf` first, then run the smoke script wrapped as Global Constraints say. Expected: row 0d `[OK]` and the script ends green.

- [ ] **Step 5: Commit** — `git add src/ui/detail/EffectiveLayout.hpp src/ui/MainWindow.cpp tests/unit/test_strip_helpers.cpp scripts/smoke-test.ps1`; `feat(ui): OpenXPS joins continuous scroll and drag and drop (#246)` (MISS: the title in Step 1's miss branch).

## Task 5: Installer, documents, retirement note

**Files:**
- Modify: `installer/litepdf.iss` (:62, after :94, after :101)
- Modify: `README.md` (:18, :41), `CHANGELOG.md` (`[Unreleased]`)
- Modify: `cmake/ImportMuPDF.cmake` (comment above `_LITEPDF_XPS_SIZER_SHA256_1272`, :286-293)

**Interfaces:**
- Consumes: Task 4's gate outcome (PASS or MISS).
- Produces: nothing other tasks use.

- [ ] **Step 1: Installer** per spec §3.4: task description `關聯 .epub / .cbz / .xps / .oxps`; `Root: HKA; Subkey: "Software\Classes\.oxps\OpenWithProgids"; ValueType: string; ValueName: "LitePDF.xps"; ValueData: ""; Flags: uninsdeletevalue; Tasks: assocothers` after the `.xps` line; `Root: HKA; Subkey: "Software\LitePDF\Capabilities\FileAssociations"; ValueType: string; ValueName: ".oxps"; ValueData: "LitePDF.xps"; Tasks: assocothers` after line 101 (copy that line's flags). Check: the first three bytes are still `EF BB BF` (`Format-Hex installer\litepdf.iss | Select-Object -First 1`).

- [ ] **Step 2: README and CHANGELOG.** README :18 association list gains `.oxps`; on PASS only, :41 `XPS since #227` becomes `XPS since #227, OpenXPS (.oxps) since #246` (on MISS :41 is unchanged). CHANGELOG `[Unreleased]` gains `### Fixed` **after** `### Changed` (Keep a Changelog 1.1.0 order Added, Changed, …, Fixed; as in `[1.9.0]`, CHANGELOG.md:31/39/78) with one entry, spec §3.4's wording: OpenXPS files, which Microsoft XPS Document Writer saves by default as `.oxps`, now open with all their pages, instead of being refused or, renamed to `.xps`, showing only a thumbnail as a one-page comic (#246).

- [ ] **Step 3: Retirement note** (spec §3.5): in `ImportMuPDF.cmake`, as a `#` comment line directly above the `"source/xps/xps-doc.c|..."` entry (line 295, inside the `set(...)`), add: `xps-doc.c also gates #246's OpenXPS handler (src/core/OpenXpsHandler.cpp): a MuPDF that carries upstream 86e35f2a4 recognises OpenXPS itself; drop the handler then.` Reconfigure (`& $cmake -S . -B build`) — expected: no FATAL (a comment does not change the hashed files).

- [ ] **Step 4: Commit** — `git add installer/litepdf.iss README.md CHANGELOG.md cmake/ImportMuPDF.cmake`; `docs: OpenXPS in the installer association, README and CHANGELOG (#246)`.

## Task 6: Final verification

**Files:** none changed unless a step fails.

**Interfaces:**
- Consumes: everything above.

- [ ] **Step 1: Full suite** serially from PowerShell after a full build (`litepdf_unit_tests`, `litepdf`, `litepdf-cli`). Expected: all pass, count = Task 1's baseline + the new cases (state both numbers).

- [ ] **Step 2: GUI acceptance on the real file** (spec §6), wrapped as Global Constraints say: open `C:\Users\User\Documents\test.oxps` in `build\Release\litepdf.exe` from the command line: continuous scroll on, End reaches page 1004. Then drag and drop the same file onto the window (Review Focus 5): a second tab, same result. Then a copy renamed `.xps`: the same. (Task 4 MISS: `.oxps` in paged mode with 1,004 pages.)

- [ ] **Step 3: Junction teardown is NOT done here** — it stays until the branch merges (later fixes need it). Record in the PR body that the main checkout's MuPDF libs were rebuilt through the junction and must be rebuilt from the main checkout after merge (`reference_litepdf_build_test_commands`).
