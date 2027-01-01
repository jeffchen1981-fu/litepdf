#pragma once

// core::DocumentView — per-tab container bundling a Document with its
// RenderEngine, PageCache, a UI-thread fz_context* clone (D3), and
// (Phase 6) a per-tab SearchSession.
// Phase 3 Task 4. UI-agnostic: the Win32 MainWindow / PdfCanvas built
// on top of this in later Phase 3 tasks owns one DocumentView per tab.
//
// Lifetime contract (enforced by ~DocumentView):
//   1. SearchSession destructed first — drops the strong ref to its
//      internal State; any in-flight worker task still holds its own
//      shared_ptr copy, so State survives until workers finish, but the
//      session-side observer no longer sees updates.
//   2. RenderEngine destructed second — joins worker threads, so no
//      worker can still be touching the cache afterwards.
//   3. PageCache destructed third — drops any pixmaps / display lists
//      still in L1/L2 using the cache fz_context.
//   4. UI-thread fz_context dropped fourth.
//   5. Document cleaned up last via unique_ptr — SearchSession keeps a
//      `const Document&` (page_count() and query_compiles() on the UI
//      thread), so Document must outlive the session. In-flight search
//      tasks of an Own session do not touch Document (#130): they use only
//      the session's own context, document and mutex. A shared session's
//      tasks (#229) DO: they scan Document's own document under its gate,
//      as a shared engine's workers render from it. ~SearchSession drains
//      every task and ~RenderEngine joins every worker before Document
//      goes. Because ~SearchSession drains every task,
//      nothing of the session's is left running on the dispatcher once
//      the session is gone; the dispatcher (owned above DocumentView, in
//      MainWindow, and outliving every tab) only has to outlive the
//      session. Document outliving the session is guaranteed by
//      declaring SearchSession AFTER Document in Impl so it destructs
//      FIRST.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <windows.h>  // HINSTANCE / HWND — Phase 7 Task 8 ensure_thumb_pane.

#include "core/Document.hpp"
#include "core/PageCache.hpp"     // kDefaultL1BudgetBytes (MuPDF-free)
// (#55) RenderEngine::RenderToken is a nested type and cannot be
// forward-declared. RenderEngine.hpp is MuPDF-free.
#include "core/RenderEngine.hpp"
#include "core/DocumentShare.hpp"
#include "core/SelectionExtraction.hpp"
#include "core/TextSelection.hpp"
#include "core/detail/PrefetchPlan.hpp"  // TravelDirection (standard library only)
#include "core/detail/ViewRotation.hpp"  // Rotation (#53)

// Forward decls — keep this header MuPDF-free. Callers that need to
// fz_drop_pixmap the ref delivered to a RenderCb will include
// <mupdf/fitz.h> on their own.
struct fz_pixmap;
struct fz_context;

namespace litepdf::app { class ISearchDispatcher; }
namespace litepdf::ui  { class ThumbnailPane; }

namespace litepdf::core {

class RenderEngine;
class PageCache;
class SearchSession;
class ThumbCache;
class ThumbnailRenderer;

class DocumentView {
public:
    enum class ZoomMode { FitWidth, FitPage, Custom };

