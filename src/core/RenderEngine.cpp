#include "core/RenderEngine.hpp"
#include "core/Document.hpp"
#include "core/PageCache.hpp"
#include "core/detail/ChapterPagesAccess.hpp"
#include "core/detail/OpenFailure.hpp"
#include "core/detail/PageLoad.hpp"
#include "core/detail/PriorityGate.hpp"
#include "core/detail/ReadingDirection.hpp"
#include "core/detail/ReflowLayout.hpp"
#include "core/detail/SharedDocumentAccess.hpp"
#include "core/detail/TextPageAccess.hpp"

// RenderEngine is the only TU that includes <mupdf/fitz.h> publicly; the
// header stays MuPDF-free so UI code can consume it without the MuPDF
// include path. Task 7 introduces actual rasterization, so we now need
// the full fitz types (fz_open_document, fz_new_pixmap_from_page,
// fz_scale, fz_device_rgb, etc.).
#include <mupdf/fitz.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// SecureZeroMemory: see Document.cpp (Phase 8 D3).
#include <windows.h>

namespace litepdf::core {

namespace {

// Loads page `page_num` of `doc`, records it into a display list and drops the
// page, all in one fz_try on `ctx`; the display list, or null on a failure
// (reported, which also marks the error handled, #146). In shared mode the
// caller runs it inside one gate hold, so the page never outlives the hold
// (detail/SharedDocumentAccess.hpp). #232: by chapter location when `chapters`
// (a table that serves `doc`, or null) holds the page, else by flat number.
fz_display_list* load_display_list(fz_context* ctx, fz_document* doc,
                                   const detail::ChapterPages* chapters, int page_num) noexcept {
    // Plain ints, computed before the fz_try (#179). A negative page_num wraps
    // past any table, so it loads by flat number and fails as before.
    const detail::PageAt at = detail::page_at(chapters, static_cast<std::size_t>(page_num));
    fz_page* page = nullptr;
    fz_display_list* dlist = nullptr;
    // Modified inside fz_try and read in fz_catch or after it once an error
    // has longjmp'd out, so fz_var them (context.h).
    fz_var(page);
    fz_var(dlist);
    fz_try(ctx) {
        page = detail::load_page_at(ctx, doc, at, page_num);
        dlist = fz_new_display_list_from_page(ctx, page);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);   // also marks it handled (#146)
        if (dlist) { fz_drop_display_list(ctx, dlist); dlist = nullptr; }
    }
    if (page) fz_drop_page(ctx, page);
    return dlist;
}

}  // namespace

struct RenderEngine::Impl {
    // Wraps a RenderRequest with stable-ordering metadata plus a
    // shared cancel flag copied from the returned RenderToken.
    // priority: lower value == more urgent (runs first).
    // seq: monotonically-increasing arrival tag; earlier seq wins on tie.
    // canceled: shared with the RenderToken; workers check it pre-callback.
    struct QueuedRequest {
        int priority;
        std::size_t seq;
        RenderRequest req;
        std::shared_ptr<std::atomic<bool>> canceled;
    };

    // Heap is a max-heap by default. We want the SMALLEST (priority, seq)
    // on top, so Compare returns true when `a` should sink — standard
    // invert-for-min-heap idiom, now applied against a vector-backed heap
    // (std::push_heap / std::pop_heap / std::make_heap) so we can iterate
    // the queue for cancel_all_below_priority().
    struct Compare {
        bool operator()(const QueuedRequest& a, const QueuedRequest& b) const {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.seq > b.seq;
        }
    };

