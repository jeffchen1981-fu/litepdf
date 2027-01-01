# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html). Each
release has a matching `vX.Y.Z` git tag. Releases before 1.0.0 were tagged
`vX.Y.Z-phaseN[.M]`, after a phase in
[docs/plans/2026-04-15-litepdf-roadmap.md](docs/plans/2026-04-15-litepdf-roadmap.md).

## [Unreleased]

### Added

- The find bar (Ctrl+F) shows which match you are on as well as the total, for
  example `3 / 57`. It follows Next, Previous and a click on a row in the search
  results panel, and Next now continues from the row you clicked. Before you have
  gone to a match it shows the total, and while the document is still being
  searched a `…` follows the numbers. Going back to a tab marks its current match
  on the page again (#274).
- Two-page view can show its pages right to left, for books such as Japanese manga
  or Arabic texts: the lower-numbered page of a pair is on the right, and a pair
  wider than the window starts at its right edge. A PDF that asks for this reading
  direction opens that way; for any other document, CBZ included, choose View >
  Right to Left while Two-Page Spread is on. It works with and without Continuous
  Scroll, applies to the current tab and is not remembered. The arrow keys still
  move the view the way they point, and Page Down still goes to the next page
  (#276).

### Changed

- Each row in the search results panel (Ctrl+Shift+F) now shows the matched text
  with about 15 characters of the page's text on each side, instead of repeating
  what you typed, so matches on the same page can be told apart. For a regular
  expression the row shows the text it matched (#272).
- Searching all open tabs (Ctrl+Shift+F) is much faster when there are many
  matches: it now takes about as long as searching one document, instead of
  several times longer. The results also stay in tab order while the search runs;
  before, a tab's results could move to the end of the list each time one of its
  pages was searched.

### Fixed

- Search now finds every match on a page. It used to stop after 256 on each page
  without saying so, so a short query on a dense page gave a total that was too
  low, left the later matches unhighlighted, and skipped them in Next and
  Previous (#273).
- A regular expression search no longer closes the app on a page where the
  pattern has to match a very long run of text, such as `"[^"]*"` with a quote
  that is never closed. The search of that page stops there and keeps the matches
  it already found (#273).
- Closing a tab after hiding the search results panel with F6 no longer risks a
  crash at the next search across tabs or when the panel is closed. The results
  are now cleared when a tab is closed, as they already were with the panel
  showing.

## [1.12.0] — 2026-12-31 — Two-page continuous scroll, documents open at 100%, and whole-document Select All in continuous scroll

### Added

- Continuous scroll now works in two-page view. With Two-Page Spread on
  (Ctrl+Shift+D), choose View > Continuous Scroll to scroll the pages as two
  columns, the cover on its own row and then the pairs side by side. Text
  selection, Select All and search highlights work as they do in one column, and
  the same document formats support it. The choice applies to all tabs, is
  remembered apart from the one for single pages, and starts off, so two-page
  view still shows one pair at a time until you turn it on. Two columns take
  more memory than one: about 1 GiB more at 800% with both columns on screen, in
  one measurement on a 200% display. A tab in this layout also caches up to 10
  rendered pages instead of 5, within the same 1 GiB limit (#167).
- Type a zoom percentage into the zoom box in the status bar and press Enter to
  go to it, from 25% to 800% (a lower or higher percentage goes to the nearest
  end). Esc, leaving the box, or Enter on 0 or on text that is not a percentage
  puts back the current zoom (#261).

### Changed

- Documents now open at 100% instead of fitting the page width. Tabs restored
  from your last session open at 100% too, instead of at the zoom they were left
  at. View > Fit Width (Ctrl+0) still fits the width (#261).
- In continuous scroll, Edit > Select All (Ctrl+A) now selects the whole
  document, not just the current page, and Edit > Copy copies all of it. A long
  document's text is gathered in the background; if Copy has to wait for it for
  more than a moment, a progress window with Cancel appears (#258).
- When another program is holding the clipboard, copying text from a page now
  tries again a few times and then shows a message. It used to do nothing
  (#258).
- In two-page view, View > Continuous Scroll no longer turns Two-Page Spread
  off. Its check mark now shows the choice for the view the tab is in, single
  pages or two-page (#167).
- The password prompt and litepdf's own print dialogs (scale and progress) now
  open centred on the litepdf window instead of in the middle of the screen
  (#268).

### Fixed

- Minimizing and restoring the window at Fit Width or Fit Page keeps your place
  in the document. It used to jump to another position, such as the top of a
  short document (#267).
- In two-page view without continuous scroll, a page shown on its own (the
  cover, a last page with no partner, or a left page whose right page cannot be
  read) is no longer cut off at the middle of the window when it is wider than
  half of it. The part cut off could not be scrolled to (#278).

## [1.11.0] — 2026-12-12 — Full screen, Fit Page, and text selection across pages in continuous scroll

### Added

- View > Full Screen (F11) hides the title bar, menu, tab strip and status bar
  and stretches the window over the whole monitor; an open outline, thumbnails
  or search results pane stays. F11 returns to the window you had. So does Esc,
  once it has closed the find bar or a focused search results panel, which it
  still closes first. With a document open, Ctrl+G (Go to Page) also leaves
  full screen, to show the page box (#54).
- View > Fit Page (Ctrl+\\) and Fit Width (Ctrl+0, formerly Reset Zoom), with a check mark on the active mode (#254).
- In continuous scroll, a text selection can now run across pages: drag from a
  point on one page onto another, and the pages between are selected whole.
  Edit > Copy copies the pages' text in page order, one line break between
  pages; a page with no text adds none. Scrolling with the wheel or the
  keyboard while dragging carries the selection along. Dragging to within a
  short distance of the top or bottom edge of the view, or past it, scrolls
  the document, faster the farther the pointer goes, up to a limit, so the
  selection can reach pages that are not on screen. A drag that starts that
  close to an edge scrolls there only once it has moved away from the edge or
  past it. In full screen, a screen edge with no monitor beyond it stops the
  pointer, and with it the speed. While a selection is being dragged, Home and
  End do nothing (#168).

### Fixed

- OpenXPS files with the `.oxps` extension, Microsoft XPS Document Writer's
  default, now open, in continuous scroll like XPS. 1.10.0 refused the `.oxps`
  extension; a copy renamed to `.xps` already opened. The installer's optional
  `.epub` / `.cbz` / `.xps` association now covers `.oxps` too (#246).

## [1.10.0] — 2026-12-01 — XPS joins continuous scroll; MuPDF 1.28

### Added

- XPS documents now open in continuous scroll, like PDF, ePub, CBZ and FB2.
  1.9.0 kept them out because finding a page's size meant reading the whole
  page. A page is now sized from the start of its page part when it can be.
  On an NVMe SSD, sizing every page of a 1,003-page XPS of text-heavy pages,
  paid when it opens in continuous scroll, takes about 25–50 ms from a cold
  cache and about 20 ms once warm. XPS files saved from Microsoft Word, whose pages are UTF-16, size
  as quickly. A page LitePDF cannot size from its start, such as a page stored
  in pieces, is loaded whole to be sized, also at open: an XPS of 1,003 such
  pages takes about 1.2 s once warm. An XPS whose zip directory LitePDF cannot
  match to MuPDF's finds each page part through MuPDF's slower lookup instead
  (#227).

### Changed

- When continuous scroll sizes an FB2 book's pages while a search or page
  renders are pending, neither can cut in between two pages any more: every
  page is now sized in one step. In a test on a 3,102-page book with a search
  and renders kept waiting, sizing its pages took up to about 0.15 s before
  and under 2 ms after (#239).
- LitePDF now uses MuPDF 1.28.7 (was 1.27.2), with its fixes and newer FreeType,
  HarfBuzz, libjpeg and zlib. ePub and FB2 books keep the page size they had,
  although MuPDF 1.28 lays them out on a smaller page by default. MuPDF 1.28
  also refuses XML text larger than 256 MiB, to guard against an overflow, so
  an FB2 book larger than that, which 1.9.0 opened, no longer opens: LitePDF
  says the document is corrupted. MuPDF applies the same limit to each ePub
  chapter, SVG file and XPS page (#247).

### Fixed

- An XPS file whose package relationships part (`_rels/.rels`) is stored in
  pieces, as an interleaved package from the XPS Object Model is, now opens.
  Before, LitePDF said the document was corrupted. Such a package stores its
  pages in pieces too, so continuous scroll loads each page whole to size it,
  at open (see Added) (#247).
- An OpenXPS file renamed to `.xps`, such as Microsoft XPS Document Writer's
  default output, now opens as XPS. Before, a Document Writer file opened as a
  one-page comic book (CBZ) showing its thumbnail. Files with the `.oxps`
  extension still do not open (#247).

## [1.9.0] — 2026-11-24 — Rotate the view; large FB2 and ePub books get faster

### Added

- Rotate the view in 90° steps: View > Rotate Clockwise (Ctrl+Shift+=) and
  Rotate Counterclockwise (Ctrl+Shift+-), in every layout. Each tab keeps its
  own turn, which is not remembered after LitePDF closes; printing and
  thumbnails stay upright. After a turn the view shows the top of the current
  page (#53).

### Changed

- FB2 books now open in continuous scroll, like ePub. An FB2 book is laid out
  while it opens, as it always was, so continuous scroll reads nothing more to
  size its pages: sizing every page of a 3,700-page book takes under 1 ms (#169).
  XPS documents stay out of continuous scroll, as before. Finding an XPS page's
  size means reading that whole page, and sizing an 870-page XPS took about
  0.2 s, over the 0.1 s a format may take to size its pages to be shown in
  continuous scroll (#169).
- Searching an ePub split into many files (chapters) is faster, and the book
  holds less memory. The search, and each render worker, found a page by
  counting through every chapter before it, and laid out chapters it was not
  showing; they now go straight to the page's chapter, as sizing and printing a
  page now also do (#230). A whole-book search of a 1,500-chapter book
  (6.9 MB, 4,500 pages) takes 2.8 s instead of 5.1 s, and of an 800-chapter book
  (3.7 MB, 2,400 pages) 1.5 s instead of 1.7 s (medians of five runs).
  After that search the 1,500-chapter book holds 273 MiB instead of 372 MiB
  (800 chapters: 176 instead of 229 MiB), and jumping to its last page in a
  newly opened tab leaves it at 174 MiB instead of 371 MiB (800 chapters: 128
  instead of 232 MiB). A newly opened tab of the 1,500-chapter book settles at
  164 MiB instead of 262 MiB (800 chapters: 117 instead of 169 MiB) (#232).
- A large FB2 book shows its first page far sooner and holds far less memory.
  Two costs grew with the book. MuPDF searched the whole book again for each
  section title to find where its table-of-contents entry points, so that work
  grew with the square of the number of titles. And the tab, each of its two
  render workers and search each kept a copy of the book of their own, each
  about 14 times the file's size once laid out. litepdf now carries one change to
  MuPDF that finds every title in a single pass (every entry points where it
  did before; the About box says MuPDF is modified), and an FB2 tab keeps one
  copy, shared by its one render worker and by search. Other files keep two
  render workers, except that any file named .fb2 gets one. A 1,500-section
  book (6.5 MB) now shows its first page in 1.0 to 1.1 s instead of 14.6 to
  19.3 s and holds 152 to 155 MiB instead of 415 MiB; an 800-section book
  (3.5 MB), 0.66 to 0.70 s instead of 4.8 to 5.5 s and 112 to 113 MiB instead
  of 252 MiB (five runs each against 1.8.3, memory read 10 s after the first
  page). Now that search shares the book, a page you
  jump to while a search runs renders about as fast as with no search running
  (#229).

### Fixed

- An ePub split into many files (chapters) no longer freezes the window the
  first time it is shown in continuous scroll. Finding each page's size took
  longer the more chapters the book had, growing much faster than the book:
  0.26 s for 800 chapters and 2.5 s for 1,500. It now takes 3 ms and 10 ms.
  Printing finds each page the same way (#230).
- A tab close that reaches the window while a print runs is now ignored: every
  tab stays open and the print finishes. Closing the tab being printed left the
  print reading that tab's closed document, which could crash litepdf (#237).

## [1.8.3] — 2026-11-10 — Switching to continuous scroll keeps your place

### Fixed

- In continuous scroll, scrolling inside a two-page spread you turned on from a right
  page no longer loses that page when you turn the spread off. Even one notch of the
  wheel used to take you back to the left page, one page before, unless the end of a
  shorter left page had already gone off the top of the window. If you scroll past the
  end of the right page, onto the part only the left page covers, you land on the left
  page. Switching to another tab and back ends this (#211).
- When a search moves a two-page spread to a hit near the top of its right page,
  turning the spread off in continuous scroll, or choosing Continuous Scroll, now keeps
  you on that page. It used to take you to the left page beside it, with the hit off
  screen (#214).
- In a two-page spread whose right page is the taller one and runs below the window, an
  arrow key, the hand tool or the wheel used in the moment before both pages appear
  (after a page turn, a tab switch, a zoom or turning two-page on) now scrolls the whole
  spread and keeps you where it took you. It used to stop at the end of the left page
  and leave you there once the right page came in, or put you back where the page turn
  had placed you. A wheel notch on such a spread whose left page fits the window could
  also skip that spread for the next one (#194).
- Outside continuous scroll, after a zoom or a fit change, search highlights and
  selected text stay on their words while the page is still shown at its old size. They
  used to be drawn at the new size over the old page until it was redrawn, longer if
  that redraw failed; in a two-page spread one page's highlights could be off while the
  other's were right. A click or a find in that moment also lands on the words you
  see (#195).
- In continuous scroll, turning two-page on and straight back off now returns you to the
  same place in the page, not only to the same page. When the spread fit the window, or
  stopped scrolling before the place you were reading, you came back to the top of the
  page or to where the spread stopped. Once you scroll inside the spread, zoom or resize
  it and leave it that way, or switch to another tab and back, you come back to where
  the spread is scrolled to: the top of the page when the spread fits (#217).
- Switching to continuous scroll (turning it on, or turning two-page off while continuous
  scroll is on) in the moment after going to another page or to a search hit, before the
  new page appears, now takes you where the move was going: the top of the page you went
  to, the place in the page that the wheel's turn back would have shown, or the search
  hit. It used to keep the page but put you as far down it as you had scrolled on the
  page before, and from a two-page spread a search could leave you on the page beside
  the hit (#218).

## [1.8.2] — 2026-11-02 — In continuous scroll, two-page on and straight back off keeps you on a right page

### Fixed

- In continuous scroll, turning a two-page spread on and straight back off no longer
  moves you off a right page. You used to land on the page before it, or, far enough
  down a right page taller than its left page, at the top of the right page with the
  page number one page back (#197).
- In continuous scroll, when you have scrolled in a two-page spread until the end of
  a shorter left page has gone off the top of the window, turning the spread off now
  keeps your place on the taller right page. It used to take you to the top of that
  page, with the page number one page back. If you scrolled less far, you still
  return to the left page (#197).

## [1.8.1] — 2026-11-01 — Damaged pages no longer crash the app

### Fixed

- In a two-page spread whose right page cannot be rendered, such as a damaged
  page, you are no longer thrown back to the bottom of the left page or to a
  search hit on it when you scroll and then zoom, resize the window, toggle a
  pane or invert colors. This came in with 1.8.0. Going to such a spread also
  no longer leaves the previous right page on screen beside it (#198).
- Fit Width, Fit Page and printing no longer crash on a damaged PDF page. A page
  whose size could not be read ended the app at either fit. Outside continuous
  scroll that happened when you went to it or to a two-page spread holding it.
  In continuous scroll it happened when you resized the window, toggled a pane or
  returned to its tab while it was the current page, but not when you went to it.
  Reset Zoom did it in every layout. A fit on such a page now uses the other page
  of a two-page spread, or else the first page of the document, or a Letter page
  if that has no size either. Printing stops with the same "Failed to render
  page" message as any other page that does not render (#203).
- Outside continuous scroll, a page that cannot be rendered, such as a damaged
  page, no longer leaves the page you came from on screen under the new page
  number. Its place stays empty. When only the right page of a two-page spread
  can be rendered, it can now be scrolled, and the wheel can leave the spread
  (#201).
- Outside continuous scroll, the mouse wheel no longer stops at a page that
  cannot be rendered, or at a two-page spread with neither page rendered. With
  nothing to scroll, one notch turns the page (#201).

## [1.8.0] — 2026-10-31 — Search highlights in two-page spreads, and spreads keep their place across tabs

### Added

- Search hits are now highlighted in two-page spreads, on both pages (#191).

### Fixed

- Opening a file inside a folder whose name holds an unpaired UTF-16
  surrogate no longer tells you to rename the file. The message now names
  that folder and asks you to rename it or move the file; when the file name
  and a folder both hold one, it says so and names the folder (#184).
- A two-page spread no longer loses your place when you come back to its tab.
  A spread beside a tab of another layout used to return to its top, and one
  whose right page is the taller was cut back to the end of its left page, even
  beside another spread. A tab showing one page at a time keeps its place too
  when you come back to it from a spread; it used to return to its top. Turning
  two-page on from continuous scroll while in the taller right page now keeps
  you on the same part of that page (#171). In both cases, an arrow key, the
  hand tool or the wheel used before the right page appears can still cut the
  position to the end of the left page, or turn the spread if the left page
  fits the window (#194).
- Find Next and Find Previous now centre a hit on the right page of a two-page
  spread whose pages differ in height. A hit on the right page that is already
  well inside the window no longer scrolls the view, in any spread (#191).
- Moving from a two-page spread to the cover, or to a last page with no partner,
  by the outline, a thumbnail, the page box or a search no longer leaves the
  previous right page on screen (#191).

## [1.7.0] — 2026-10-26 — CBZ continuous scroll

### Changed

- CBZ comics now open in continuous scroll, like PDF and ePub documents.
  For JPEG, PNG, GIF and BMP pages, litepdf reads each page's size from the
  header of its image instead of loading the whole image, and before
  continuous scroll sizes the pages it asks Windows to read the start of
  every page's image into the file cache in one request. Pages in other
  image formats (TIFF, JPEG 2000 and others) are still loaded whole to size
  them, so a CBZ of such pages loads every image before continuous scroll
  shows it; View → Continuous Scroll turns it off.
  On an NVMe SSD, a CBZ of 300 JPEG pages of about 1.7 MB each is laid out
  in 28-60 ms with nothing cached; loading every image to size its page took
  about 1 s, which is why 1.6.0 kept CBZ one page at a time (#176).
  XPS and FB2 documents still open one page at a time.

### Fixed

- Opening a file whose name holds an unpaired UTF-16 surrogate, a character
  Windows allows in a file name but that has no UTF-8 form, no longer closes
  litepdf. It now says the file name contains an invalid Unicode character
  and asks you to rename the file. A file whose format litepdf does not
  open, such as one with the character in its extension, gets the
  unsupported-format message instead (#180).

## [1.6.0] — 2026-10-24 — Continuous scroll

### Added

- Pages now scroll as one continuous vertical strip with a vertical scroll
  bar, and this is on by default. View → Continuous Scroll turns it off and
  on again, and litepdf remembers the choice; in a tab showing two pages,
  choosing it turns two-page spread off and continuous scroll on. In
  continuous scroll the mouse wheel moves through the pages without turning
  them, PgDn and PgUp scroll by most of a screen, Home and End go to the top
  and bottom of the document, and the page box, Ctrl+G, the thumbnails and
  the outline jump to the top of a page, or as near to it as the end of the
  document allows. Two-page spread (Ctrl+Shift+D) still shows two pages at a
  time in that tab; turning it off returns to the layout Continuous Scroll
  selects. Search highlights the hits on every page on screen, and Find
  starts from the top page on screen. A drag selection stays within the page
  it started on, and Select All selects the current page. XPS, FB2 and CBZ
  documents stay one page at a time (#55).
- In continuous scroll, a tab you switch away from keeps the rendered images
  of the pages on screen (up to five), not only the page it shows. At the
  800% zoom level on a 200% display, scrolling a 500-page Letter document,
  litepdf's memory rises to about 2.1 GiB around each page boundary, where it
  holds two pages' images at once, against about 1.7 GiB when paging one page
  at a time; the most it reaches, stepping up the zoom levels to 800%, is
  about 2.1 GiB rather than 2.6 GiB (#55).

### Changed

- In one-page-at-a-time view, turning to a page of a PDF for the first time
  no longer makes the window wait while litepdf reads that page's
  annotations and images from the file. To choose which neighbouring pages
  to prepare, litepdf looks up the size of the page and of its two
  neighbours while the window waits, and each lookup used to load the whole
  page. On a test PDF with twelve images and twenty
  links on every page, read from an SSD with nothing cached, one lookup took
  about 1 ms typically and up to about 50 ms, for up to three pages per turn.
  It now takes the size from the page's own entry in the file, which litepdf
  normally holds in memory from the moment the document opens. Continuous
  scroll looks up the size of every page the same way when a tab first shows
  the strip: about 0.4 ms for all the pages of a 1,000-page test PDF (#165).

## [1.5.6] — 2026-10-20 — Less memory at high zoom and in background tabs

### Changed

- Each tab now keeps at most 1 GiB of rendered pages in memory, or one page
  when a single page is larger than that. At the 800% zoom level on a 200%
  display one A4 or Letter page takes about 470-490 MiB, and paging there
  used to keep five of them. Paging through a 500-page Letter document at
  800% on a 200% display, litepdf's memory now levels off at about 1.7 GiB
  rather than 3 GiB; the most it reaches, while stepping up the zoom levels
  to 800%, drops from about 4 GiB to about 2.6 GiB. When the pages on both
  sides no longer fit beside the current one, litepdf prepares only the next
  page in the direction you are paging (on the first or last page, the one
  neighbour it has). Paging on in one direction is as fast as before while
  two pages fit in 1 GiB; where only one neighbour is prepared, the first
  page turn after reversing direction is rendered on demand. Where the pages
  are each larger than 512 MiB (A3 at 800% on a 200% display, or A4 or Letter
  at 800% on a display at 225% or above), only one of them fits, and some
  page turns are rendered on demand (#49).
- A tab you switch away from now keeps only the rendered image of the page it
  shows (both pages in two-page view), not every page it had rendered. With
  four tabs each left at 800% on a 200% display, litepdf's memory drops from
  about 4.5 GiB to about 3.1 GiB: each background tab holds one page instead
  of about 1 GiB. Switching back still shows the page at once while two pages
  fit in 1 GiB; past that, the tab may not keep the page it shows, and
  switching back renders it on demand. In single-page view the pages next to
  it are prepared again after the switch, as when paging (at 800% on a 200%
  display, only the one in the direction you were paging); in two-page view,
  other spreads of that tab are rendered again when you go to them (#159).

## [1.5.5] — 2026-10-15 — Search starts on the page on screen, and Find Next starts there too

### Changed

- A search now reads the page on screen first and continues forward from it,
  so that page's matches appear right away. Searching a 750-page PDF for "e"
  from page 6, that page's matches used to arrive among the last pages read,
  seconds after the query; they now arrive in about 0.03 s, and the whole
  search takes about as long as before (#140).

### Fixed

- The first Find Next after a new search went to the second match found so
  far, skipping the first one and ignoring the page on screen. It now goes to
  the first match on or after the page on screen, and Find Previous to the
  last match before it. The search reads the pages before the one it started
  on last, so until it reaches them both only see the matches found so far:
  Find Previous then goes to the last match found so far, which can be on a
  later page.
  Find Next could also jump back to an earlier page when more pages finished
  reading while stepping through matches (#140).

## [1.5.4] — 2026-10-13 — A more responsive window during search, and a Find Next order fix

### Changed

- Page turns and other keys respond faster while a search is running. The
  search asked for the page to be redrawn every time it finished reading a
  page, even when nothing on screen had changed, and key presses had to wait
  behind those redraws. On a 750-page PDF a page turn during a search now
  usually waits about as long as with no search running (#135).
- Searching for a very common word keeps the window waiting far less while
  the search runs, and the search finishes sooner. Each page's matches used
  to trigger a re-sort of every match found so far, and the window had to
  wait for it. Searching a 750-page PDF for "e" (about 190,000 matches) kept
  the window waiting about 6.5 s in total and took about 11 s; it now waits
  about 0.2 s and takes about 6.5 s (#139).

### Fixed

- Find Next and Find Previous could visit matches on the same line out of
  order in a search with more than about 30 matches, depending on the order
  in which the search finished reading its pages. They now keep the order the
  page lists them in, normally left to right (#139).

## [1.5.3] — 2026-10-12 — Smoother page turns during search, and a find bar fix

### Changed

- Turning pages while a search is still running no longer waits for the
  search to finish reading a page. Each open tab now keeps a second copy of
  the document for searching. On a 750-page PDF that used about 14 MB more
  memory as soon as the tab opened, and about 18 MB more after a search
  (#130).

### Fixed

- Typing quickly in the find bar, or clearing it, could leave matches from
  the earlier search behind, so the match count was too high and Next/Previous
  stepped onto words the current search does not contain (#133).

## [1.5.2] — 2026-10-11 — Password-protected PDF fix and faster text selection

### Changed

- A page's text is now read in the background once the page is shown, so a
  text-selection press or Select All on it no longer pauses LitePDF. A press
  or Select All that comes in before that background read has finished still
  reads the text on the spot, as before (#98).

### Fixed

- A PDF that needs a password to open now shows its pages after the right
  password is entered. Its pages and thumbnails used to stay blank. PDFs that
  open without a password were not affected (#126).

## [1.5.1] — 2026-10-10 — Damaged-PDF crash and tab-switch pan fixes

### Fixed

- Opening a damaged PDF whose page count MuPDF rejects no longer closes LitePDF.
  Such a file opened, then the first attempt to read its page count threw an
  error nothing caught. LitePDF now reads the count while opening and reports
  the file as corrupted instead. For a password-protected file the count can
  only be read after the password, so there the message says the document
  could not be opened after authentication (#119).
- An arrow key or a hand-tool drag right after switching tabs no longer throws
  away where you were in the tab you switched to. Until that tab's page was
  drawn, the step was measured against the page of the tab you left, so a
  zoomed-in page could jump back to its left edge or up toward its top. The
  step is now ignored until the page is drawn, as the mouse wheel already was
  (#120).

## [1.5.0] — 2026-10-07 — Go to page, and fit, thumbnail and page box fixes

### Added

- Ctrl+G and View → Go to Page put the cursor in the status bar's page box with
  the page number selected, so typing a number and pressing Enter goes there
  (#48). If the status bar is hidden, either one shows it. Esc returns to the
  page.

### Fixed

- The page number in the status bar's page box is no longer cut off at the
  bottom. The box was shorter than one line of its own text, so the digits sat
  on its bottom edge or lost their lowest rows. The box now takes its height
  from its font. At 100% scaling the status bar is 3 pixels taller to fit it
  (#113).
- Fit Width and Fit Page now follow the page area when it is resized from inside
  the window: dragging the splitter beside the outline or thumbnails, dragging
  the search results splitter, or opening or closing the search results. Before,
  the page kept the size it was fitted to until the next window resize, zoom or
  page turn (#109).
- Thumbnails no longer stay grey placeholders when the page is redrawn while
  they are still loading. Opening the thumbnails on a document with slow pages
  was enough to leave some of them grey until they were scrolled away and back.
  Resizing, zooming or turning the page while they loaded did the same (#117).

## [1.4.0] — 2026-10-03 — Text selection, panning, and sideways scrolling

### Added

- Zoom readout (#57). The status bar shows the current zoom as a percentage,
  next to the page count. It follows every zoom change: the View menu, Ctrl+wheel,
  resizing the window, opening a side pane, and switching tabs.
- View → Status Bar hides or shows the status bar (#59). The setting applies to
  the window and is not remembered: the bar is shown again the next time
  LitePDF starts. While it is hidden there is no page box to type a page into.
- The running build is identifiable (#60). Development builds name their version
  in the title bar (`LitePDF 1.3.0-dev — file.pdf`); release builds are unchanged.
  Help → About shows the build (for example `Build: v1.3.0-18-gf7b1ed6`) and
  the Releases page address, `litepdf-cli --version` prints the same, and
  crash dumps carry the version in their file name.
- Text selection and copy. Drag across a page to select text, double-click to
  select a word, triple-click to select a line; Ctrl+C copies the selection and
  Ctrl+A selects the whole page. A new Edit menu carries both. A selection stays
  when you turn the page and is cleared by the next click. Selection works in
  single-page mode and does not cross pages.
- Hand-tool panning. Drag with the middle mouse button, or hold Space and drag
  with the left button, to move a zoomed-in page. While you pan or hold Space,
  the pointer turns into a move cursor whenever the page is larger than the
  window. Works in two-page spread mode too. Dragging with the left button
  alone still selects text.
- Sideways scrolling with the mouse. On a page zoomed wider than the window, a
  tilt wheel or a sideways touchpad swipe scrolls left and right, and so does
  the ordinary wheel with Shift held (toward you scrolls right). It stops at
  the page's edge instead of turning the page. Shift+wheel used to scroll up
  and down as if Shift were not held; it now scrolls sideways, and does
  nothing when the page already fits the window's width (#56).

### Fixed

- Closing a tab while one of its pages was still being drawn could crash the
  application. The finished render was thrown away after the document it came
  from had gone, and freeing it reached back into memory that document had
  already released. Whether it crashed depended on how the program happened to be
  laid out in memory, so the same build could look fine for hundreds of runs. A
  render that outlives its document now keeps everything it needs to free itself
  safely, however late it arrives (#61).
- Search highlights are no longer drawn over the previous page, or the previous
  tab's page, in the moment before the new one finishes rendering.
- The tab strip is dark in dark mode. The area beside and around the tabs, and a
  thin frame around each tab, stayed light grey (#86).
- The column header of the search results list is dark in dark mode. It stayed
  white, both when LitePDF started in dark mode and after switching to it (#84).
- Switching Windows between light and dark mode while LitePDF is running now
  reaches the find bar, the search results panel and the pane dividers. They
  did not follow the switch and kept their previous colours (#51).
- Escape closes the search results panel when the panel has the keyboard. It
  used to close the find bar instead and leave the panel open (#47).
- High Contrast themes are followed by the tab strip, the find bar, the search
  results panel and the pane dividers, not only the status bar. They switch to
  the system's contrast colours at startup and when High Contrast is turned on
  or off while LitePDF is running (#83).
- The thumbnail pane follows the theme. Once opened in a tab, it kept the
  colours it was opened with when you switched between dark and light mode or
  turned High Contrast on or off, and it ignored High Contrast entirely. It now
  switches like the rest of the window, in every open tab. The frame around
  the current page follows the system accent colour, and no longer stays black
  for the whole session after LitePDF starts under High Contrast (#90).
- Turning High Contrast off no longer leaves flat, square borders behind. When
  LitePDF had been started under High Contrast, the search boxes in the find bar
  and the results panel, the results list and the outline pane kept a flat white
  border in place of the normal rounded one once High Contrast was turned off,
  and the outline pane kept part of its dark contrast frame. They now get their
  normal borders back, and so do the page box and the thumbnail pane (#89).
- The find bar and the search results panel rescale when LitePDF moves to a
  monitor with a different display scale, or when the scale changes while it
  runs. They kept the size and text size they were opened with, so after going
  from 200% to 150% they stayed a third larger than the rest of the window.
  The results panel keeps its share of the window's height, and a File or Page
  column you resized by hand keeps its size relative to the text (#87).
- The search results panel no longer squeezes the page out of the window when
  the window gets shorter. Opened in a maximized window and then restored, it
  kept its full height, so the page shrank to a sliver or vanished, and in a
  short enough window the panel's search box and the divider above it slid
  behind the tab strip, where the divider could no longer be dragged. The
  panel now gives way so the page keeps room, down to windows too short to
  hold both; it stays in the window, and grows back to the height you chose
  when the window does (#93).

## [1.3.0] — 2026-09-13 — Zoom, wheel scrolling, and the page indicator

### Added

- Mouse-wheel scrolling. The wheel scrolls within a page and turns the page when
  it is already at the edge — forward lands at the top of the next page, backward
  at the bottom of the previous one, so scrolling back and forth shows continuous
  content. Honours the system "lines per notch" setting, including "one screen at
  a time", and accumulates sub-notch deltas from high-resolution wheels and
  precision touchpads. In two-page spread mode the flip steps by spread.
- A status bar with a page indicator and a go-to-page box. The box shows the
  current page and the document's page count, tracks every way of moving through
  the document, and jumps to a page typed into it. A page outside the document
  is refused and the box reverts — no dialog. Escape reverts and returns to the
  page; the mouse wheel keeps working while the box has focus.

### Changed

- Zoom now changes what you see. Zoom In / Zoom Out were previously inert: the
  zoom level was compared against a table in different units, and the paint path
  re-fitted every page to the window regardless. Pages also rendered at twice the
  needed resolution on 200% displays. The ladder now runs 25% to 800%
  (25 / 50 / 75 / 100 / 125 / 150 / 200 / 300 / 400 / 600 / 800).
- A zoom level you set by hand is reset to Fit Width when `session.json` is upgraded
  to version 2. Version 1 counted that number in device pixels per PDF point; version
  2 counts it in device-independent pixels, so on a high-DPI display the same number
  means a different size and cannot be carried across. Fit Width and Fit Page carry
  over untouched — they are re-derived from the window on restore.
- A render result now carries the page, slot and submission it belongs to, so a
  pixmap for a page the reader has already left is dropped instead of painted.

### Fixed

- Scroll position survives a re-render. Panning to the middle of a page and then
  zooming, resizing the window, toggling a side pane or toggling Invert Colors no
  longer snaps the view back to the top of the page.
- Per-tab scroll position is restored on tab switch. The position was captured and
  handed back correctly, then immediately discarded by the next render completion.
  Switching between a single-page tab and a two-page spread tab still starts at the
  top: the stored offset was measured in the other layout's geometry, so carrying it
  across would put the page somewhere you did not leave it.
- Search navigation centres the hit against the page it actually landed on. The
  scroll was previously computed from the outgoing page's height, which put the
  hit off-screen on a tall page.
- Switching between two tabs that are both in two-page spread mode no longer shows
  the previous document's right-hand page until a new render arrives.
- The thumbnail highlight tracks the current page in spread mode, after a session
  restore, and after End in spread mode. Four navigation paths bypassed the
  page-change notification.

### Known limitations

- If saving the session is refused on exit, LitePDF offers to restore your tabs on
  the next launch even though you closed normally. Earlier versions always marked
  the exit clean; now the mark depends on the save succeeding, because clearing it
  after a refused save would mean the next launch silently discarded the older
  session file that is still on disk. A transient lock (antivirus, a backup agent)
  costs you one extra prompt. If `session.v1.bak` is permanently locked, every save
  is refused and the prompt returns on every launch until that clears.
- The status bar has no hide toggle. It occupies a strip at the bottom of the
  window whenever a document is open.
- The page box is reachable by mouse only. There is no Ctrl+G, and Tab does not
  move focus into it.

### Note

- `session.json` is upgraded to version 2 on first save. Your previous file is kept
  as `session.v1.bak` in the same folder. Version 2 cannot be read by LitePDF 1.2.0
  or earlier, so if you roll back, restore that backup to keep your tabs.

## [1.2.0] — 2026-06-22 — CJK system-font loader (8 MB exe)

### Changed
- **CJK now renders from Windows system fonts.** The embedded ~4.84 MB CJK
  font (Droid Sans Fallback Full) was dropped; CJK text is resolved at render
  time from the matching installed Windows family — PMingLiU / SimSun / MS
  Mincho / Batang for serif, Microsoft JhengHei / YaHei / Yu Gothic / Malgun
  Gothic for sans — via a DirectWrite loader. `litepdf.exe` shrinks from
  12.31 MB to 7.25 MB.
- Changing the search query now cancels the previous query's in-flight page
  scan mid-page, instead of only discarding its stale results once finished.
  Each search generation owns its own abort token, so a superseded worker
  stops promptly rather than scanning a now-irrelevant page to completion.

### Known limitations
- On a Windows install lacking the relevant CJK family (Windows N, debloated,
  or no language pack), CJK runs render as `.notdef` tofu — never blank or
  crashing (a base14 last-resort guarantees the page still renders). The Han
  script-fallback path (a non-CJK base font hitting a CJK codepoint) renders
  notdef, as non-CJK scripts have since v1.1.0.

## [1.1.0] — 2026-06-17 — Search: case-sensitive, regex, and whole-word

### Added
- **Search: case-sensitive, regex, and whole-word.** The FindBar and cross-tab
  results panel gain Aa / .* / W toggles. Regex uses ECMAScript syntax and runs
  on Enter; literal / case / whole-word search remain live as you type.

### Changed
- Search can abort an in-progress page scan mid-page (the matcher checks a
  cancel flag each step). Closing a tab or ending the session cuts an
  in-flight scan short immediately; changing the query supersedes stale
  in-flight results via a generation epoch.

### Known limitations
- Whole-word boundaries are ASCII-only (accented / CJK words are best-effort).
- A catastrophic-backtracking regex cannot be interrupted mid-match.

## [1.0.0-phase12] — 2026-06-16 — Release hardening (v1.0)

First stable release. Rolls up Phase 11 (MuPDF 1.27 upgrade + binary-size prune)
and Phase 12 (release hardening: crash-safe session restore).

### Added
- **Crash-safe session restore.** After an abnormal exit (crash, force-kill), the
  next launch offers to restore the previously open tabs, reopening them
  sequentially in saved order with each tab's page and zoom, and re-prompting for
  the password of any encrypted tab. A clean exit — including a real OS
  shutdown/logoff (`WM_ENDSESSION`) — clears the marker and never prompts.
- **Crash minidump.** An unhandled exception writes a bounded minidump to
  `%LOCALAPPDATA%\LitePDF\crashes\` (newest 5 retained), re-entrancy-guarded.
- **Debounced auto-save** of the open tab set, active tab, per-tab page + zoom,
  and window placement, so the restore set always reflects recent state.
- **Shipped debug symbols.** Release builds now emit `litepdf.pdb` (exe size
  unchanged) and the release publishes `litepdf-symbols-<version>.zip`, so crash
  minidumps from the released build resolve to named frames, not module+offset.
- **Installer keep/delete prompt.** Uninstall asks whether to also remove
  `%LOCALAPPDATA%\LitePDF` (settings / session / crash logs); the default keeps it.

### Fixed
- Pages render on an opaque white background instead of black for documents that
  do not paint their own page background.
- Closing the active tab (middle tab / `Ctrl+W`) now repaints the canvas to the
  new active tab immediately, instead of leaving the closed tab's page on screen
  until a manual tab switch (#33).
- After crash-restore, the canvas shows the saved-active tab's page immediately
  rather than the last-restored tab's page until a manual switch (#35).
- CBZ rendering verified end-to-end with a render regression test (PNG + JPEG);
  the earlier "blank/black page" was a degenerate 1×1-pixel test fixture, not a
  code defect — real comics render correctly (#32).

### Changed
- Upgraded MuPDF 1.24.11 → 1.27.2. Search source/output is unchanged; this is a
  behavior-identical dependency landing (Tier-1 case-sensitive search activation
  is deferred to a later phase).
- Reduced `litepdf.exe` from 18.25 MB to 12.25 MB by pruning non-CJK Noto
  fallback fonts (`TOFU_NOTO`) and unused MuPDF features (barcode / brotli /
  hyphen / office and the non-allowlist document handlers MOBI / HTML / TXT /
  IMG). The shipped formats (PDF / EPUB / CBZ / XPS / FB2 / SVG) and CJK font
  coverage are unaffected.
- Latin/Base14 PDF rendering has a benign sub-pixel anti-aliasing shift under
  1.27.2 (no content change; documented as spike M4 in
  `docs/superpowers/plans/2026-06-08-mupdf-1.27-spike-findings.md`). CJK
  rendering is byte-identical to 1.24.11.

### Removed
- Non-CJK Noto fallback glyphs. PDFs that do NOT embed their fonts and use
  non-Latin/non-CJK scripts (Arabic, Hebrew, Thai, Indic, …) now render missing
  glyphs instead of a Noto fallback. CJK, Latin (Base14), and font-embedded PDFs
  are unaffected.

### Notes
- Milestone: v1.0 — first stable, non-prerelease build.
- Phase 12 plan: [docs/superpowers/plans/2026-06-11-phase-12-release-hardening.md](docs/superpowers/plans/2026-06-11-phase-12-release-hardening.md)
- Known issue (deferred post-1.0): the `Ctrl+=`/`Ctrl+-`/`Ctrl+0` and
  `PgUp`/`PgDn` keyboard accelerators are inert (#34); use the View menu,
  arrow keys, or `Ctrl`+mouse-wheel.

## [0.0.12-phase10] — 2026-06-01 — Installer

### Added
- **Inno Setup installer** (`litepdf-setup-<version>.exe`): per-user by default
  (no UAC), opt-in per-machine. Optional file associations for `.pdf` (red
  document icon) / `.epub` / `.cbz` / `.xps`, an "Open with LitePDF" context
  menu entry, and Default-Programs capability registration. License page is an
  informational AGPL + third-party disclosure (no agree/disagree gate).
- **Portable zip** (`litepdf-portable-<version>.zip`): the self-contained
  `litepdf.exe` plus `LICENSE` and `README.md`.
- **Source tarball** (`litepdf-<version>-source.tar.gz`): complete AGPL
  corresponding source including the MuPDF submodule.
- **Tag-triggered release workflow** (`.github/workflows/release.yml`): builds
  Release, asserts static CRT, runs the version-sync gate + unit tests + smoke
  test, compiles the installer, archives source, verifies the tarball is
  buildable, and publishes a GitHub prerelease with all three assets.
- Expanded the §8.5.6 third-party license inventory to all nine bundled
  libraries (MuPDF + eight static deps: FreeType, libjpeg, OpenJPEG, lcms2,
  MuJS, jbig2dec, Gumbo, zlib) with the mandatory FreeType (FTL) and libjpeg
  (IJG) attribution lines.

### Changed
- **Embedded Win32 version resource now derives from `VERSION` at build time.**
  `resources/litepdf.rc` became a `configure_file` template (`litepdf.rc.in`);
  CMake fills `FILEVERSION` / `PRODUCTVERSION` / `FileVersion` / `ProductVersion`
  from `PROJECT_VERSION`, so `litepdf.exe`'s embedded version can no longer drift
  from the canonical `VERSION` file. Added `CMAKE_CONFIGURE_DEPENDS` on `VERSION`
  so a bare `cmake --build` regenerates the resource instead of shipping a stale
  one.
- `scripts/check-version-sync.ps1` now also gates the version resource: it
  asserts the template stays parametric, verifies the generated `build/litepdf.rc`
  matches `VERSION` across all four version fields, fails loudly in CI when the
  generated resource is missing, and returns a deterministic exit code. Stays
  Windows PowerShell 5.1 compatible.

### Notes
- Spec: [docs/superpowers/specs/2026-06-01-phase-10-installer-design.md](docs/superpowers/specs/2026-06-01-phase-10-installer-design.md)
- Plan: [docs/superpowers/plans/2026-06-01-phase-10-installer.md](docs/superpowers/plans/2026-06-01-phase-10-installer.md)
- First public, downloadable release (pre-1.0; marked prerelease on GitHub).

[Compare 0.0.11-phase9…0.0.12-phase10](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.11-phase9...v0.0.12-phase10)

## [0.0.11-phase9] — 2026-05-31 — Icons

### Added
- **Application icon** (`IDI_APPICON`): a lightning-document mark wired to the
  main window class so `litepdf.exe` and its taskbar / title-bar entries show a
  branded icon instead of the Win32 default.
- **PDF-document icon** (`IDI_PDFDOC`): a red document variant embedded for the
  Phase 10 installer's file-type association.
- Seven sizes per variant (16 / 20 / 24 / 32 / 48 / 64 / 256 px) bundled into
  multi-resolution `.ico` files under `assets/icon/`, with a regenerate-on-demand
  pipeline (`regenerate.ps1` + `regenerate.py`, `resvg-py` + Pillow) driven from
  the SVG sources.

[Compare 0.0.10-phase8.5…0.0.11-phase9](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.10-phase8.5...v0.0.11-phase9)

## [0.0.10-phase8.5] — 2026-05-05 — Print support

### Added
- **Print support** via `PrintDlgEx`: page range, copies, scale modes
  (fit / actual / custom %), and 90° auto-rotate. Bound to `Ctrl+P`.
- **Mid-job cancel**: shared `PrintAbortFlag` plus `SetAbortProc` callback so
  cancellation is observed sub-page even when the printer driver buffers.
- **Pre-flight scale picker** dialog (`PrintProgressDlg` config mode), then
  modeless progress dialog driven by `PrintJob` between pages.
- New `src/printing/` module (`PrintGeometry`, `PrintRange`, `PrintAbortFlag`,
  `PrintJob`, `PrintProgressDlg`) — ~345 LOC.
- 13 new unit tests for geometry composition, page-range parsing, and abort
  flag semantics.

### Changed
- File menu now contains a `Print...` entry, grayed out until a document is open
  (`Document::is_ready()`).
- `Document` exposes `clone_context()` so the print loop can render on a
  cloned `fz_context` (MuPDF cross-thread requirement).

### Fixed
- `EndPage` failure and dialog-creation OOM now route through the same error
  matrix as render failures (T9).

### Notes
- Spec: [docs/superpowers/specs/2026-05-03-print-support-design.md](docs/superpowers/specs/2026-05-03-print-support-design.md)
- Plan: [docs/superpowers/plans/2026-05-03-print-support-phase8.5.md](docs/superpowers/plans/2026-05-03-print-support-phase8.5.md)
- Win32 / MuPDF / driver pitfalls hit during the ship are captured in
  `memory/reference_litepdf_win32_print_gotchas.md`.

[Compare 0.0.9-phase8…0.0.10-phase8.5](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.9-phase8...v0.0.10-phase8.5)

## [0.0.9-phase8] — 2026-05-04 — Tier 3 completion

### Added
- **Encrypted PDFs**: modal password prompt with 3-attempt retry.
- **ePub / CBZ / XPS** opening via MuPDF's existing format support.
- **Invert colors** per-tab dark-mode toggle (`Ctrl+Shift+I`).
- **Two-page spread** book-style layout with cover-page rule (`Ctrl+Shift+D`).
- README refresh covering the full Phase 8 feature set, keyboard shortcuts,
  and smoke-test harness ([#9](https://github.com/jeffchen1981-fu/litepdf/pull/9)).

### Notes
- Tier 3 feature-complete per design §2; everything left for v1.0 is hardening.
- Plan: [docs/plans/2026-05-01-phase-8-tier3-completion.md](docs/plans/2026-05-01-phase-8-tier3-completion.md)
- Three-layer stack review log: [docs/plans/2026-05-01-phase-8-review-log.md](docs/plans/2026-05-01-phase-8-review-log.md)

[Compare 0.0.8-phase7…0.0.9-phase8](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.8-phase7...v0.0.9-phase8)

## [0.0.8-phase7] — 2026-04-27 — Thumbnails

### Added
- **Thumbnail pane** (owner-draw ListView, lazy render, F4 toggle), hidden by
  default. Mutually exclusive with the outline pane.
- `ThumbnailModel` (pure-logic geometry), `ThumbCache` (HBITMAP LRU), and
  `ThumbnailRenderer` (reuses `RenderEngine` + cancellable task drain).
- `RenderEngine::bypass_cache` flag for thumbnail-only renders that should not
  pollute the page LRU.
- DPI-aware thumb tile sizing (`set_tile_dip`) with `WM_DPICHANGED` plumbing.

### Changed
- `SplitterCore` extracted ahead of Phase 7 so vertical and horizontal
  splitters share the same drag/clamp logic ([#4](https://github.com/jeffchen1981-fu/litepdf/pull/4)).
- Outline pane (F5) and thumbnail pane (F4) are mutually exclusive — opening
  one closes the other.

### Fixed
- `toggle_outline` now populates from the active view before showing.
- `WM_DPICHANGED` dispatches to all tabs' thumb panes, not just the active one.
- `ThumbnailModel::set_tile_dip` clamps to ≥ 1 dip.
- Phase-7 polish round (5 reviewer follow-ups + first-F5 OutlinePane fix,
  [#5](https://github.com/jeffchen1981-fu/litepdf/pull/5)).

[Compare 0.0.7-phase6…0.0.8-phase7](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.7-phase6...v0.0.8-phase7)

## [0.0.7-phase6.1-indoc] — 2026-04-25

### Added
- In-document find polish: FindBar visibility against white PDF backgrounds
  (`WS_CLIPSIBLINGS` / `WS_CLIPCHILDREN`).
- ResultsPanel stale-count refresh when `page_hits` changes.

### Fixed
- `Document::Impl::doc_mutex` serializes `impl_->ctx` access (eliminates
  cross-thread MuPDF context race surfaced by cross-tab search).
- Open-failed `MessageBox` now includes the failing path.

## [0.0.7-phase6] — 2026-04-25 — Search

### Added
- **In-document find** (`Ctrl+F`) with hit highlighting + `F3` / `Shift+F3`
  next/previous.
- **Cross-tab search** (`Ctrl+Shift+F`) with a dockable ResultsPanel (`F6`).
- Click-to-navigate from search hits.

### Notes
- Plan: [docs/plans/2026-04-24-phase-6-search.md](docs/plans/2026-04-24-phase-6-search.md)
- Design: [docs/plans/2026-04-24-phase-6-search-design.md](docs/plans/2026-04-24-phase-6-search-design.md)

[Compare 0.0.6-phase5.4…0.0.7-phase6](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.6-phase5.4...v0.0.7-phase6)

## [0.0.6-phase5.4] — 2026-04-22 — Tab strip polish

### Changed
- Owner-draw tab strip with hover/active styling and a balanced close-button
  hit area ([#1](https://github.com/jeffchen1981-fu/litepdf/pull/1)).

## [0.0.6-phase5.3] — 2026-04-19

### Fixed
- `I-A` close-during-render race resolved (per-render context escrow lifetime
  documented in plan).

## [0.0.6-phase5.2] — 2026-04-19

### Notes
- Per-render escrow verification record (manual stress pass, no code change).

## [0.0.6-phase5.1] — 2026-04-18

### Notes
- Phase-5 follow-up: `Done-when` wording + `I-2` residual race documented in
  the plan.

## [0.0.6-phase5] — 2026-04-18 — Multi-tab

### Added
- **Multi-tab** support with `TabManager`, per-tab `Document` / `PageCache`,
  and single-instance IPC so a second `litepdf.exe` opens the file in the
  existing window.
- `Ctrl+Tab` / `Ctrl+Shift+Tab` cycling and `Ctrl+1..9` direct tab jumps.

### Changed
- MRU paths canonicalized before storage to dedupe cross-case Windows paths.
- About dialog and `VERSIONINFO` resource bumped to v0.0.6.

[Compare 0.0.5-phase4.1…0.0.6-phase5](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.5-phase4.1...v0.0.6-phase5)

## [0.0.5-phase4.1] — 2026-04-16

### Fixed
- MRU separator placement: separators now bracket entries dynamically so an
  empty MRU shows the right menu shape.

## [0.0.5-phase4] — 2026-04-16 — Outline + MRU

### Added
- **Outline / bookmarks** pane (F5) with click-to-jump navigation backed by
  `Document::outline()`.
- **MRU**: recent files in the File menu, persisted across runs.
- **Drag-and-drop** open from Explorer.
- Smoke test extended to cover `bookmarks.pdf` outline fixture.

[Compare 0.0.4-phase3.1…0.0.5-phase4](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.4-phase3.1...v0.0.5-phase4)

## [0.0.4-phase3.1] — 2026-04-16

### Fixed
- `std::once_flag` lifetime in window class registration.
- Long-path support in the open dialog.
- About-dialog text and zoom-doc wording.

## [0.0.4-phase3] — 2026-04-16 — Minimal viewer (Tier 1)

### Added
- **MainWindow + PdfCanvas** with Direct2D blit pipeline.
- Keyboard navigation (PgUp/PgDn/Home/End), zoom (`Ctrl+=` / `Ctrl+-` /
  `Ctrl+0`), and drag-drop file open.
- Cold-start budget verified ≤ 1 s on the HDD fixture.
- First demoable build: opens a PDF, renders pages, navigates, zooms.

[Compare 0.0.3-phase2…0.0.4-phase3](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.3-phase2...v0.0.4-phase3)

## [0.0.3-phase2] — 2026-04-16 — RenderEngine + PageCache

### Added
- **RenderEngine** thread pool with priority queue and cancellation support.
- **PageCache** two-level (L1 in-memory pixmap + L2 background-prefetch) with
  LRU eviction.
- `fz_pixmap` output target.
- Stress test: 1000 sequential page renders under the 25 MB RAM cap.

[Compare 0.0.2-phase1.1…0.0.3-phase2](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.2-phase1.1...v0.0.3-phase2)

## [0.0.2-phase1.1] — 2026-04-15

### Fixed
- Four post-tag cleanup commits addressing Phase 1 code review (refcount
  discipline, error-path tightening, Unicode-path test).

## [0.0.2-phase1] — 2026-04-15 — Document core

### Added
- **MuPDF-backed `Document`** wrapper with format detection (PDF / ePub / CBZ
  / XPS), page count, text extraction, and outline parsing.
- Headless CLI that opens fixtures and prints metadata.
- ≥ 80 % unit-test coverage on `core/Document.*`.

[Compare 0.0.1-phase0…0.0.2-phase1](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.1-phase0...v0.0.2-phase1)

## [0.0.1-phase0] — 2026-04-15 — Bootstrap

### Added
- CMake project scaffold + MuPDF submodule wiring.
- Hello-world Win32 window with `WIN32_LEAN_AND_MEAN` and DPI-aware manifest.
- GitHub Actions CI (configure + build + ctest) green on `windows-latest`.
- Cold-start ≤ 500 ms on an empty window.

[Compare initial commit…0.0.1-phase0](https://github.com/jeffchen1981-fu/litepdf/compare/v0.0.1-phase0)

[Unreleased]: https://github.com/jeffchen1981-fu/litepdf/compare/v1.12.0...HEAD
[0.0.12-phase10]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.12-phase10
[0.0.11-phase9]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.11-phase9
[0.0.10-phase8.5]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.10-phase8.5
[0.0.9-phase8]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.9-phase8
[0.0.8-phase7]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.8-phase7
[0.0.7-phase6.1-indoc]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.7-phase6.1-indoc
[0.0.7-phase6]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.7-phase6
[0.0.6-phase5.4]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.6-phase5.4
[0.0.6-phase5.3]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.6-phase5.3
[0.0.6-phase5.2]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.6-phase5.2
[0.0.6-phase5.1]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.6-phase5.1
[0.0.6-phase5]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.6-phase5
[0.0.5-phase4.1]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.5-phase4.1
[0.0.5-phase4]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.5-phase4
[0.0.4-phase3.1]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.4-phase3.1
[0.0.4-phase3]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.4-phase3
[0.0.3-phase2]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.3-phase2
[0.0.2-phase1.1]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.2-phase1.1
[0.0.2-phase1]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.2-phase1
[0.0.1-phase0]: https://github.com/jeffchen1981-fu/litepdf/releases/tag/v0.0.1-phase0