    // Takes ownership of an already-opened Document. Constructs the
    // per-tab cache + engine + UI-thread context clone + SearchSession.
    // `dispatcher` must outlive this DocumentView (MainWindow owns one
    // ThreadPoolDispatcher for all tabs — see Phase 6 design §4 D5).
    // Throws std::runtime_error if `doc` is not opened (clone_context
    // returns null) or if context cloning fails (e.g. OOM).
    // `password` is the one `doc` was authenticated with, or none if it
    // needed none; the render workers (#126) and the search session (#130)
    // authenticate their own documents with it and do not keep it. Also
    // throws std::runtime_error if one of them fails to open or
    // authenticate its document. std::optional, not a bare string_view, so
    // a worker count passed in its place fails to compile instead of a
    // literal 0 converting to string_view(nullptr) (see RenderEngine.hpp).
    // `l1_budget_bytes` bounds the cache's L1 pixmaps by bytes as well as
    // by count, and decides which neighbours are prefetched (#49).
    // `share` (#229) goes to both the render engine and the search session:
    // DocumentShare::Own (default) has each open `doc`'s file again, with the
    // password; Shared has them open nothing and borrow `doc`'s own document
    // under its gate, so the tab keeps one copy (ui::make_document_view
    // decides: an FB2 with no password). Shared ignores `password`.
    explicit DocumentView(Document doc,
                          litepdf::app::ISearchDispatcher& dispatcher,
                          std::optional<std::string_view> password = std::nullopt,
                          std::size_t num_workers = RenderEngine::kDefaultWorkers,
                          std::size_t l1_capacity = kDefaultL1Capacity,
                          std::size_t l2_capacity = kDefaultL2Capacity,
                          std::size_t l1_budget_bytes = kDefaultL1BudgetBytes,
                          DocumentShare share = DocumentShare::Own);

    // The cache's entry counts when the caller names none.
    static constexpr std::size_t kDefaultL1Capacity = 5;
    static constexpr std::size_t kDefaultL2Capacity = 10;
    ~DocumentView();

    DocumentView(const DocumentView&)            = delete;
    DocumentView& operator=(const DocumentView&) = delete;
    DocumentView(DocumentView&&)                 = delete;
    DocumentView& operator=(DocumentView&&)      = delete;

    int  page_count() const;
    // The render engine's worker count, as constructed (#229).
    std::size_t render_workers() const noexcept;
    // The render engine's own document opens (RenderEngine::documents_opened):
    // one per worker, or 0 when shared (#229). Test observability.
    std::size_t render_documents_opened() const noexcept;
    int  current_page() const noexcept;
    // Clamps to [0, page_count-1]. A change of page -- in two columns, of row --
    // drops the text slot; unless the view is continuous or the zoom is Custom,
    // a change also re-derives the fit for the new page.
    bool set_current_page(int idx);

    // (#55) The continuous-scroll strip. While on, a page change does not
    // re-derive the fit: the whole strip has one zoom, refit only at fit
    // events (spec §4.3). Default off. UI thread only.
    void set_continuous(bool on) noexcept;
    bool continuous() const noexcept;

    // (#55) Every page's size, sized once and kept for the life of the view
    // (spec §4.4). A page whose size cannot be read takes page 0's size, and
    // page 0 unreadable gives US Letter (612 x 792 pt); a size failure never
    // throws. Those stand-ins are this list's own: the prefetch plan's size
    // cache (#49) still sees such a page as unknown. The sizing is still once;
    // the reported frame follows rotation() (#53 spec §3.3): width and height
    // swap at a quarter or three-quarter turn, stand-ins included. The
    // returned list stays valid until the next rotate_*(). UI thread only.
    const std::vector<PageSize>& page_sizes();

    // (#194) One page's size, or nothing when it has none to use: out of range,
    // not usable, or unreadable. Sizes only that page, through the cache the fit
    // already reads, so a spread's pair is sized by the time it renders. Never
    // throws, so the paint path can ask. A failure is not cached: a later call
    // tries again. Unlike page_sizes() there is no stand-in. The size is in
    // the view frame: it follows rotation() as page_sizes() does. UI thread only.
    std::optional<PageSize> known_page_size(int page) noexcept;

    // (#167) Whether `page` has a usable size of its own in the size cache, rather
    // than a stand-in in page_sizes(). Reads the cache only, never the document, so
    // call page_sizes() first. UI thread only.
    bool has_own_size(int page) const noexcept;

    // (#53) The view rotation, clockwise in quarter turns. Per tab; default
    // {0}. A turn only records the new value: it cancels no render and touches
    // no size cache. The turned page_sizes() list is rebuilt lazily by the
    // next page_sizes() call. UI thread only.
    [[nodiscard]] Rotation rotation() const noexcept;
    void rotate_cw() noexcept;
    void rotate_ccw() noexcept;