    std::size_t num_workers = 0;
    // Optional PageCache. Non-owning; caller guarantees lifetime >= engine.
    // When null, worker_loop falls through to the direct render path.
    PageCache* cache = nullptr;
    std::vector<fz_context*> worker_ctxs;
    // Per-worker fz_document handles (DocumentShare::Own), each opened on its
    // worker's own cloned ctx, so two pages interpret in parallel with no lock
    // between them. We pay N * parse-cost for that. MuPDF would also allow one
    // document on several threads as long as the uses never overlap
    // (docs/reference/c/overview.md, rule 2), which Shared relies on: there
    // this stays empty and every use goes through the Document's gate.
    std::vector<fz_document*> worker_docs;
    // (#229) The Document whose document the workers borrow, DocumentShare::
    // Shared only; null for Own. Never a stored fz_document*: the seam is the
    // only way to the document, so skipping the gate does not compile.
    const Document* shared = nullptr;
    // (#232) The Document's chapter table, DocumentShare::Shared only: the
    // workers borrow the very document it was built from, so it needs no check
    // (spec §4.5). Null for Own, and for a document without chapters.
    std::shared_ptr<const detail::ChapterPages> chapters;
    // (#232) DocumentShare::Own: worker i's table, the Document's after the
    // check against worker i's own copy (detail::table_for_copy), or null, when
    // that copy loads by flat number. Index = worker, parallel to worker_docs,
    // and cleared with it. The tables are immutable, so each worker reads its
    // own without a lock.
    std::vector<std::shared_ptr<const detail::ChapterPages>> worker_chapters;
    // (#229) fz_open_document calls made; see documents_opened().
    std::size_t opened = 0;
    std::vector<std::thread> workers;
    mutable std::mutex mtx;  // mutable: pending_count() is const but locks
    std::condition_variable cv;
    bool stopping = false;
    // Heap-ordered vector (not std::priority_queue) — iteration required
    // by cancel_all_below_priority().
    std::vector<QueuedRequest> q;
    std::size_t next_seq = 1;  // guarded by mtx (submit holds it anyway)
    std::atomic<std::size_t> next_id{1};
    // (#98) Bumped immediately before every TextPageAccess::build call in
    // maybe_deliver_text. Test observability only (text_builds_started()).
    std::atomic<std::size_t> text_builds{0};
    // (#55) Bumped once per cache-using request that passes checkpoint A and
    // misses L1, just before the L2 lookup / rasterise. Test observability only
    // (renders_started()).
    std::atomic<std::size_t> renders_started{0};

    // (#98) Called after on_complete has delivered a NON-NULL pixmap for `req`.
    // Builds the page's text on this worker's own context -- from its own
    // document with no lock (Own: nothing else touches them), or from the
    // Document's under one gate hold in the Render class (Shared, #229) -- and
    // hands it to on_text, unless a skip rule holds (spec §3.3). Not calling
    // on_text is always allowed: the UI then builds the text synchronously.
    // Returns true when rule 2, 3 or 4 ended it, before or after the build (the
    // caller then sends on_text_dropped); false when it delivered, when stopping,
    // when the gate refused, or when the built text is invalid (#167).
    //   1. stopping: the engine is being destroyed; the queue still drains, so
    //      without this every queued build would run while the UI thread joins.
    //   2. text_wanted no longer holds text_key (page_num while that is -1).
    //   3. a priority-0 request is waiting: it is newer and must not wait
    //      behind this build. If it needs text, it carries its own on_text.
    //   4. the request's cancel flag is set.
    // Rules 1 and 3 are read under ONE acquisition of mtx (`stopping` is a plain
    // bool). After the build, rules 1, 2 and 4 are checked again and a stale
    // result is dropped here; that drop is safe, because the handle frees its
    // stext page through its own escrow. The check is not atomic with the start
    // of the build: a change that lands in between costs one build that cannot
    // be pre-empted (spec §3.3 residual).
    static bool maybe_deliver_text(Impl* impl, const RenderRequest& req,
                                   const std::shared_ptr<std::atomic<bool>>& canceled,
                                   fz_context* ctx, std::size_t idx) {
        if (!req.on_text) return false;
        {
            std::lock_guard<std::mutex> lk(impl->mtx);
            if (impl->stopping) return false;
            // q is heap-ordered, not sorted; any entry may be a P0.
            for (const auto& entry : impl->q) {
                if (entry.priority == 0 && !(entry.canceled && entry.canceled->load()))
                    return true;
            }
        }
        const auto still_wanted = [&req, &canceled] {
            const int key = req.text_key >= 0 ? req.text_key : req.page_num;
            return req.text_wanted
                && req.text_wanted->load(std::memory_order_relaxed) == key
                && !(canceled && canceled->load());
        };
        if (!still_wanted()) return true;

        impl->text_builds.fetch_add(1);
        Document::TextPage text;
        if (!impl->shared) {
            text = detail::TextPageAccess::build(ctx, impl->worker_docs[idx],
                                                 impl->worker_chapters[idx].get(), req.page_num);
        } else {
            try {
                detail::SharedDocumentAccess::with_document(
                    *impl->shared, detail::GateClass::Render, [&](fz_document* d) {
                        text = detail::TextPageAccess::build(ctx, d, impl->chapters.get(),
                                                             req.page_num);
                    });
            } catch (...) {
                // The gate refused the acquire (std::system_error). Skipping
                // the text is always allowed.
                return false;
            }
        }

        {
            std::lock_guard<std::mutex> lk(impl->mtx);
            if (impl->stopping) return false;
        }
        if (!still_wanted()) return true;
        if (text.valid()) req.on_text(std::move(text));
        return false;
    }

