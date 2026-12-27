#pragma once

// core::RenderEngine — thread-pool-backed page renderer.
//
// Design notes (frozen per Phase 2 plan, decisions D1-D9):
//  - PIMPL: no MuPDF headers leak through this header. Only forward
//    declarations of fz_pixmap / fz_context are used.
//  - on_complete fires on a worker thread. The fz_context* passed to
//    the callback is the worker's cloned context and is valid ONLY for
//    the duration of the callback. Do not capture or retain it.
//  - Caller owns the fz_pixmap* delivered to on_complete (D2). It must
//    be dropped with fz_drop_pixmap using a context the caller owns.
//  - cancel() is cooperative, not preemptive: a worker checks the
//    canceled flag at safe points. In-flight renders may still complete.
//  - Not copyable and not movable: will hold std::thread resources once
//    wired in Task 3.
//  - This is the Task 2 scaffold. Thread pool, work queue, cancellation
//    wiring, and actual rendering land in Tasks 3-7.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

// (#98) Document::TextPage is a nested class and cannot be forward-declared.
// Document.hpp is MuPDF-free too.
#include "core/Document.hpp"
#include "core/DocumentShare.hpp"

// Forward declarations — keep this header MuPDF-free (PIMPL).
struct fz_pixmap;
struct fz_context;

namespace litepdf::core { class PageCache; }

namespace litepdf::core {

class RenderEngine {
public:
    struct RenderToken {
        std::size_t id = 0;
        std::shared_ptr<std::atomic<bool>> canceled;
    };

    struct RenderRequest {
        int   page_num  = 0;
        // Lower runs first. In use: 0 = visible page (DocumentView; the CLI
        // tools too), 1 = prev/next page prefetch, 3 = thumbnail
        // (ThumbnailRenderer). No production caller submits 2; search's P2 is
        // on SearchDispatcher, a separate queue.
        int   priority  = 0;
        float scale     = 1.0f;  // 1.0 = 72 dpi
        std::function<void(fz_pixmap*, fz_context*)> on_complete;
        // (Phase 7) when true, this request neither reads from nor populates
        // L1 OR L2. Used by ThumbnailRenderer so thumb pixmaps and their
        // display lists never displace main-render entries. Placed AFTER
        // on_complete so existing 4-element aggregate-init call sites
        // (`{page, prio, scale, callback}`) keep compiling unchanged.
        bool  bypass_cache = false;
        // (Phase 8 D7) Channel-invert the pixmap (fz_invert_pixmap) AFTER
        // rasterize and BEFORE caching. The L1 cache key includes this
        // axis so the inverted and non-inverted pixmaps for the same
        // (page, scale) coexist; L2 (display list) stays polarity-
        // independent (D8). Default false: existing 5-element aggregate
        // call sites keep compiling unchanged.
        bool  invert       = false;
        // (#117) Optional caller-owned cancel flag. When set, submit() uses it
        // as the token's flag instead of making a new one, so on_complete can
        // read it to tell a cancelled request (flag set) from a failed render
        // (flag clear) -- both deliver a null pixmap. cancel_all_below_priority
        // flags only requests that are still queued, so once a worker has
        // taken a request it cannot flag it under a failed render. cancel(token)
        // can flag it at any time, so a caller that also cancels by token can
        // see a failed render reported as cancelled.
        std::shared_ptr<std::atomic<bool>> cancel_flag;
        // (#98) Called on the worker with the page's text, built after on_complete has
        // delivered a non-null pixmap: from the worker's own document (Own) or, shared,
        // from the Document's under its gate (#229). See the skip rules: not calling it
        // is always allowed, and the UI then builds synchronously.
        std::function<void(Document::TextPage)> on_text;
        // (#98) The page whose text is still wanted. on_text runs only while this holds
        // text_key, or page_num while text_key is -1. Owned by the DocumentView, which
        // writes it on the UI thread.
        std::shared_ptr<const std::atomic<int>> text_wanted;
        // (#167) What text_wanted must hold for this request's text: a row's key,
        // so either page of a two-column row passes. -1 means page_num.
        int text_key = -1;
        // (#167) Passed back by on_text_dropped, so the caller can tell which of
        // its requests was dropped.
        std::uint64_t text_serial = 0;
        // (#167) Called on the worker with text_serial when this request's text build
        // was SKIPPED (cancelled, no longer wanted, or a newer P0 waiting), so the
        // caller may ask again. A FAILURE sends nothing -- a failed render, a refused
        // gate, a build that yields no text -- or a page whose text never builds
        // would be rebuilt as fast as messages post. A failed render that is also
        // cancelled drops, as a cancel. Follows on_complete where there is one (a
        // late-cancelled L1 hit sends the drop alone), at most once, and never
        // when on_text was called; needs on_text set. Like
        // on_text it is not synchronised with begin_shutdown(): one that passed the
        // `stopping` check may still start just after that returns.
        std::function<void(std::uint64_t)> on_text_dropped;
    };