    // (#276) Two-page view puts the lower-numbered page of a pair on the right.
    // Per tab, not saved; starts as the document asks (Document::
    // reads_right_to_left). A single page looks the same either way. Setting it
    // only records the value: PdfCanvas::set_right_to_left is what the command
    // calls. UI thread only.
    [[nodiscard]] bool right_to_left() const noexcept;
    void set_right_to_left(bool on) noexcept;

    // Test seam: the full sizing pass of page_sizes() has run.
    [[nodiscard]] bool strip_sized() const noexcept;

    ZoomMode zoom_mode() const noexcept;

    // User-facing magnification. 1.0 means ONE PDF POINT MAPS TO ONE DIP -- the
    // conventional 96-dpi screen ratio browsers also call 100%. It is not
    // physical actual size: a PDF point is 1/72 inch, so 1.0 renders at 0.75x
    // ruler size. The status bar shows it as a percentage (#57).
    float zoom_pct() const noexcept;

    // Point -> PIXEL factor handed to MuPDF (fz_scale) and used as part of the
    // PageCache L1 key. This is the ONLY place the display dpi is applied; the
    // shipped code applied it here AND at every caller, rendering 2x oversized
    // at 200% scaling.
    float render_scale() const noexcept;

    // Set the viewport and, for FitWidth/FitPage, re-derive zoom_pct_ from it.
    // Custom leaves the percentage frozen.
    //
    // The viewport is in DEVICE PIXELS -- the raw GetClientRect extent. The
    // parameter names say _px because the shipped signature named them _dip
    // while every caller passed pixels, which is how the double-dpi defect got
    // in. `dpi` is the window dpi from GetDpiForWindow.
    //
    // `pair_page` is the other page of a two-page spread, or -1 in single-page
    // mode. When set, the fit uses max(width) and max(height) of the two pages
    // so one shared render scale fits both slots; a spread of unequal pages
    // would otherwise overflow the slot whose page is larger.
    //
    // A page that cannot be sized stays out of the fit, and this never throws
    // for one: the fit is the other page's, or when neither has a size page 0's,
    // or US Letter if page 0 has none either.
    //
    // A viewport with no area (a minimised window) is stored but not fitted: the
    // percentage stays as it was until the next call with a real size.
    //
    // Thread-safety: UI thread only, unchanged from the shipped contract. The
    // derived percentage is read by request_render() to build the CTM; all
    // callers set the viewport before requesting a render in the same message
    // handler, so a worker never observes a torn read.
    void set_viewport(float viewport_w_px, float viewport_h_px,
                      float dpi, int pair_page = -1);

    // Switch fit mode, re-deriving the percentage from the stored viewport.
    void set_zoom_mode_fit_width();
    void set_zoom_mode_fit_page();

    // Directly set a Custom percentage (session restore, and tests). Clamps to
    // the preset span [0.25, 8.0]; non-finite inputs clamp into range. Does not
    // require viewport dims.
    void set_zoom_pct(float pct) noexcept;

    // Step through preset percentages
    // {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0}.
    // Both switch the mode to Custom and return true iff the percentage changed.
    //
    // The table is percentages, which is what the shipped code got wrong: it
    // compared these values against a render scale that was routinely above 12,
    // so zoom_in() never found a larger rung and was a permanent no-op.
    bool zoom_in();
    bool zoom_out();

    // Submit a render through the engine. Callback fires on a worker
    // thread per D2 (pix + worker_ctx) — see RenderEngine.hpp.
    using RenderCb = std::function<void(fz_pixmap*, fz_context*)>;
    void request_render(int page, RenderCb on_complete);

    // ------------------------------------------------------------------
    // (Phase 8 D7/D9) Per-tab "Invert Colors" toggle.
    //
    // When on, all subsequent render requests submitted via this view
    // carry RenderRequest::invert = true, which causes the engine to
    // channel-invert the pixmap (fz_invert_pixmap) before caching it.
    // The L1 cache stores the inverted and non-inverted pixmaps for the
    // same (page, scale) under separate keys, so toggling does not
    // invalidate the previous-polarity cache entries.
    //
    // Default off; not persisted across app restarts (D9). Per-tab so
    // each open document keeps its own preference. UI thread only.
    bool invert_colors() const noexcept;
    void set_invert_colors(bool on);