    // (#167) Tells the caller that `req`'s text build was skipped. `stopping` is
    // read under mtx; the callback runs with no lock held.
    static void notify_text_dropped(Impl* impl, const RenderRequest& req) {
        if (!req.on_text || !req.on_text_dropped) return;
        {
            std::lock_guard<std::mutex> lk(impl->mtx);
            if (impl->stopping) return;
        }
        req.on_text_dropped(req.text_serial);
    }

    // Opens a per-worker fz_document on each worker's ctx (DocumentShare::Own):
    // each worker parses the file independently, so two pages interpret in
    // parallel with no lock between them. Acceptable cost on the 2-worker
    // default. On a throw, drops what it opened and every context.
    //
    // (#232) `table` is the Document's chapter table, read by the constructor.
    // Each worker keeps it only once its own copy's chapter count matches
    // (detail::table_for_copy); a file replaced under the open Document gives
    // that worker no table, so it loads by flat number, as before.
    void open_worker_documents(Document& doc, std::optional<std::string_view> password,
                               const std::shared_ptr<const detail::ChapterPages>& table) {
        // fz_open_document takes UTF-8. std::filesystem::path::string() returns
        // the native ACP on Windows MSVC; path::u8string() returns UTF-8. Match
        // the Document::open conversion so non-ASCII paths round-trip correctly.
#if defined(__cpp_lib_char8_t) && __cpp_lib_char8_t >= 201907L
        const auto path_u8 = doc.source_path().u8string();
        const std::string path_str(reinterpret_cast<const char*>(path_u8.data()),
                                   path_u8.size());
#else
        const std::string path_str = doc.source_path().u8string();
#endif
        if (path_str.empty()) {
            for (auto* c : worker_ctxs) fz_drop_context(c);
            worker_ctxs.clear();
            throw std::runtime_error("RenderEngine: Document has no source path "
                                     "(is the Document open?)");
        }

        // Each worker document must be authenticated too (#126). MuPDF tries a
        // blank password on open, and the failed attempt still leaves a key in
        // the document -- one it computed while checking "" -- so an
        // unauthenticated worker decrypts every content stream of a user-password
        // PDF to garbage and renders the page blank. fz_authenticate_password
        // needs a NUL-terminated copy; it is wiped on every exit from this
        // function, like Document::authenticate's (Phase 8 D3).
        struct WipeOnExit {
            std::string& s;
            ~WipeOnExit() { SecureZeroMemory(s.data(), s.size()); }
        };
        std::string pw(password.value_or(std::string_view{}));
        const WipeOnExit wipe{pw};

        try {
            worker_docs.reserve(num_workers);
            // Reserved with worker_docs, so the push_back below cannot throw.
            worker_chapters.reserve(num_workers);
            for (std::size_t i = 0; i < num_workers; ++i) {
                fz_context* ctx = worker_ctxs[i];
                fz_document* wdoc = nullptr;
                // MuPDF's message from a failed open or authenticate (#137);
                // fz_convert_error into a fixed buffer, as in SearchSession's
                // constructor.
                char reason[detail::kOpenFailureReasonSize] = "";
                fz_var(wdoc);
                fz_try(ctx) {
                    wdoc = fz_open_document(ctx, path_str.c_str());
                    detail::apply_reflow_layout(ctx, wdoc);
                }
                fz_catch(ctx) {
                    // Leave wdoc null; throw std::runtime_error below.
                    fz_strlcpy(reason, fz_convert_error(ctx, nullptr), sizeof reason);
                }
                if (!wdoc) {
                    throw std::runtime_error(detail::open_failure(
                        "RenderEngine: fz_open_document failed for worker " +
                        std::to_string(i), reason));
                }
                // Adopt before authenticating so the rollback below drops it.
                worker_docs.push_back(wdoc);
                ++opened;
                if (!pw.empty()) {
                    int ok = 0;
                    fz_var(ok);
                    fz_try(ctx) {
                        ok = fz_authenticate_password(ctx, wdoc, pw.c_str());
                    }
                    fz_catch(ctx) {
                        ok = 0;
                        fz_strlcpy(reason, fz_convert_error(ctx, nullptr),
                                   sizeof reason);
                    }
                    if (!ok) {
                        throw std::runtime_error(detail::open_failure(
                            "RenderEngine: worker " + std::to_string(i) +
                            " rejected the document's password", reason));
                    }
                }
                // (#276) The Document made this read before it counted its pages.
                // It can repair a damaged file, so this copy makes it too; the
                // answer itself is the Document's business.
                (void)detail::read_right_to_left(ctx, wdoc);
                // (#232) After the open and authenticate, on this worker's own
                // context. noexcept, and the reserve above makes the store
                // non-throwing.
                worker_chapters.push_back(detail::table_for_copy(ctx, wdoc, table));
            }
        } catch (...) {
            // Rollback: drop any per-worker docs we already opened, each on its
            // own worker's ctx (the only context that has used it), then drop
            // the ctxs, which must outlive the documents dropped through them.
            for (std::size_t i = 0; i < worker_docs.size(); ++i) {
                fz_drop_document(worker_ctxs[i], worker_docs[i]);
            }
            worker_docs.clear();
            worker_chapters.clear();
            for (auto* c : worker_ctxs) fz_drop_context(c);
            worker_ctxs.clear();
            throw;
        }
    }

