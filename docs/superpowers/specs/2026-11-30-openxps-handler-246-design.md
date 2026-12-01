# OpenXPS (.oxps) opens as XPS: a litepdf-side document handler (#246)

- Issue: https://github.com/jeffchen1981-fu/litepdf/issues/246
- Date: 2026-11-30
- Base: origin/main 5cdb1dc (#227 / PR #245 merged, unreleased)
- **Amended 2026-12-01 (section 9): MuPDF 1.28.7 (#249, 150eaee) recognises
  OpenXPS itself, so the handler of sections 3.1, 3.2 and 3.5 was retired
  before shipping. What ships is the `.oxps` plumbing of sections 3.3 and 3.4,
  the fixture and the tests, as section 9 lists.**

## 1. Problem

Microsoft XPS Document Writer (MXDW) saves OpenXPS by default: a `.oxps` package
whose `_rels/.rels` names the start part with the relationship type
`http://schemas.openxps.org/oxps/v1.0/fixedrepresentation`, and whose pages use
the namespace `http://schemas.openxps.org/oxps/v1.0`. MXDW also writes one JPG
thumbnail, `Documents/1/Metadata/Page1_Thumbnail.JPG`, referenced from
`_rels/.rels`. litepdf shows none of the pages:

- **As `.oxps`**, `looks_like_supported_document` refuses it:
  `kAllowedExts` (src/core/Document.cpp:190) lists `.xps` only.
- **Renamed to `.xps`**, it opens as a one-page CBZ whose page is the thumbnail.

Cause, read in MuPDF 1.27.2 (`third_party/mupdf`):

- `fz_open_document` picks the handler with the best score
  (`do_recognize_document_stream_and_dir_content`, source/fitz/document.c
  ~227-350). A handler that recognises the content and matches the extension
  scores 100 + content score; one that matches only the extension scores 1.
- `xps_recognize_doc_content` (source/xps/xps-doc.c:525-604) looks only for the
  Microsoft type `http://schemas.microsoft.com/xps/2005/06/fixedrepresentation`
  (lines 561 and 583). OpenXPS content scores 0, so the XPS handler gets 1.
- `cbz_recognize_doc_content` (source/cbz/mucbz.c:333-376) scores 25 for any
  archive holding an entry whose extension is an image extension (case
  insensitive), so CBZ wins.
- The XPS reader itself accepts both start-part types
  (`xps_read_and_process_metadata_part`, xps-doc.c:248). Only the recognizer
  misses OpenXPS. No other OpenXPS-specific comparison exists in
  `source/xps`: the `*_OXPS` defines are used only at xps-doc.c:248 and :253,
  and the only other `schemas` strings are the recognizer's two Microsoft-type
  literals (:561, :583).

Upstream MuPDF master fixed the recognizer in 86e35f2a4 (Bug 708791,
2025-12-15), which is not on `origin/1.27.x` and in no tag.

## 2. Goals and non-goals

Goals:

1. An OpenXPS package opens as XPS with all its pages, named `.oxps` or `.xps`,
   through every open path: the tab's `Document`, the render workers, the
   search session, print and `litepdf-cli` (all three `fz_open_document` sites
   use contexts cloned from the one root whose handler list is shared,
   src/core/MuPDFRoot.cpp, source/fitz/context.c:336).
2. `.oxps` is accepted everywhere `.xps` is: the open allowlist, the XPS page
   sizer (#227), continuous scroll (`strip_format_ok`), drag and drop, and the
   installer's file association.
3. MuPDF's source is not modified, and MuPDF's choice of handler for every
   other file is unchanged.

Non-goals:

- OpenXPS whose `_rels/.rels` is split into interleaved pieces
  (`_rels/.rels/[0].piece`, ...). MXDW writes one entry (checked on a
  1,004-page MXDW file: 2,019 entries, one `_rels/.rels`, no `.piece`
  entries). Upstream's fix covers pieces; ours does not.
- The File > Open dialog filter. It is `PDF files (*.pdf)` and `All files`
  (src/ui/MainWindow.cpp:1973) and lists no other format today.
- `.oxps` files whose content is not OpenXPS. They are recognised by content as
  today (an MS-type XPS named `.oxps` already opens as XPS: `xps_extensions`
  lists `oxps`).

## 3. Design

### 3.1 The handler

New files `src/core/detail/OpenXpsHandler.hpp` and
`src/core/OpenXpsHandler.cpp`, the `.cpp` added to `litepdf_core` in
CMakeLists.txt next to `src/core/XpsPageSizer.cpp` (line 65), exposing two
functions:

```cpp
namespace litepdf::core::detail {
// litepdf's OpenXPS document handler (#246). Exposed so tests can call its
// recognize_content directly.
const fz_document_handler* openxps_handler() noexcept;

// Registers openxps_handler() on `ctx`'s handler list. Call once per root
// context, after fz_register_document_handlers. Like
// fz_register_document_handler it fz_throws when the list is full; at a call
// site with no fz_try (Document::Impl's constructor) MuPDF then ends the
// process, as it would for fz_register_document_handlers there.
void register_openxps_handler(fz_context* ctx);
}
```

The `.cpp` defines a static `fz_document_handler`:

| Field | Value |
|---|---|
| `recognize` | `nullptr` |
| `open` | `openxps_open` |
| `extensions` | `{"oxps", "xps", nullptr}` |
| `mimetypes` | `{nullptr}` |
| `recognize_content` | `openxps_recognize_content` |
| `wants_dir`, `wants_file` | 0 |
| `fin` | `nullptr` |

`openxps_recognize_content(ctx, handler, stream, dir, state, free_state)`:

1. Set `*state` / `*free_state` to null when given.
2. Open the archive the way `xps_recognize_doc_content` does:
   `fz_keep_archive(ctx, dir)` when `stream` is null, else
   `fz_try_open_archive_with_stream(ctx, stream)`; no archive → 0.
3. `fz_try_parse_xml_archive_entry(ctx, arch, "/_rels/.rels", 0)`, then
   `"\\_rels\\.rels"` when that returns null (the same two names MuPDF tries).
4. Return 100 when `fz_xml_find_dfs(xml, "Relationship", "Type",
   "http://schemas.openxps.org/oxps/v1.0/fixedrepresentation")` finds a node,
   else 0. The Microsoft type is left to MuPDF's own handler, so for a
   Microsoft-type package this handler scores 1 (extension only) and MuPDF's
   scores 200, as today.
5. Drop the xml and the archive in `fz_always`; `fz_rethrow` in `fz_catch`
   (MuPDF's caller turns an `FZ_ERROR_FORMAT` into score 0, document.c ~297).

`openxps_open(ctx, handler, file, accel, dir, state)` returns
`xps_document_handler.open(ctx, &xps_document_handler, file, accel, dir, nullptr)`.
`xps_document_handler` is MuPDF's non-static global (xps-doc.c:615), declared
in litepdf as `extern "C" fz_document_handler xps_document_handler;` (MuPDF
declares it the same way in source/fitz/document-all.c:26; it has no public
header). The document it returns is MuPDF's `xps_document`, so
`XpsPageSizer::create`'s guard `doc->load_page == xps_load_page`
(src/core/XpsPageSizer.cpp ~398) holds and the #227 sizer applies unchanged.

Resulting scores for an OpenXPS package with a thumbnail:

| Name | litepdf OpenXPS | MuPDF XPS | CBZ | Winner |
|---|---|---|---|---|
| `x.oxps` | 100 + 100 = 200 | 1 | 25 | OpenXPS → XPS document |
| `x.xps` | 200 | 1 | 25 | OpenXPS → XPS document |
| `x.cbz` | 100 (content, no ext) | 0 | 100 + 25 = 125 | CBZ (unchanged) |

Ties go to the handler registered first (`best_score < score`,
document.c ~339), which is MuPDF's. Ties at 1 already happen today for a
`.xps` / `.oxps` zip neither handler recognises (no rels, no image), and
MuPDF's handler keeps it, as now. A tie at 200 arises only after a MuPDF bump
that carries 86e35f2a4, where either handler opens the same `xps_document`.

**C++ hygiene (#179).** Both callbacks run inside MuPDF's `fz_try` and may be
left by `longjmp`: they hold no C++ object with a destructor and call nothing
that throws a C++ exception; their bodies use only MuPDF C calls and raw
pointers. No `fz_try` / `fz_always` body is left by `return`, `break` or
`continue` (the convention stated at src/core/XpsPageSizer.cpp:26-31): the
no-archive case of step 2 sets `arch` to null and the body skips steps 3-4 by
an `if`, and the score is returned after `fz_catch`. `fz_var` marks `arch`,
`xml` and the score (assigned in `fz_try`, read after it; #178's rule).

### 3.2 Registration

`Document::Impl::Impl()` (src/core/Document.cpp ~139) calls
`detail::register_openxps_handler(ctx)` right after
`fz_register_document_handlers(ctx)`. That is the only handler registration in
litepdf, and the render engine and search session clone their contexts from
this root, so they inherit it. `fz_register_document_handlers` registers well
under `FZ_DOCUMENT_HANDLER_MAX` (32), so the extra handler fits.

### 3.3 Extension lists

| Site | Change |
|---|---|
| `kAllowedExts`, src/core/Document.cpp:190 | add `L".oxps"` |
| PK magic check, Document.cpp:206 | add `.oxps` to the zip-magic branch |
| `is_xps_path`, Document.cpp:246 | true for `.xps` and `.oxps` (rename not needed; comment updated) |
| `strip_format_ok`, src/ui/detail/EffectiveLayout.hpp:79 | add `extension_is(ext, ".oxps")` |
| Drag and drop, src/ui/MainWindow.cpp:1503-1517 | accept `.oxps`; message "PDF/ePub/CBZ/XPS" unchanged (OpenXPS is XPS) |

MRU, session restore and command-line open have no extension gate of their
own; they go through `looks_like_supported_document`.

### 3.4 Installer and documents

- installer/litepdf.iss: the `assocothers` task description (line 62) becomes
  `關聯 .epub / .cbz / .xps / .oxps`; `.oxps` gets
  `Software\Classes\.oxps\OpenWithProgids` → `LitePDF.xps` (the existing
  ProgID; no new ProgID) and a `Capabilities\FileAssociations` value `.oxps` →
  `LitePDF.xps` (next to line 101). The file is UTF-8 with BOM
  (reference_litepdf_installer_encoding_gotchas): edit in place, keep the BOM.
- README.md: the association line (18) gains `.oxps`; the continuous-scroll
  line (41) says XPS "and OpenXPS" since #227 / #246.
- CHANGELOG.md `[Unreleased]` → `### Fixed`: one entry, user-facing: OpenXPS
  files, which Microsoft XPS Document Writer saves by default as `.oxps`, now
  open with all their pages, instead of being refused or, renamed to `.xps`,
  showing only a thumbnail as a one-page comic (#246).
- No About box, `--version`, notice or licence change: MuPDF is not modified.

### 3.5 Retirement

When MuPDF is bumped to a version that contains 86e35f2a4, MuPDF recognises
OpenXPS itself and this handler is redundant (it then ties at 200 and loses
the tie to MuPDF's handler, §3.1). The bump cannot slip past it unseen:
xps-doc.c is in #227's hash list (cmake/ImportMuPDF.cmake:295), so the
configure stops and the bump re-checks that file. A comment at the hash list
entry and at `register_openxps_handler` names this handler as one more thing
to re-check (drop it, its call, and its test cases' "without the handler"
control).

## 4. Error handling

- Recognition failures behave as MuPDF's: a format error from a damaged zip
  scores 0 (caught by MuPDF's caller); any other error propagates out of
  `fz_open_document` exactly as from MuPDF's own recognizers, and `Document`
  reports it through its existing open-error path.
- `register_openxps_handler` can throw only when the handler list is full,
  which cannot happen with MuPDF's built-in set (7 handlers under litepdf's
  pruned config.h, limit 32). If it ever did, the throw at
  `Document::Impl`'s constructor finds no `fz_try` and MuPDF ends the process
  (source/fitz/error.c:208-224), exactly as a failing
  `fz_register_document_handlers` on the line before it would today.
- A `_rels/.rels` that is not well-formed XML makes `fz_parse_xml` throw
  `FZ_ERROR_SYNTAX`, which `fz_open_document` re-throws (it swallows only
  `FZ_ERROR_FORMAT`, document.c:303). MuPDF's own XPS recognizer parses the
  same entry first and throws the same way, so the open fails as it does
  today, and litepdf's recognizer is not reached on the production handler
  list.
- Opening is MuPDF's XPS code unchanged, with its existing errors.

## 5. Testing

### 5.1 Fixture

`scripts/generate-xps-sizing-fixture.py` gains `make_oxps()` / `check_oxps()`
and writes `tests/fixtures/oxps-sizing.oxps`, deterministic like the existing
two fixtures (fixed `ZIP_DATE_TIME`, fixed entry order):

- `_rels/.rels`: the OpenXPS start-part relationship to
  `FixedDocumentSequence.fdseq`, and a thumbnail relationship
  (`http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail`)
  to `Documents/1/Metadata/Page1_Thumbnail.JPG`, with relative Targets as
  MXDW writes them.
- `FixedDocumentSequence.fdseq`, `Documents/1/FixedDocument.fdoc` and three
  FixedPages, all in the namespace `http://schemas.openxps.org/oxps/v1.0`;
  each FixedPage root carries `xml:lang="und"` (as MXDW's). Root Width x
  Height, in XPS units of 1/96 inch: 400 x 300, 816 x 1056, 640 x 480, which
  `Document::page_size` reports in points (x 72/96) as 300 x 225, 612 x 792,
  480 x 360. Each page holds one filled `Path` (so a render draws something)
  and no `Glyphs`, so the fixture has no text.
- `Documents/1/Metadata/Page1_Thumbnail.JPG`: a small valid baseline JPEG,
  hard-coded bytes (upper-case extension, as MXDW's), stored.
- `check_oxps` asserts the rels content, the namespace on every page, and that
  the thumbnail is the package's only image entry.
- `main()` writes all three fixtures. The two existing ones are byte-identical
  only under the same zlib (the generator's docstring, lines 41-47): after
  running it, `git status` must show `xps-sizing.xps` and
  `xps-escaped-name.xps` unchanged; if this Python's zlib changed them,
  restore them with `git checkout --` and commit only the new fixture.

### 5.2 Unit tests

New file `tests/unit/test_openxps_handler.cpp`, registered in
tests/CMakeLists.txt's `target_sources(litepdf_unit_tests PRIVATE ...)` next
to `unit/test_xps_page_sizer.cpp` (line 33); tags `[core][xps][oxps]`, ASCII
names prefixed `OpenXPS:` (reference_litepdf_ctest_ascii_test_names).
`ctest -N -C Release -R OpenXPS` must list its cases. Items 4 and 5 are
regression controls: they pass without the handler by design, and guard
against the handler taking files it must leave alone.

1. **Reproduces the bug without the handler.** A fresh `fz_context` with only
   `fz_register_document_handlers`: the fixture opens with 1 page. Then on a
   second fresh context with `register_openxps_handler` added: 3 pages. This is
   the permanent mutation control: it fails if the fixture stops carrying the
   CBZ-wins condition or if the handler stops winning.
2. **`.oxps` through `Document`.** `Document::open` on the fixture succeeds;
   `page_count() == 3`; `page_size(i)` equals the point sizes of §5.1
   (300 x 225, 612 x 792, 480 x 360); `read_ahead_page_sizes()` returns true
   (it reaches `XpsPageSizer` only when `is_xps_path` accepts `.oxps`,
   Document.cpp:780-798, so this fails if the §3.3 `is_xps_path` change is
   missing). The same for item 3's renamed `.xps`.
3. **Renamed `.xps`.** The same bytes copied to a temp `x.xps`: 3 pages, same
   sizes.
4. **Renamed `.cbz` stays CBZ.** The same bytes copied to a temp `x.cbz`: 1
   page. Shows the handler does not override content recognition (§3.1 table).
5. **Microsoft-type XPS unchanged.** `tests/fixtures/xps-sizing.xps` still
   opens with its 16 pages and sizes (existing table).
6. **Sizer applies.** This case lives in tests/unit/test_xps_page_sizer.cpp.
   Its harness `OwnDocument` (that file's anonymous namespace, ~line 90) calls
   `detail::register_openxps_handler(ctx)` right after
   `fz_register_document_handlers(ctx)`, as production does (harmless for the
   Microsoft-type fixtures: §3.1 table). On the fixture, `XpsPageSizer` is
   created (the guard holds) and after `prepare_all` every page takes the
   direct route with sizes bit-equal to `fz_load_page` + `fz_bound_page`.
7. **Render worker.** A `RenderEngine` on the fixture renders page index 2
   successfully (a worker that opened a one-page CBZ would fail the index).
   Search has no separate oracle, a deliberate omission: `SearchSession`
   (`DocumentShare::Own`) opens the file by name on a context cloned from the
   same root (SearchSession.cpp:144), the mechanism this item covers for the
   render workers, and the only observable a search exposes is hits, which
   need text, which XPS Glyphs give only with an embedded font part the
   fixture does not carry (§5.1).
8. **Allowlist and strip.** `looks_like_supported_document` is in an anonymous
   namespace, so this goes through `Document::open`. `Document::open` checks
   existence before the allowlist (Document.cpp:398-400), so a nonexistent
   file proves nothing here; item 2 (the fixture opens as `.oxps`) is the
   allowlist oracle. This item adds: an upper-case copy `X.OXPS` of the
   fixture opens with 3 pages (the allowlist is case-insensitive), and an
   existing `x.oxps` whose bytes are not a zip gives `UnsupportedFormat` (the
   PK check covers `.oxps`; without it the file would pass the allowlist as
   if it were XML and fail later in MuPDF with another error).
   `strip_format_ok("a.oxps", 1)` and `strip_format_ok("A.OXPS", 1)` are true
   (tests/unit/test_strip_helpers.cpp).
9. **Recognizer, called directly.** Through `openxps_handler()->recognize_content`
   on a stream of each file: the fixture scores 100; `xps-sizing.xps`
   (Microsoft type) scores 0; a non-zip stream (a PDF fixture) scores 0; a zip
   whose `_rels/.rels` has mismatched tags (`<Relationships><Relationship
   Type="x"></Relationships>`) throws `FZ_ERROR_SYNTAX`, caught in the test's
   own `fz_try` with the error code read inside the catch; a zip with no
   `_rels/.rels` scores 0. Direct calls are needed because on the production
   handler list MuPDF's own recognizer throws first for malformed rels (§4).

### 5.3 Smoke

`scripts/smoke-test.ps1` row 0c opens `xps-sizing.xps` in the strip. A second
launch with `oxps-sizing.oxps` asserts the same (Continuous Scroll enabled and
checked), and then a reading only a three-page document gives: after
`& $uxProbe canvas-key 0x23` (VK_END, as row 9 sends at smoke-test.ps1:1123),
`Wait-StripState` sees the page box read `3`. A one-page CBZ strip (the bug)
keeps the box at `1`, as row 9 shows for a one-page document. Local runs
follow reference_litepdf_smoke_script_rules (back up session.json and MRU).

## 6. Acceptance on the real file

On the user's 1,004-page MXDW file (`C:\Users\User\Documents\test.oxps`, not
committed):

- `litepdf-cli <file> --bench-page-sizes` reports `pages=1004`, and the sizing
  time meets #227's strip gate (<= 100 ms cold, pinned to P-cores, per
  reference_litepdf_bench_machine_noise). This file's entries all use a data
  descriptor (general-purpose flag bit 3, zero sizes in the local header); the
  issue's 31 ms was measured on a Python-rewritten copy, so this is the first
  measurement on MXDW's own layout.
- The GUI opens it as `.oxps` and renamed `.xps`, in continuous scroll.

This measurement runs during implementation, before the PR is opened; there
is no runtime switch. **On a miss** (> 100 ms cold), the implementation
leaves `.oxps` out of `strip_format_ok` and drops its `strip_format_ok` test
and the §5.3 smoke row's strip launch for `.oxps`; the GUI acceptance becomes
"opens as `.oxps` in paged mode, with all 1,004 pages"; the miss is stated in
the PR body and filed as a follow-up issue. The same file renamed `.xps` stays
in the strip in that case: `.xps` joined it under #227's own gate, and this
fix does not reopen that decision; the follow-up issue records it.

## 7. Rejected alternatives

- **Local MuPDF patch to `xps_recognize_doc_content`** (backporting only the
  recognizer part of 86e35f2a4). Correct, but xps-doc.c is in #227's hash list
  and the MuPDF tree is shared by junction across worktrees: applying the
  patch makes every checkout of a commit between #245 and this fix fail its
  configure (verified: worktree `issue-247-2f5fb6` at 5cdb1dc is junctioned to
  the shared tree and records the pristine hash). It also needs the patch-infra
  generalisation, a second notice symbol, a licence note and an unrunnable
  mutation control. (Fable design review, 2026-11-30, findings F1-F4.)
- **litepdf detects OpenXPS and calls `xps_open_document` at each open site.**
  Three call sites, duplicate detection, and a `.xps` file would be forced to
  the XPS handler regardless of content.
- **Backporting all of 86e35f2a4.** It also rewrites xps-zip.c and xps-imp.h,
  which #227's sizer depends on and hash-locks; split rels are a non-goal.

## 8. Review record

- Design review (Fable, pre-spec, 2026-11-30): F1 shared-tree hash break, F2
  unrunnable mutation control, F3 notice contract, F4 licence RTF gate, all
  against the patch approach, which §7 now rejects; Q1 (this design), Q2 (§6
  acceptance on the real layout), Q3 (render oracle, §5.2 item 7) adopted.
- Spec gate round 1 (Opus, routine Full, on f632ac9): F1 damaged-rels test
  never reached the recognizer → §5.2 item 9 calls it directly; F2 sizer
  harness lacked the handler → item 6; F3 smoke row could not tell the fix
  from the bug → §5.3 page-box reading; F4 §4 misstated a throw at an
  unguarded call site → §3.1 header comment and §4. Q1-Q7 resolved in §3.1
  (no return/break in fz_try), §5.2 item 8 (through Document::open), §5.1
  (units, Paths not Glyphs, generator rewrite, relative Targets), §6
  (renamed `.xps` on a gate miss).
- Spec gate Codex lens (terra@medium, gpt-6.1-terra@medium, luna@max, all on
  c294a39): new sources not wired into CMake (terra, luna) → §3.1, §5.2
  intro; item 8's allowlist assertions did not discriminate (6.1) → item 8;
  §6 gave no executable outcome for a gate miss (all three) → §6;
  `is_xps_path` change unenforced (luna) → item 2. Declined: items 4/5 pass
  without the handler (terra) — regression controls by design, now labelled;
  no search oracle (luna) — kept as a recorded omission in item 7.

## 9. Amendment 2026-12-01: MuPDF 1.28.7 retires the handler

While this change was being implemented on 5cdb1dc, main bumped MuPDF to
1.28.7 (PR #249, 150eaee). 1.28.7 contains upstream 86e35f2a4 (verified:
`git merge-base --is-ancestor 86e35f2a4 <1.28.7>` succeeds; its
`xps_recognize_doc_content` reads `_rels/.rels` with `xps_read_pieces` and
accepts `REL_START_PART_OXPS`). Section 3.5's retirement condition was met
before the handler shipped, so the branch was rebased onto 150eaee and the
handler removed in its own commit. The shared MuPDF tree was moved to 1.28.7
with the user's go-ahead (it had been held at 1.27.2 for this session).

What changes against sections 3-6:

- **Removed:** `src/core/detail/OpenXpsHandler.hpp`, `src/core/OpenXpsHandler.cpp`,
  their CMakeLists line, the registration in `Document::Impl` (3.2) and in the
  sizer test harness (5.2 item 6). Section 4's handler error paths go with
  them; MuPDF's own recognizer now decides, as for every other format.
- **Kept unchanged:** section 3.3 (allowlist, zip check, `is_xps_path`,
  `strip_format_ok`, drag and drop) and 3.4 (installer, README, CHANGELOG),
  the fixture (5.1), the smoke row (5.3) and the real-file gate (6).
- **Tests (5.2), file renamed `tests/unit/test_openxps.cpp`:** item 1 becomes
  "MuPDF itself opens the fixture as XPS with three pages" on a context with
  only MuPDF's handlers, the guard that a future MuPDF keeps recognising
  OpenXPS; item 9 (the recognizer called directly, including the backslash
  name and malformed rels) is removed with the recognizer it tested. Items
  2-8 are unchanged; item 4's control still holds, since MuPDF's XPS
  recognizer scores the content 100 and CBZ wins a `.cbz` name with 125.
- **Upstream also covers** the split-rels non-goal of section 2: 1.28.7 gathers
  `_rels/.rels` pieces.
- **Gate (6)** is re-measured on the 1.28.7 build, since the measured binary
  changed.