    // The worker count a view gets unless it asks for fewer
    // (ui/detail/MakeDocumentView.hpp). A shared FB2 gets one: a second worker
    // would mostly wait on the Document's gate, since only rasterising runs
    // outside it (#229). A .fb2-named file that is not FB2 keeps one by name
    // (#235), with documents of its own.
    static constexpr std::size_t kDefaultWorkers = 2;

    // Construct a RenderEngine.
    //
    // @param doc          The Document to render. Must outlive this engine.
    // @param num_workers  Number of worker threads, each with a cloned
    //                     fz_context and, with DocumentShare::Own, its own
    //                     fz_document. Must be >= 1.
    // @param cache        Optional PageCache for L1/L2 lookups. If non-null,
    //                     workers consult the cache before rendering and
    //                     populate it after. The cache pointer MUST outlive
    //                     this RenderEngine — the engine does not own it
    //                     and will not drop it in its destructor. Passing
    //                     nullptr falls through to the direct render path
    //                     (equivalent to the pre-cache Task 7 behavior).
    // @param password     The password `doc` was authenticated with, or none
    //                     if it needed none. Each worker's own fz_document is
    //                     authenticated with it; without that, a PDF with a
    //                     user password renders blank (#126). Throws
    //                     std::runtime_error if a worker rejects it. The
    //                     constructor first reads `doc`'s chapter table under
    //                     a Foreground gate hold, so a caller already inside
    //                     that gate gets the std::system_error (a
    //                     std::runtime_error) of a re-entrant hold (#70). The
    //                     engine's NUL-terminated copy is wiped before the
    //                     constructor returns (Phase 8 D3). std::optional
    //                     rather than a bare string_view, so a stray integer
    //                     cannot compile here: a literal 0 would otherwise
    //                     convert to string_view(nullptr), which is undefined.
    //                     Not read with DocumentShare::Shared.
    // @param share        Own (default): each worker opens `doc`'s file again
    //                     on its own context, so two pages interpret in
    //                     parallel. Shared (#229): the workers open nothing and
    //                     build display lists and text from `doc`'s own
    //                     document, each build inside one hold of `doc`'s gate
    //                     in the Render class (detail/SharedDocumentAccess.hpp);
    //                     rasterising, the cache and the callbacks stay outside
    //                     it.
    RenderEngine(Document& doc, std::size_t num_workers = kDefaultWorkers,
                 PageCache* cache = nullptr,
                 std::optional<std::string_view> password = std::nullopt,
                 DocumentShare share = DocumentShare::Own);
    ~RenderEngine();

    RenderEngine(const RenderEngine&) = delete;
    RenderEngine& operator=(const RenderEngine&) = delete;
    RenderEngine(RenderEngine&&) = delete;
    RenderEngine& operator=(RenderEngine&&) = delete;

    RenderToken submit(RenderRequest req);
    void cancel(const RenderToken& token);
    void cancel_all_below_priority(int priority);
    // Flag every queued request except the P0 visible-page renders: P1
    // neighbour prefetch and P3 thumbnails. For a view the user has left (a
    // tab switch). P0 stays: a cancelled P0 still posts a null completion
    // (D17), and PdfCanvas clears the shared canvas's pending wheel flip on any
    // null completion, the left tab's included.
    void cancel_background();

    std::size_t num_workers() const noexcept;
    std::size_t pending_count() const noexcept;

    // (#98) Sets `stopping` and wakes the workers; idempotent. The workers still
    // drain the queue, but no longer build any request's text (skip rule 1).
    // ~RenderEngine calls it before it joins. It is for the destructor and tests;
    // submit() after it is a caller error: once the queue has drained the workers
    // exit, so a later request's on_complete would never run.
    void begin_shutdown() noexcept;

    // (#98) Text builds started by the workers: incremented immediately before
    // every build, so a test can tell a skipped build from one built and then
    // dropped by the post-build re-check. Test observability only.
    [[nodiscard]] std::size_t text_builds_started() const noexcept;

    // (#55) Renders the workers have started: requests with bypass_cache false
    // that passed the pre-MuPDF cancel check and missed L1, so they build or
    // reuse a display list and rasterise. Cancelled requests, L1 hits and
    // bypass_cache (thumbnail) requests are not counted. Test observability only.
    [[nodiscard]] std::size_t renders_started() const noexcept;

    // (#229) fz_open_document calls this engine made: num_workers with
    // DocumentShare::Own, 0 with Shared. Test observability only.
    [[nodiscard]] std::size_t documents_opened() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace litepdf::core