    // The display list for page `page`: built from this worker's own document
    // (Own), or from the Document's inside one gate hold in the Render class
    // (Shared, #229). Null on a failure.
    static fz_display_list* build_display_list(Impl* impl, fz_context* ctx, std::size_t idx,
                                               int page) noexcept {
        if (!impl->shared) {
            return load_display_list(ctx, impl->worker_docs[idx],
                                     impl->worker_chapters[idx].get(), page);
        }
        fz_display_list* dlist = nullptr;
        try {
            detail::SharedDocumentAccess::with_document(
                *impl->shared, detail::GateClass::Render, [&](fz_document* d) {
                    dlist = load_display_list(ctx, d, impl->chapters.get(), page);
                });
        } catch (...) {
            // The gate refused the acquire (std::system_error): a failed render.
            return nullptr;
        }
        return dlist;
    }

    // Graceful shutdown: predicate wakes on stopping || !q.empty(); we only
    // return when stopping AND queue is empty, so in-flight queued requests
    // get drained by remaining workers on dtor.
    //
    // Rendering pipeline (Task 7):
    //   1. Pop request from heap under lock.
    //   2. Checkpoint A — cancel check before touching MuPDF.
    //   3. Load the page on the worker's private fz_document, or on the
    //      Document's under the gate (Shared, #229), by chapter location when
    //      the worker has a chapter table (#232), else by flat number.
    //   4. Checkpoint B — cancel check after page load, before rasterize.
    //   5. fz_new_pixmap_from_page at the requested scale. Drop page.
    //   6. Checkpoint C — cancel check before handing ownership to callback.
    //   7. Callback takes ownership of pixmap (D2); if no callback, we drop it.
    //
    // Exception safety: fz_try/fz_catch wraps each MuPDF call individually so
    // a failure in load doesn't leak a pixmap, and a failure in rasterize
    // doesn't leak a page. On catch, pix is null-guarded and ownership is
    // not transferred. Each catch reports the error, which also marks it
    // handled: the worker's context lives across requests, and a code left
    // set would be reported again as an "UNHANDLED EXCEPTION!" by its next
    // throw or its drop (#146).
    static void worker_loop(Impl* impl, std::size_t idx) {
        fz_context* ctx = impl->worker_ctxs[idx];
        for (;;) {
            RenderRequest req;
            std::shared_ptr<std::atomic<bool>> canceled;
            {
                std::unique_lock<std::mutex> lk(impl->mtx);
                impl->cv.wait(lk, [impl]{ return impl->stopping || !impl->q.empty(); });
                if (impl->stopping && impl->q.empty()) return;
                // pop_heap moves the top element to the back; pop_back
                // destroys that slot. We move the payload out before
                // pop_back destroys the (now moved-from) element.
                std::pop_heap(impl->q.begin(), impl->q.end(), Compare{});
                auto entry = std::move(impl->q.back());
                impl->q.pop_back();
                req = std::move(entry.req);
                canceled = std::move(entry.canceled);
            }

            // Checkpoint A: pre-MuPDF cancel check.
            // D17: even on cancel, callback must fire (with nullptr) so callers
            // tracking pending_tasks can decrement (e.g. ThumbnailRenderer drain).
            if (canceled && canceled->load()) {
                if (req.on_complete) req.on_complete(nullptr, ctx);
                notify_text_dropped(impl, req);
                continue;
            }

            // L1 check — pixmap cache hit. On hit, cache has kept a ref for
            // us; we're the caller and must drop (or hand to callback, which
            // then owns the drop).
            // D18: bypass_cache requests skip L1 read entirely so thumb pixmaps
            // never displace main-render entries.
            if (impl->cache && !req.bypass_cache) {
                fz_pixmap* cached = impl->cache->get_pixmap(req.page_num, req.scale, req.invert);
                if (cached) {
                    // D3: L1-hit fast path still honors late cancellation before callback.
                    if (canceled && canceled->load()) {
                        fz_drop_pixmap(ctx, cached);
                        notify_text_dropped(impl, req);
                        continue;
                    }
                    if (req.on_complete) {
                        req.on_complete(cached, ctx);
                        // (#98) cached is non-null here.
                        if (maybe_deliver_text(impl, req, canceled, ctx, idx))
                            notify_text_dropped(impl, req);
                    } else {
                        fz_drop_pixmap(ctx, cached);
                    }
                    continue;  // skip MuPDF work entirely
                }
            }

            // (#55) Past checkpoint A and the L1 check: this request will build
            // or reuse a display list and rasterise. bypass_cache (thumbnail)
            // requests are not counted.
            if (!req.bypass_cache) impl->renders_started.fetch_add(1);

            // L2 check — display list cache hit; else build one.
            // D18: bypass_cache requests skip L2 read so thumb display lists
            // never displace main-render entries.
            fz_display_list* dlist = nullptr;
            if (impl->cache && !req.bypass_cache) {
                dlist = impl->cache->get_display_list(req.page_num);
                // On hit, cache has kept a ref for us. We own this ref and
                // will drop it after rasterize.
            }

            if (!dlist) {
                // Miss: load the page and build a display list via
                // fz_new_display_list_from_page (load_display_list).
                dlist = build_display_list(impl, ctx, idx, req.page_num);

                // Populate L2 if we have a cache. Refcount discipline:
                //   fz_new_display_list_from_page → refcount 1 (we own).
                //   fz_keep_display_list          → refcount 2.
                //   put_display_list takes our "original" ref → cache holds 1.
                //   We retain the bump; dlist still points to same object.
                //   After rasterize, fz_drop_display_list → cache's ref stays.
                // D18: bypass_cache also skips L2 write.
                if (dlist && impl->cache && !req.bypass_cache) {
                    fz_keep_display_list(ctx, dlist);
                    impl->cache->put_display_list(req.page_num, dlist);
                }
            }

            // Checkpoint B: post-load / pre-rasterize cancel check.
            // D17: invoke callback with nullptr before continuing so the
            // ThumbnailRenderer pending_tasks drain stays balanced.
            if (canceled && canceled->load()) {
                if (dlist) fz_drop_display_list(ctx, dlist);
                if (req.on_complete) req.on_complete(nullptr, ctx);
                notify_text_dropped(impl, req);
                continue;
            }

            // Rasterize from display list (if we have one). fz_device_bgr(ctx)
            // returns a non-owned colorspace singleton; no drop required.
            // BGR + alpha=1 → BGRA buffer, byte-for-byte match for Direct2D
            // DXGI_FORMAT_B8G8R8A8_UNORM. Task 6 (D2D upload) becomes zero
            // channel-swap.
            fz_pixmap* pix = nullptr;
            // As above, for the rasterise block's fz_try.
            fz_var(pix);
            if (dlist) {
                fz_device* draw_dev = nullptr;
                fz_var(draw_dev);
                fz_try(ctx) {
                    fz_matrix m = fz_scale(req.scale, req.scale);
                    // Render onto an OPAQUE WHITE background. The convenience
                    // fz_new_pixmap_from_display_list with alpha=1 clears to
                    // TRANSPARENT; the canvas's D2D bitmap is
                    // D2D1_ALPHA_MODE_IGNORE, which paints transparent pixels as
                    // opaque BLACK — so any page the document does not fill with
                    // its own background (most real-world PDFs, EPUB) rendered
                    // black. Keep the 4-channel BGRA buffer (byte-match for
                    // DXGI_FORMAT_B8G8R8A8_UNORM) but clear it to white first,
                    // then run the page over it. Invert (below) flips white->
                    // black for dark mode, as before.
                    fz_irect bbox = fz_round_rect(
                        fz_transform_rect(fz_bound_display_list(ctx, dlist), m));
                    pix = fz_new_pixmap_with_bbox(ctx, fz_device_bgr(ctx), bbox,
                                                  nullptr, /*alpha*/ 1);
                    fz_clear_pixmap_with_value(ctx, pix, 0xFF);  // opaque white
                    draw_dev = fz_new_draw_device(ctx, fz_identity, pix);
                    fz_run_display_list(ctx, dlist, draw_dev, m,
                                        fz_infinite_rect, nullptr);
                    fz_close_device(ctx, draw_dev);
                }
                fz_always(ctx) {
                    if (draw_dev) fz_drop_device(ctx, draw_dev);
                }
                fz_catch(ctx) {
                    fz_report_error(ctx);   // also marks it handled (#146)
                    if (pix) { fz_drop_pixmap(ctx, pix); pix = nullptr; }
                }
                fz_drop_display_list(ctx, dlist);
                dlist = nullptr;
            }

            // (Phase 8 D7) Channel-invert the pixmap if requested. Memory-
            // bandwidth-bound (~3 ms on a hot A4 @ 150 DPI; see R3) and
            // happens BEFORE caching so the L1 entry matches the request's
            // polarity. The display list (L2) was already cached untouched
            // — D8 keeps L2 polarity-independent.
            if (pix && req.invert) {
                fz_try(ctx) {
                    fz_invert_pixmap(ctx, pix);
                }
                fz_catch(ctx) {
                    fz_report_error(ctx);   // also marks it handled (#146)
                    fz_drop_pixmap(ctx, pix);
                    pix = nullptr;
                }
            }

            // Populate L1 if we have a cache and a successful render.
            //   fz_new_pixmap_from_display_list → refcount 1 (we own).
            //   fz_keep_pixmap                  → refcount 2.
            //   put_pixmap takes our "original" ref → cache holds 1.
            //   We retain the bump; hand to callback (caller owns) or drop.
            // D18: bypass_cache also skips L1 write.
            if (pix && impl->cache && !req.bypass_cache) {
                fz_keep_pixmap(ctx, pix);
                impl->cache->put_pixmap(req.page_num, req.scale, req.invert, pix);
            }

            // Checkpoint C: post-rasterize cancel check. If the request was
            // canceled after we already paid to rasterize, drop the pixmap
            // and skip the callback — the consumer no longer wants the work.
            // (Cache still holds its own ref from put_pixmap above.)
            // D17: still invoke callback with nullptr so pending_tasks drain
            // can decrement on the cancel path.
            if (canceled && canceled->load()) {
                if (pix) fz_drop_pixmap(ctx, pix);
                if (req.on_complete) req.on_complete(nullptr, ctx);
                notify_text_dropped(impl, req);
                continue;
            }

            // Run user callback OUTSIDE the lock to avoid deadlocks if they
            // call back into the engine (e.g. submit from within on_complete).
            // Ownership of pix transfers to the callback per D2.
            if (req.on_complete) {
                req.on_complete(pix, ctx);
                // (#98) Text only after a non-null pixmap: pix is not read
                // again, only tested. A failed page load, rasterise or invert
                // has no text (pinned by "sends no text after a failed render").
                if (pix && maybe_deliver_text(impl, req, canceled, ctx, idx))
                    notify_text_dropped(impl, req);
            } else if (pix) {
                // No callback supplied; we own pix — drop to avoid a leak.
                fz_drop_pixmap(ctx, pix);
            }
        }
    }
};

