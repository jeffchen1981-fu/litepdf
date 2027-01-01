#pragma once

// core::SearchSession — per-tab search state: query, flags, hit cache,
// cursor. The scan itself runs on an ISearchDispatcher's worker threads,
// on the session's own cloned context. See Phase 6 design §4 D1.
//
// Thread-safety:
//   - Public API is single-threaded (UI thread).
//   - Task lambdas submitted to dispatcher run on worker threads. They
//     touch SearchState under its own std::mutex.
//   - Every scan task runs under a session-owned mutex (scan_mtx), which
//     serialises the dispatcher's workers on the session's context. The
//     document it scans depends on the mode:
//       DocumentShare::Own (#130): the session's own fz_document, opened at
//         construction. A scan never touches the tab Document, so a UI-thread
//         call into the Document never waits on a search, and a search never
//         waits on a print or a text-selection build.
//       DocumentShare::Shared (#229, an FB2 tab): the tab Document's own
//         document, reached through detail::SharedDocumentAccess under the
//         Document's gate in the Scan class, one page per hold. A scan then
//         waits for the UI thread and the render worker (Foreground and
//         Render go first; a waiting Scan is admitted after at most
//         detail::kScanAfterRenders Render holds), and a UI-thread call waits
//         for at most the one page scan in progress.
//   - The UI-thread calls still use the tab Document: set_query's
//     page_count() (which takes no lock) and query_compiles() (a brief
//     Foreground hold of the Document's gate on the UI thread).
//   - (#258) The background text extractor (start_extraction) is a second
//     dispatcher owner on the same session (D8): its tasks take scan_mtx, and
//     in Shared mode the gate's Scan class, exactly as the search's do.

#include "app/SearchDispatcher.hpp"
#include "core/Document.hpp"
#include "core/DocumentShare.hpp"
#include "core/SelectionExtraction.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace litepdf::core {

class SearchSession {
public:
    struct Flags {
        bool match_case = false;
        bool whole_word = false;
        bool regex      = false;
    };

    struct Hit {
        std::size_t       page;
        Document::PageHit geom;
    };

    using OnUpdate = std::function<void()>;

    // Caller must keep `doc` and `dispatcher` alive for the SearchSession's
    // lifetime. SearchSession holds non-owning refs. Clones a context from
    // `doc` for the scans.
    //
    // DocumentShare::Own (default): opens `doc.source_path()` again on that
    // context and, when that document needs a password, authenticates it
    // with `password` -- pass the password `doc` was authenticated with. The
    // scans run on that document only (see Thread-safety above). Its copy of
    // the password is wiped on every exit. Throws std::runtime_error if the
    // clone or the open fails, or if the document needs a password and
    // `password` is missing, empty or wrong, after releasing whatever it
    // acquired. It also reads `doc`'s chapter table under a Foreground gate
    // hold, so a caller already holding that gate gets the std::system_error
    // a re-entrant hold throws (#70), which is a std::runtime_error too.
    //
    // DocumentShare::Shared (#229): opens nothing and does not read
    // `password`; the scans borrow `doc`'s own document under its gate.
    // Throws std::runtime_error if the clone fails, or the std::system_error
    // (a std::runtime_error) of a re-entrant hold when the chapter-table
    // read finds the caller already inside `doc`'s gate (#70).
    SearchSession(const Document& doc, litepdf::app::ISearchDispatcher& dispatcher,
                  std::optional<std::string_view> password = std::nullopt,
                  DocumentShare share = DocumentShare::Own);
    ~SearchSession();

    SearchSession(const SearchSession&)            = delete;
    SearchSession& operator=(const SearchSession&) = delete;

    // Bumps epoch (cancels in-flight stale tasks via the run lambda's
    // epoch check), clears hits, discards the previous generation's tasks
    // still queued on the dispatcher, and submits one task per page: from
    // `start_page` (taken modulo the page count, so any value is valid)
    // forward, wrapping past the last page to page 0. Empty query clears
    // everything and marks scan_complete=true immediately.
    void set_query(std::wstring q, Flags f, std::size_t start_page = 0);
    void clear();

    // True iff `q` compiles as a search needle under `f` (delegates to
    // Document::query_compiles after UTF-16->UTF-8). Pure check; no scan.
    bool query_compiles(const std::wstring& q, Flags f) const;

    // Observer fires on the thread that completes a page task. For
    // ThreadPoolDispatcher, that's a worker thread — the observer is
    // responsible for marshaling to UI thread if it touches HWND.
    // For InlineDispatcher (tests), fires on the caller thread.
    void set_on_update(OnUpdate cb);

    // Returns a copy of the currently-installed observer (or an empty
    // std::function if none). Used by CrossTabSearch to chain its own
    // observer on top of whatever MainWindow installed, so that
    // per-tab find-bar counters keep updating during cross-tab scans.
    OnUpdate on_update() const;

    // Reposition cursor to first hit at-or-after the given page; wraps
    // to the first hit if nothing is at-or-after. Anchors the cursor when
    // there are hits.
    void set_reference_page(std::size_t page);