    // ------------------------------------------------------------------
    // (Phase 8 D10) Per-tab "Two-Page Spread" layout toggle.
    //
    // Layout-only: the engine still renders single pages. PdfCanvas
    // submits two requests (left + right) when this flag is on and
    // blits both side-by-side. Page navigation steps by 2; the
    // cover-page rule (page 0 alone) is honored. Default off, per-tab,
    // not persisted across restarts (D9 scope reuse).
    bool dual_page() const noexcept;
    void set_dual_page(bool on);

    // ------------------------------------------------------------------
    // (#52) This tab's text selection -- at most one (spec §2, model "1b").
    //
    // Document-bound state, so it lives here beside current_page and the zoom,
    // and a tab switch carries it with no code in MainWindow. It also survives
    // a page change: it is cleared only by the canvas (the next click, a new
    // drag) or by clear_selection(). Not persisted to session.json. UI thread
    // only.
    const std::optional<TextSelection>& selection() const noexcept;
    void set_selection(TextSelection selection);
    void clear_selection() noexcept;

    // #258 D10: bumped by every set_selection and clear_selection (an empty
    // selection's clear too); 0 at construction. Each bump also cancels the
    // text extractor, so a dead selection's queued tasks never build a page.
    std::uint64_t selection_generation() const noexcept;

    // #258: starts the background extraction for a whole selection, tagged with
    // the current generation. A no-op unless the selection has a value and is
    // `whole`. `built_page` is the page whose span the caller built
    // synchronously (skipped; not necessarily current_page()); `visible_pages`
    // are swept first (D7).
    void start_extraction(int built_page, const std::vector<int>& visible_pages);

    // #258 D12: forwards to SearchSession::set_on_extraction_update. The
    // callback may run on a pool thread, so it must only post to the UI thread.
    // Spelled std::function because this header only forward-declares
    // SearchSession (SearchSession::OnUpdate cannot be named here).
    void set_on_extraction_update(std::function<void()> cb);

    // What absorb_extracted() took in: the pages it inserted and the batch's end.
    struct AbsorbResult {
        std::vector<int> pages;
        ExtractionEnd    end = ExtractionEnd::Running;
    };

    // #258 D10: takes the extractor's batch. When the selection has a value and
    // the batch's generation equals selection_generation(), each span is
    // try_emplace'd (an entry already there is kept) and the inserted pages are
    // returned with the batch's end; otherwise no pages and Running. Never bumps
    // the generation. Never throws: an exception while taking or inserting is
    // reported as ExtractionEnd::Failed (pages inserted so far are returned).
    AbsorbResult absorb_extracted() noexcept;

    // Bulk cancel on rapid nav (Phase 3 Task 11 wiring).
    void cancel_stale_renders(int keep_priority_threshold);

    // The tab is being left: cancel its queued P1 prefetch and P3 thumbnails
    // (RenderEngine::cancel_background). Queued P0 renders run on.
    void cancel_background_renders();

    // (#159) The tab is being left: drop its L1 pixmaps except those of
    // `page` and `other_page` (-1 for none) at the current render scale and
    // polarity. A background tab then holds what it shows, not a whole L1
    // budget, and switching back is still an L1 hit. Until this view's next
    // render request, L1 admits only those pages, so a render already running
    // cannot refill it (PageCache::retain_l1_pages). UI thread only.
    void trim_l1_for_background(int page, int other_page = -1);

    // (#159, #55) The same for a set of pages -- a continuous-scroll tab
    // keeps every page it shows. Overload trap as PageCache::retain_l1_pages:
    // pass an explicitly constructed std::vector<int>, never {} or {page}.
    void trim_l1_for_background(const std::vector<int>& pages);