RenderEngine::RenderEngine(Document& doc, std::size_t n, PageCache* cache,
                           std::optional<std::string_view> password, DocumentShare share)
    : impl_(std::make_unique<Impl>()) {
    if (n == 0)
        throw std::invalid_argument("RenderEngine: num_workers must be >= 1");

    // (#232) The Document's chapter table, read FIRST, before any context is
    // cloned: its Foreground hold throws std::system_error on re-entry (#70),
    // and here that leaves nothing behind. Both modes read it here (spec §4.3).
    auto table = detail::ChapterPagesAccess::table(doc);

    impl_->num_workers = n;
    impl_->cache = cache;  // non-owning; may be null (direct render path)
    impl_->worker_ctxs.reserve(n);

    // Clone all contexts first; clean up on failure.
    try {
        for (std::size_t i = 0; i < n; ++i) {
            fz_context* ctx = doc.clone_context();
            if (!ctx) {
                throw std::runtime_error("RenderEngine: failed to clone fz_context "
                                         "(is the Document open?)");
            }
            impl_->worker_ctxs.push_back(ctx);
        }
    } catch (...) {
        for (auto* c : impl_->worker_ctxs) fz_drop_context(c);
        impl_->worker_ctxs.clear();
        throw;
    }

    // (#229) Shared: the workers borrow `doc`'s own document, so there is
    // nothing to open and no password to read.
    if (share == DocumentShare::Shared) {
        impl_->shared = &doc;
        impl_->chapters = std::move(table);   // no check: the workers borrow `doc` itself
    } else {
        impl_->open_worker_documents(doc, password, table);
    }

    // Spawn workers only after all contexts and docs are ready.
    try {
        // Inside the try: a std::bad_alloc from the reserve must reach the
        // rollback below, since a throwing constructor runs no ~RenderEngine
        // and Impl drops no document or context of its own.
        impl_->workers.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            impl_->workers.emplace_back(&Impl::worker_loop, impl_.get(), i);
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lk(impl_->mtx);
            impl_->stopping = true;
        }
        impl_->cv.notify_all();
        for (auto& t : impl_->workers) {
            if (t.joinable()) t.join();
        }
        for (std::size_t i = 0; i < impl_->worker_docs.size(); ++i) {
            fz_drop_document(impl_->worker_ctxs[i], impl_->worker_docs[i]);
        }
        impl_->worker_docs.clear();
        impl_->worker_chapters.clear();
        for (auto* c : impl_->worker_ctxs) fz_drop_context(c);
        impl_->worker_ctxs.clear();
        throw;
    }
}