    // The cursor is unanchored after set_query() and stays so until the
    // first next()/prev() that finds a hit (or set_reference_page(), or a
    // select_hit() that finds its hit):
    //   - current() is empty while unanchored (no match is selected).
    //   - The first next() returns the first hit on or after `from_page`
    //     (default: set_query's start page; wraps to the first hit); the
    //     first prev() returns the hit just before it (wraps to the last).
    //   - Once anchored, next()/prev() step one hit, wrapping, and ignore
    //     `from_page`.
    //   - With no hits yet both return nothing and stay unanchored.
    // The cursor keeps pointing at the same hit while pages land.
    std::optional<Hit> current() const;
    std::optional<Hit> next(std::optional<std::size_t> from_page = std::nullopt);
    std::optional<Hit> prev(std::optional<std::size_t> from_page = std::nullopt);

    // Puts the cursor on hit number `index_on_page` (0-based) of page h.page,
    // for a caller that holds a copy of this session's hit (#274). The rect must
    // match too: when it does not, the copy is from an older query, and the
    // cursor is left unanchored rather than on some other hit. Returns whether
    // the hit was found.
    bool select_hit(const Hit& h, std::size_t index_on_page);

    std::size_t hit_count() const;
    bool        scan_complete() const;

    // What the find bar shows, read under one lock: separate calls could pair
    // a position with the total of a later moment (#274).
    struct Progress {
        std::optional<std::size_t> current;   // 0-based; empty while unanchored
        std::size_t                total    = 0;
        bool                       complete = false;
    };
    Progress progress() const;

    std::vector<Hit> hits_for_page(std::size_t page) const;

    // Where a reader of landed_since() is: how many pages of which query it has
    // taken. A default one has taken nothing.
    struct LandedCursor {
        std::uint64_t generation = 0;
        std::size_t   pages      = 0;
    };
    struct Landed {
        // One entry per page that landed with a hit, in landing order.
        std::vector<std::vector<Hit>> pages;
        LandedCursor                  next;
    };
    // The pages that landed after `from`, and the cursor to pass next time, so
    // an observer pays for the new pages only. When the query has changed since
    // `from` (next.generation differs), all of the new query's pages so far: the
    // reader must drop what it took before. Safe on any thread.
    Landed landed_since(LandedCursor from) const;

    // (#229) fz_open_document calls this session made: 1 with
    // DocumentShare::Own, 0 with Shared. Test observability only.
    [[nodiscard]] std::size_t documents_opened() const noexcept;

    // --- #258: the background text extractor (spec §3.3) -------------------
    //
    // Builds the whole-text PageSpan of every page in [lo, hi] but `current`
    // (the UI thread builds that one), one task per page, in D7's order: the
    // visible pages first, then forward from `current`, wrapping. A second
    // dispatcher owner on this session (D8), so set_query's discard leaves it
    // alone and the pool's turns alternate the two owners.
    //
    // start_extraction cancels the previous extraction (its tasks queued are
    // discarded; one in flight stores nothing) and resets the store to
    // `generation`. With nothing to submit it records Completed at once and
    // calls no observer (ruling 6). A throw while it builds or submits the
    // tasks is swallowed into Failed, with one observer call (ruling 7).
    void start_extraction(std::uint64_t generation, int lo, int hi,
                          const std::vector<int>& visible, int current);
    // Ends the extraction: nothing more is stored or reported for it.
    void cancel_extraction() noexcept;
    // Moves out the spans stored since the last take, in landing order, and
    // the terminal state, which exactly one take reports (ruling 5).
    ExtractedBatch take_extracted();
    // Called after each store, on whatever thread runs the task (a pool worker,
    // or the caller's thread under an inline dispatcher), and once for Failed;
    // a Failed from a throw inside start_extraction is called synchronously on
    // the start_extraction caller (the UI thread). Outside the store mutex (like
    // set_on_update): the observer must marshal to the UI thread itself (D9).
    void set_on_extraction_update(OnUpdate cb);

    // Test seam (ruling 9), set through SearchSessionTestAccess. Each hook gets
    // the page and may throw: the task's failure path covers it.
    //   at_delay:     where the D16 sleep is, after it, outside every lock;
    //   before_build: right before the page's build, under scan_mtx;
    //   after_build:  right after it, while the page's TextPage is alive.
    struct ExtractionTestHooks {
        std::function<void(int)> at_delay;
        std::function<void(int)> before_build;
        std::function<void(int)> after_build;
    };

private:
    // #258 test seams; reached only via SearchSessionTestAccess. A task reads
    // the hooks and the delay when it runs: on a real dispatcher, set them
    // before start_extraction.
    void set_extraction_hooks(ExtractionTestHooks h);
    void set_extraction_delay(std::chrono::milliseconds d);
    std::mutex& scan_mutex_for_test() noexcept;

    // Test seam: `hook` runs on the set_query() thread right after the
    // previous generation's hits are cleared and the state mutex is
    // released, before any task of the new generation is submitted. It lets
    // a test land a superseded worker in exactly that window, which no
    // dispatcher double can reach. Reached only via SearchSessionTestAccess.
    void set_after_reset_hook(std::function<void()> hook);
    friend struct SearchSessionTestAccess;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace litepdf::core
