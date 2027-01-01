# LitePDF

A lightweight PDF / ePub / CBZ / XPS reader for Windows 11, optimized for mechanical hard drives. Single self-contained executable, no runtime dependencies.

- **Status:** released — latest [`v1.12.0`](https://github.com/jeffchen1981-fu/litepdf/releases/latest)
- **License:** [AGPL-3.0](LICENSE)
- **Design:** [`docs/plans/2026-04-15-litepdf-design.md`](docs/plans/2026-04-15-litepdf-design.md)
- **Roadmap:** [`docs/plans/2026-04-15-litepdf-roadmap.md`](docs/plans/2026-04-15-litepdf-roadmap.md)
- **Changelog:** [`CHANGELOG.md`](CHANGELOG.md)

## Install

Download the latest release from
[GitHub Releases](https://github.com/jeffchen1981-fu/litepdf/releases):

- **`litepdf-setup-<version>.exe`** — installer (per-user by default, no admin
  needed; advanced users can opt into a per-machine install). Optional file
  associations for `.pdf` / `.epub` / `.cbz` / `.xps` / `.oxps`.
- **`litepdf-portable-<version>.zip`** — just `litepdf.exe`, no install. Unzip
  and run.
- **`litepdf-<version>-source.tar.gz`** — complete corresponding source
  (AGPL-3.0), MuPDF submodule included.

**System requirements:** Windows 10 version 1903 or later, 64-bit.

> **SmartScreen note:** LitePDF is not code-signed, so Windows SmartScreen may
> show "Windows protected your PC". Click **More info → Run anyway** to proceed.
> The binary is the one built by the [release workflow](.github/workflows/release.yml)
> from the tagged source.

## Features (v1.12.0)

Open and read PDFs, ePub, CBZ, and XPS via MuPDF. Multi-tab interface, per-tab independent state. Cold-start budget under 1 s on SSD; tuned for HDD-friendly I/O patterns.

- **Encrypted PDFs** — modal password prompt with 3-attempt retry (Phase 8)
- **Search** — in-document find with highlighted hits + cross-tab search panel; case-sensitive, regex (ECMAScript), and whole-word toggles, with regex run on Enter (v1.1.0)
- **Outline / bookmarks** — click-to-navigate side pane (F5)
- **Thumbnails** — lazy-rendered side pane (F4)
- **Invert colors** — per-tab dark-mode toggle (Ctrl+Shift+I, Phase 8)
- **Two-page spread** — book-style side-by-side layout with cover-page rule (Ctrl+Shift+D, Phase 8); search hits are highlighted on both pages (v1.8.0). View → Right to Left puts the lower-numbered page on the right (per tab); a PDF that asks for that reading direction opens with it on
- **Continuous scroll** — pages in one vertical strip with a scroll bar, on by default (v1.6.0; CBZ joined the strip in v1.7.0, FB2 in v1.9.0, XPS in v1.10.0, OpenXPS (.oxps) in v1.11.0); View → Continuous Scroll switches back to one page at a time and is remembered for all tabs. With two-page spread on, the same menu item switches between one pair at a time and scrolling in two columns, remembered separately and off by default (v1.12.0).
- **Print** — standard `PrintDlgEx` with page range, copies, scale modes (fit / actual / custom %), auto-rotate, and mid-job cancel (Ctrl+P, Phase 8.5)
- **CJK rendering** — Chinese / Japanese / Korean text renders from your installed Windows fonts (no bundled CJK font), keeping `litepdf.exe` ~7 MB (v1.2.0)
- **Zoom** — Zoom In / Out and Fit Width actually change what you see, at the right resolution on high-DPI displays (Ctrl+= / Ctrl+- / Ctrl+0, v1.3.0). View → Fit Page (Ctrl+\\) and a check mark on the fit mode in use came in v1.11.0, when Reset Zoom became Fit Width. Documents open at 100%, and you can type a percentage into the status bar's zoom box (v1.12.0)
- **Full screen** — View → Full Screen (F11) hides the title bar, menu, tab strip and status bar and fills the monitor; open side panes stay. F11, Esc (after it closes the find bar or a focused search results panel) or, with a document open, Ctrl+G returns to the window (v1.11.0)
- **Rotate view** — turn the pages a quarter turn at a time, per tab and in every layout; printing and thumbnails stay upright, and the turn is not remembered (Ctrl+Shift+= / Ctrl+Shift+-, v1.9.0)
- **Mouse-wheel scrolling** — scrolls within a page and turns the page at the edge, honouring your system's lines-per-notch setting; Ctrl+wheel zooms (v1.3.0). Shift+wheel, a tilt wheel or a sideways touchpad swipe scrolls a zoomed-in page left and right (v1.4.0). In continuous scroll the wheel moves through the pages without turning them
- **Page indicator** — status bar showing the current page and page count, with a box you can type a page into (v1.3.0). It also shows the current zoom percentage, and View → Status Bar hides it (v1.4.0); the percentage can be typed over and committed with Enter (v1.12.0). Ctrl+G (View → Go to Page) puts the cursor in the box, showing the bar if it is hidden (v1.5.0)
- **Text selection and copy** — drag to select, double-click for a word, triple-click for a line; Ctrl+C copies and Ctrl+A selects the page (v1.4.0), or the whole document in continuous scroll (v1.12.0). Two-page spread supports selection only in continuous scroll. In continuous scroll a drag can run across pages, and dragging near or past the view's top or bottom edge scrolls the document (v1.11.0)
- **Hand-tool panning** — middle-drag, or hold Space and drag, to move a zoomed-in page (v1.4.0)
- **MRU** — recent files in File menu, persisted across runs

## Keyboard shortcuts

| Key                | Action                              |
|--------------------|-------------------------------------|
| Ctrl+O             | Open file                           |
| Ctrl+P             | Print active document               |
| Ctrl+W             | Close active tab                    |
| Ctrl+Tab / Ctrl+Shift+Tab | Cycle tabs                   |
| Ctrl+1..9          | Jump to tab N                       |
| Ctrl+C             | Copy the selected text              |
| Ctrl+A             | Select all text on the page (in the whole document in continuous scroll; not in a two-page spread without it) |
| Ctrl+F             | Find in document                    |
| F3 / Shift+F3      | Find next / previous                |
| Ctrl+Shift+F       | Cross-tab search                    |
| F6                 | Toggle search results panel         |
| F4                 | Toggle thumbnails pane              |
| F5                 | Toggle outline pane                 |
| F11                | Full screen (F11 or Esc leaves; Esc first closes the find bar or a focused results panel) |
| Ctrl+Shift+I       | Invert colors (per tab)             |
| Ctrl+Shift+D       | Two-page spread (per tab)           |
| Ctrl+= / Ctrl+-    | Zoom in / out                       |
| Ctrl+0             | Fit width                           |
| Ctrl+\             | Fit page                            |
| Ctrl+Shift+= / Ctrl+Shift+- | Rotate the view clockwise / counterclockwise (per tab) |
| Ctrl+G             | Go to page (focus the page box; leaves full screen) |
| PgDn / PgUp        | Next / previous page (or pair in spread mode); most of a screen down / up in continuous scroll |
| Home / End         | First / last page (top / bottom of the document in continuous scroll) |
| Arrow keys         | Pan a zoomed-in page (↑ / ↓ scroll the pages in continuous scroll) |
| Space + drag       | Pan a zoomed-in page (middle-drag also pans) |
| Shift + wheel      | Scroll a zoomed-in page sideways (a tilt wheel or touchpad also works) |

## Build

### Prerequisites

- Windows 10 version 1903+ or Windows 11 (64-bit)
- Visual Studio 2022 Build Tools with the **Desktop development with C++** workload (includes MSVC v143, Windows 11 SDK, and CMake ≥ 3.25).
- Git 2.30+ (for submodule support).

### Commands

```sh
git clone --recursive https://github.com/jeffchen1981-fu/litepdf
cd litepdf
cmake -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

The produced `build/Release/litepdf.exe` is a single self-contained binary.

## Tests

```sh
ctest --test-dir build -C Release --output-on-failure
```

1345 tests at `v1.12.0`. The CI workflow (`.github/workflows/ci.yml`) runs configure + build + version-sync gate + ctest on `windows-2022` (pinned for the VS 2022 / v143 toolset) for every push and pull request.

The PowerShell smoke harness exercises the full app via launch-and-poll:

```pwsh
pwsh scripts/smoke-test.ps1
```

It opens `simple.pdf`, `bookmarks.pdf`, `search.pdf`, `sample.epub`, `sample.cbz`, `xps-sizing.xps` (in continuous scroll), and `encrypted.pdf` (modal expected), and exercises Ctrl+F / Ctrl+Shift+F / F4 toggles via a small ux-probe helper.

## Versioning

`VERSION` holds the numeric release triple (it may carry a `-dev` or `-rc1` suffix; the CMake build strips it before `project(VERSION ...)`, which requires numbers).

Which build is running is decided from git on every build (#60). A build is a **release** only when the source tree is exactly on a `v`-prefixed release tag with no modified tracked files; everything else is a **dev** build. Dev builds show the version in the title bar (`LitePDF 1.3.0-dev — file.pdf`); release builds do not. Help → About always shows the version and, when git knows it, the build (`Build: v1.3.0-18-gf7b1ed6`). `litepdf-cli --version` prints the same, as `key=value` lines. A build from a source archive without `.git` is a dev build with no build id.