void RenderEngine::begin_shutdown() noexcept {
    {
        std::lock_guard<std::mutex> lk(impl_->mtx);
        impl_->stopping = true;
    }
    impl_->cv.notify_all();
}

std::size_t RenderEngine::text_builds_started() const noexcept {
    return impl_->text_builds.load();
}

std::size_t RenderEngine::renders_started() const noexcept {
    return impl_->renders_started.load();
}

std::size_t RenderEngine::documents_opened() const noexcept {
    return impl_->opened;
}

RenderEngine::~RenderEngine() {
    if (impl_) {
        begin_shutdown();
        for (auto& t : impl_->workers) {
            if (t.joinable()) t.join();
        }
        // Each worker's doc is dropped on its own worker's ctx, BEFORE the
        // ctxs themselves are dropped. None in shared mode.
        for (std::size_t i = 0; i < impl_->worker_docs.size(); ++i) {
            fz_drop_document(impl_->worker_ctxs[i], impl_->worker_docs[i]);
        }
        impl_->worker_docs.clear();
        for (auto* c : impl_->worker_ctxs) fz_drop_context(c);
    }
}

// Starvation note: a steady stream of high-priority submissions can
// indefinitely delay low-priority work. Acceptable for Phase 2 — UI
// submissions are bounded per paint cycle. Revisit if needed later.
RenderEngine::RenderToken RenderEngine::submit(RenderRequest req) {
    RenderToken tok;
    tok.id = impl_->next_id.fetch_add(1);
    tok.canceled = req.cancel_flag ? req.cancel_flag
                                   : std::make_shared<std::atomic<bool>>(false);
    int prio = req.priority;
    {
        std::lock_guard<std::mutex> lk(impl_->mtx);
        std::size_t seq = impl_->next_seq++;
        impl_->q.push_back({prio, seq, std::move(req), tok.canceled});
        std::push_heap(impl_->q.begin(), impl_->q.end(), Impl::Compare{});
    }
    impl_->cv.notify_one();
    return tok;
}

void RenderEngine::cancel(const RenderToken& token) {
    // No lock required: the flag is a std::atomic, and the shared_ptr
    // keeps it alive for as long as either side holds a reference.
    if (token.canceled) token.canceled->store(true);
}

void RenderEngine::cancel_all_below_priority(int p) {
    // "Below priority p" means less urgent, i.e. priority value strictly
    // greater than p (lower value = more urgent in this engine).
    std::lock_guard<std::mutex> lk(impl_->mtx);
    for (auto& entry : impl_->q) {
        if (entry.priority > p && entry.canceled) {
            entry.canceled->store(true);
        }
    }
    // We do NOT remove entries from the heap — flagging is enough, and
    // leaving the heap untouched avoids any re-heapify cost.
}

void RenderEngine::cancel_background() {
    cancel_all_below_priority(0);
}

std::size_t RenderEngine::num_workers() const noexcept { return impl_->num_workers; }

std::size_t RenderEngine::pending_count() const noexcept {
    std::lock_guard<std::mutex> lk(impl_->mtx);
    return impl_->q.size();
}

} // namespace litepdf::core