    // Phase 3 Task 11: cancel queued P1/P3 work, submit P0 for `page`
    // with the caller's callback, and submit P1 prefetch for prev/next
    // pages with drop-only callbacks. The pixmaps land in PageCache
    // automatically at the engine level, so the next PgUp/PgDn is
    // served from cache.
    //
    // (#98) Iff `on_text` is given and wants_text_prefetch(page), the P0
    // request (never the P1 neighbours) also asks the worker for the page's
    // text: `on_text` then runs on the worker with the handle, which the
    // caller posts to the UI thread for offer_text(). The worker may skip
    // the build (spec §3.3); not getting `on_text` is always allowed. In two
    // columns this call submits without text (#167): it has no drop callback.
    using TextCb = std::function<void(Document::TextPage)>;
    // (#167) Called on the worker with the serial of a request whose text build
    // was skipped; the caller posts it to the UI thread for text_dropped().
    using TextDroppedCb = std::function<void(std::uint64_t)>;
    void request_render_with_prefetch(int page, RenderCb on_current_complete,
                                      TextCb on_text = {});

    // (#55) One strip page render at `priority`, at the current render scale
    // and polarity. Releases the background L1 pin first, as both requests
    // above do (#159), and cancels nothing. `cancel_flag` becomes the
    // returned token's flag: storing true to it cancels the request, with no
    // live engine needed (#117). Iff `on_text` is given and
    // wants_text_prefetch(page), the request also asks for the page's text,
    // as request_render_with_prefetch's P0 does (#98). In two columns (#167)
    // the text also needs `on_text_dropped` and a page of current_row().
    RenderEngine::RenderToken request_page_render(
        int page, int priority, RenderCb on_complete,
        std::shared_ptr<std::atomic<bool>> cancel_flag, TextCb on_text = {},
        TextDroppedCb on_text_dropped = {});

    // (#55) Cancel queued thumbnail renders (P3) only; the strip's P0 and P1
    // requests run on.
    void cancel_thumbnail_renders();

    // ------------------------------------------------------------------
    // (#98) The per-tab text slot (spec §3.5): the text of the current page, or
    // in two columns (#167) of both pages of its row. Dropped on a change of
    // page (of row), and on entering or leaving two columns; dies with the tab.
    // A handle in the slot is never replaced. UI thread only.

    // (#167) The two-column strip: dual_page && continuous.
    [[nodiscard]] bool two_column() const noexcept;

    // (#167) The pages whose text the slot holds: in two columns the current
    // page's row, ascending, one or two pages; else the current page alone.
    [[nodiscard]] std::vector<int> current_row() const;

    // The slot holds `page`'s text.
    [[nodiscard]] bool has_text_for(int page) const noexcept;

    // A render of `page` should ask for its text: not the paged spread, and the
    // slot does not hold it yet. Public for the unit tests.
    [[nodiscard]] bool wants_text_prefetch(int page) const noexcept;

    // A worker-built handle arriving on the UI thread. Kept iff it is valid,
    // for a page of current_row() the slot does not hold; otherwise dropped.
    void offer_text(Document::TextPage t);

    // `page`'s text for a selection press or Select All: a share of the
    // slot's handle when it holds `page`, else a synchronous build (today's
    // path), which fills the slot when `page` is in current_row(). Empty
    // when the build fails; callers must tolerate that.
    [[nodiscard]] Document::TextPage text_for(int page);

    // (#168) text_for calls that reached Document::text_page -- a build,
    // successful or not -- counted just before the call. A share of the
    // slot does not count. UI thread only; test observability.
    [[nodiscard]] std::size_t sync_text_builds() const noexcept;

    // A queued request may still deliver `page`'s text. Read by the continuous
    // strip's text request (#55, spec 5.2) and by the tests.
    [[nodiscard]] bool text_pending_for(int page) const noexcept;

    // What queued requests' text is keyed by: the page, or in two columns the
    // row's left page; -1 for none. Test observability only.
    [[nodiscard]] int text_wanted_key() const noexcept;

    // (#167) The request with `serial` had its text build skipped. Forgets the
    // pending page that serial entered and returns it; nullopt, and no change,
    // for any other serial.
    std::optional<int> text_dropped(std::uint64_t serial);

    // (#167) Two columns: forgets every pending text request and keeps the
    // slot, for a caller that will ignore their callbacks. One column: nothing.
    void forget_row_text_requests();

    // (#49) Render requests queued in this view's engine and not yet taken by
    // a worker, cancelled ones included. Test observability only.
    [[nodiscard]] std::size_t queued_render_count() const noexcept;

    // (#164) The direction the next single-page prefetch uses. Test
    // observability only.
    [[nodiscard]] TravelDirection prefetch_travel() const noexcept;

    // (#55) Renders this view's engine has started: not cancelled before a
    // worker took them, not served from L1, not thumbnails. Test observability
    // only.
    [[nodiscard]] std::size_t renders_started() const noexcept;

    // (#159) L1 entries this view's cache holds, and whether one is `page` at
    // the current render scale and polarity. Test observability only.
    [[nodiscard]] std::size_t l1_entry_count() const;
    [[nodiscard]] bool l1_holds(int page) const;

    // (#55) Whether L1 holds `page` at the current render scale and polarity.
    // Unlike l1_holds it leaves the entry's LRU recency alone, so the strip
    // scheduler can ask without reordering L1 (PageCache::l1_contains).
    [[nodiscard]] bool l1_contains(int page) const;

    // (#55) The L1 limits this view was constructed with: the entry count and
    // the byte budget. The strip scheduler reads them so prefetch only fills
    // what L1 can hold beside the visible pages (spec 5.2).
    [[nodiscard]] std::size_t l1_capacity() const noexcept;
    // (#167) Changes the entry cap that l1_capacity() reports and the cache
    // enforces (PageCache::set_l1_capacity): 10 in a two-column strip, else 5.
    void set_l1_capacity(std::size_t n);
    [[nodiscard]] std::size_t l1_budget_bytes() const noexcept;

    // UI thread's own fz_context clone (D3). Stays valid for the
    // lifetime of the DocumentView. Use for fz_drop_pixmap on refs
    // the caller moves onto the UI thread.
    fz_context* ui_ctx() const noexcept;

    // Source path (for window title bar etc.).
    const std::filesystem::path& source_path() const;

    // Read-only access to the underlying Document (for outline queries,
    // page count, etc.). The Document reference is valid for the
    // lifetime of this DocumentView.
    const Document& document() const;

    // Per-tab SearchSession. The reference is stable for the lifetime
    // of this DocumentView; do NOT cache across tab close/reopen.
    SearchSession&       search();
    const SearchSession& search() const;

    // Phase 7 Task 8: per-tab thumbnail pane (D2/D3/D11 — each tab has
    // its own ThumbCache, ThumbnailRenderer, and ThumbnailPane). The
    // pane and its cache + renderer are LAZILY created on first F4 press
    // for the tab — saves ~50 KB per never-thumbed tab. Subsequent calls
    // return the existing pane.
    //
    // The pane subclasses `parent_hwnd`'s WndProc; caller (MainWindow)
    // must guarantee `parent_hwnd` outlives the pane, which is enforced
    // by destruction order: ~DocumentView (via Impl) destroys the pane
    // before MainWindow's HWND tear-down.
    //
    // Returns the (possibly newly-created) pane. Never null after this
    // call. Set up with set_renderer + set_cache + set_page_count(...)
    // so the first F4 press already shows thumbs.
    litepdf::ui::ThumbnailPane* ensure_thumb_pane(HINSTANCE hInstance,
                                                  HWND parent_hwnd);

    // Returns the pane if it exists, or nullptr if F4 has never been
    // pressed for this tab. Safe to call any time. Used by MainWindow's
    // page-change observer + WM_DPICHANGED dispatcher to skip the pane
    // when the tab has never thumbed.
    litepdf::ui::ThumbnailPane* thumb_pane() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace litepdf::core
