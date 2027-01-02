#include "core/SearchSession.hpp"

#include "core/EscrowContext.hpp"
#include "core/GenerationAbort.hpp"
#include "core/SelectionRange.hpp"
#include "core/detail/ChapterPagesAccess.hpp"
#include "core/detail/Extraction.hpp"
#include "core/detail/OpenFailure.hpp"
#include "core/detail/PageHitsAccess.hpp"
#include "core/detail/PriorityGate.hpp"
#include "core/detail/ReadingDirection.hpp"
#include "core/detail/ReflowLayout.hpp"
#include "core/detail/SharedDocumentAccess.hpp"
#include "core/detail/TextPageAccess.hpp"

#include <mupdf/fitz.h>

#include <windows.h>  // WideCharToMultiByte, SecureZeroMemory, GetEnvironmentVariableW

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace litepdf::core {

namespace {

// #258 D16 (plan ruling 1): LITEPDF_EXTRACT_DELAY_MS, plain decimal digits
// clamped to [0, 50], anything else 0. Never throws: a failure reads as 0.
std::chrono::milliseconds read_extract_delay() noexcept {
    try {
        const wchar_t* const name = L"LITEPDF_EXTRACT_DELAY_MS";
        const DWORD need = ::GetEnvironmentVariableW(name, nullptr, 0);
        if (need == 0) return std::chrono::milliseconds{0};   // not set
        std::wstring buf(need, L'\0');
        const DWORD got = ::GetEnvironmentVariableW(name, buf.data(), need);
        if (got == 0 || got >= need) return std::chrono::milliseconds{0};
        buf.resize(got);
        return std::chrono::milliseconds{detail::parse_extract_delay_ms(buf)};
    } catch (...) {
        return std::chrono::milliseconds{0};
    }
}

// Read once per process (a function-local static); each session copies it at
// construction (Impl::extract_delay).
std::chrono::milliseconds extract_delay_from_env() noexcept {
    static const std::chrono::milliseconds delay = read_extract_delay();
    return delay;
}

}  // namespace

// ---------------------------------------------------------------------------
// Impl: shared state between the SearchSession and the task lambdas.
//
// State is nested inside Impl so the .hpp stays free of <atomic>, <mutex>,
// and other implementation detail. The one exception: the header includes
// <chrono> and <mutex> only for the #258 test seam's signatures; the
// session's state itself stays in Impl. Task lambdas capture a strong
// shared_ptr<State> (keeping State alive past session destruction) but
// the dispatcher's Task::state_weak holds the weak copy that governs
// runnability.
// ---------------------------------------------------------------------------
struct SearchSession::Impl {
    struct State {
        mutable std::mutex       m;
        std::wstring             query;
        Flags                    flags;
        // Atomic so the task lambda can check/reject stale runs without
        // taking the mutex in the fast path.
        std::atomic<std::uint64_t> epoch{0};
        // Live counter of task lambdas that have been submitted but whose
        // run() body has not yet returned. Incremented at submit time in
        // set_query() and decremented by an RAII scope guard at the top
        // of each task lambda so every early-return path (stale-epoch
        // skip, MuPDF throw, normal completion) decrements exactly once.
        // A task the dispatcher discards never runs; set_query() and
        // ~SearchSession subtract the count discard() returns instead.
        // ~SearchSession spins on this counter so no worker is still
        // using the session's context, document (its own, or the tab
        // Document's when shared) or scan mutex when the dtor drops them.
        std::atomic<int>         pending_tasks{0};
        std::vector<Hit>         hits;
        // The pages in `hits`, in the order they landed. Cleared with it.
        std::vector<std::size_t> landed;
        std::size_t              cursor = 0;
        // This generation's (reduced) start page; the first next()/prev()
        // places the cursor relative to it (#140).
        std::size_t              origin_page = 0;
        // False until the cursor is placed on a hit (by next(), prev(),
        // select_hit() or set_reference_page()); while false, current() is empty and a
        // page landing in `hits` has no cursor to keep in place.
        bool                     anchored = false;
        std::size_t              pages_remaining = 0;
        OnUpdate                 on_update;
    };

    const Document&                         doc;
    litepdf::app::ISearchDispatcher&        dispatcher;
    std::shared_ptr<State>                  state;
    // Per-generation cookies. Mutated only on the UI thread (set_query /
    // dtor); each generation's tasks capture their own cookie by value, so
    // workers never touch this object. See GenerationAbort.hpp.
    GenerationAbort                         gen;
    // Test seam; see SearchSession::set_after_reset_hook. UI thread only.
    std::function<void()>                   after_reset_hook;

    // The session's own context, and the document every scan runs on:
    //   Own (#130): `sdoc`, the session's own, opened at construction. A scan
    //     never touches the tab Document's, so it never takes its gate.
    //   Shared (#229, `shared`): no `sdoc`. Each page's scan borrows the tab
    //     Document's own document through detail::SharedDocumentAccess, under
    //     its gate in the Scan class, on this session's context.
    // scan_mtx serialises the dispatcher's workers on the context (and, for
    // Own, the document): MuPDF allows one document on several threads as
    // long as the uses never overlap (docs/reference/c/overview.md, rule 2).
    // Tasks capture a raw pointer to this Impl; ~SearchSession drains every
    // task before it drops these. They stay out of State on purpose: a task's
    // State reference can be the last one and die on a worker after the
    // Document has gone (the #61 shape, spec §3.6). ~SearchSession drops sdoc
    // explicitly; `escrow` then drops its context when Impl dies.
    EscrowContext                           escrow;
    fz_document*                            sdoc = nullptr;
    bool                                    shared = false;
    // (#232) The chapter table every scan loads by: Shared, the Document's,
    // unchecked, since the scans borrow the very document it was built from
    // (spec §4.5); Own, the Document's after the check against `sdoc`
    // (detail::table_for_copy), or null when that copy loads by flat number.
    // Null too for a document without chapters. Immutable, so the scans read
    // it without a lock.
    std::shared_ptr<const detail::ChapterPages> chapters;
    std::mutex                              scan_mtx;
    // (#229) fz_open_document calls made; see documents_opened().
    std::size_t                             opened = 0;

    // (#258) The background text extractor's store. Its own dispatcher owner
    // (D8), apart from `state`: set_query's discard never touches its tasks,
    // and the pool alternates the two owners. Its tasks share scan_mtx (and,
    // Shared, the gate's Scan class) with the search's, in the same lock
    // order: scan_mtx, then the gate, then `m`.
    struct ExtractState {
        std::mutex                 m;
        // Bumped under `m` by start_extraction, cancel_extraction and
        // fail_extraction (and by ~SearchSession): a task checks it before
        // scan_mtx, again under it, and a third time under `m` before it
        // stores (D11).
        std::atomic<std::uint64_t> epoch{0};
        // Tasks submitted whose body has not returned; the same contract as
        // State::pending_tasks, and ~SearchSession waits for both.
        std::atomic<int>           pending{0};
        // Guarded by `m`.
        std::uint64_t                         generation = 0;
        std::vector<std::pair<int, PageSpan>> landed;     // since the last take
        std::size_t                           remaining = 0;
        ExtractionEnd                         end = ExtractionEnd::Running;
        bool                                  end_reported = false;
        OnUpdate                              on_update;

        // The store reset of a start or a cancel (spec §3.3), under `m`.
        void reset() noexcept {
            landed.clear();
            remaining    = 0;
            end          = ExtractionEnd::Running;
            end_reported = false;
        }
    };

    std::shared_ptr<ExtractState>           extract;
    // (#258 D16) Copied at construction from the process-wide value (ruling 1);
    // the test seam overrides it. Read by each task when it runs.
    std::chrono::milliseconds               extract_delay;
    // (#258 ruling 9) Test seam. Read by each task when it runs.
    ExtractionTestHooks                     hooks;

    Impl(const Document& d, litepdf::app::ISearchDispatcher& disp)
        : doc(d), dispatcher(disp), state(std::make_shared<State>()),
          extract(std::make_shared<ExtractState>()),
          extract_delay(extract_delay_from_env()) {}

    // (#258 ruling 7) The one fail path, for a worker's throw and for
    // start_extraction's: if the epoch is still `ep`, record Failed and bump
    // the epoch (absorbing: the generation's other tasks return at their next
    // check, and a second failure records nothing), then call the observer
    // once, outside the store mutex. Never throws.
    void fail_extraction(std::uint64_t ep) noexcept {
        OnUpdate cb;
        try {
            {
                std::lock_guard<std::mutex> g(extract->m);
                if (extract->epoch.load(std::memory_order_acquire) != ep) return;
                // A recorded terminal state is absorbing too (D11, ruling 5):
                // an observer throw after the last store must not turn a
                // Completed generation into Failed.
                if (extract->end != ExtractionEnd::Running) return;
                extract->end = ExtractionEnd::Failed;
                extract->epoch.fetch_add(1, std::memory_order_acq_rel);
                cb = extract->on_update;
            }
            if (cb) cb();
        } catch (...) {
            // Failed is recorded before anything here can throw (the observer
            // copy or the call): only the post is lost.
        }
    }
};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
namespace {

std::string utf16_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, ws.c_str(),
                                  static_cast<int>(ws.size()),
                                  nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, ws.c_str(),
                          static_cast<int>(ws.size()),
                          out.data(), n, nullptr, nullptr);
    return out;
}

// Opens `path` on `ctx` and, when it needs a password, authenticates it with
// `pw`. Returns the document, or null with `step` set to the fixed text of the
// step that failed and `reason` to MuPDF's message (empty when there is none);
// nothing is left open on failure. No C++ object with a destructor lives in
// here, and nothing throws: fz_try is setjmp/longjmp (#179).
fz_document* open_scan_document(fz_context* ctx, const char* path, const char* pw,
                                const char*& step,
                                char (&reason)[detail::kOpenFailureReasonSize]) noexcept {
    fz_document* sdoc = nullptr;
    fz_var(sdoc);
    fz_try(ctx) {
        sdoc = fz_open_document(ctx, path);
        detail::apply_reflow_layout(ctx, sdoc);
    }
    fz_catch(ctx) {
        sdoc = nullptr;
        fz_strlcpy(reason, fz_convert_error(ctx, nullptr), sizeof reason);
    }
    if (!sdoc) {
        step = "SearchSession: fz_open_document failed";
        return nullptr;
    }

    // Ask once, right after the open and BEFORE any authentication, and never
    // again after a successful one: pdf_needs_password re-runs a blank
    // pdf_authenticate_password (pdf-crypt.c:826-833), and that failed blank
    // attempt resets the document's access and key (:803), de-authenticating
    // it. An encrypted document scanned without its key decrypts every
    // content stream to garbage and reports 0 hits, so a missing, empty or
    // wrong password must fail here rather than scan.
    int needs = 0;
    bool query_failed = false;
    fz_var(needs);
    fz_var(query_failed);
    fz_try(ctx) {
        needs = fz_needs_password(ctx, sdoc);
    }
    fz_catch(ctx) {
        query_failed = true;
        fz_strlcpy(reason, fz_convert_error(ctx, nullptr), sizeof reason);
    }
    if (query_failed) {
        // Rollback: drop the document on the context it was opened on.
        fz_drop_document(ctx, sdoc);
        step = "SearchSession: could not tell whether the document needs a password";
        return nullptr;
    }

    if (needs) {
        // Attempted whenever a password is needed, even an empty one, so the
        // document itself is what refuses (spec §3.2).
        int ok = 0;
        fz_var(ok);
        fz_try(ctx) {
            ok = fz_authenticate_password(ctx, sdoc, pw);
        }
        fz_catch(ctx) {
            ok = 0;
            fz_strlcpy(reason, fz_convert_error(ctx, nullptr), sizeof reason);
        }
        if (!ok) {
            fz_drop_document(ctx, sdoc);
            step = pw[0] == '\0' ? "SearchSession: document needs a password"
                                 : "SearchSession: password rejected";
            return nullptr;
        }
    }
    // (#276) As the Document did before it counted its pages: the read can repair
    // a damaged file, and this copy must end up with the same pages.
    (void)detail::read_right_to_left(ctx, sdoc);
    return sdoc;
}

}  // namespace

// ---------------------------------------------------------------------------
// ctor / dtor
// ---------------------------------------------------------------------------
SearchSession::SearchSession(const Document& doc,
                             litepdf::app::ISearchDispatcher& disp,
                             std::optional<std::string_view> password,
                             DocumentShare share)
    : impl_(std::make_unique<Impl>(doc, disp)) {
    // Everything is acquired into locals and moved into Impl only once the
    // whole open has succeeded, so a throw below leaves Impl empty: the
    // local `escrow` drops the context, after the document (if any) was
    // dropped on it. An encrypted Document that is not authenticated counts
    // as not open, so it yields an empty escrow too.
    EscrowContext escrow = doc.clone_escrow_context();
    if (!escrow.valid()) {
        throw std::runtime_error("SearchSession: could not clone the Document's "
                                 "context (is the Document open?)");
    }

    // (#232) The Document's chapter table, read right after the clone and
    // before the Shared/Own split, so both modes read it here: its Foreground
    // hold throws std::system_error on re-entry (#70), and that throw drops
    // only the local `escrow` (spec §4.3).
    auto table = detail::ChapterPagesAccess::table(doc);

    // (#229) Shared: the scans borrow `doc`'s own document, so there is
    // nothing to open and no password to read.
    if (share == DocumentShare::Shared) {
        impl_->shared = true;
        impl_->escrow = std::move(escrow);
        impl_->chapters = std::move(table);   // no check: the scans borrow `doc` itself
        return;
    }

    // fz_open_document takes UTF-8; path::u8string() is UTF-8 on MSVC, where
    // path::string() would be the ANSI code page. Same conversion as
    // RenderEngine's worker documents and Document::open.
#if defined(__cpp_lib_char8_t) && __cpp_lib_char8_t >= 201907L
    const auto path_u8 = doc.source_path().u8string();
    std::string path_str(reinterpret_cast<const char*>(path_u8.data()), path_u8.size());
#else
    std::string path_str = doc.source_path().u8string();
#endif
    if (path_str.empty()) {
        throw std::runtime_error("SearchSession: Document has no source path "
                                 "(is the Document open?)");
    }

    // fz_authenticate_password needs a NUL-terminated copy; it is wiped on
    // every exit from this constructor (Phase 8 D3), like RenderEngine's.
    struct WipeOnExit {
        std::string& s;
        ~WipeOnExit() { SecureZeroMemory(s.data(), s.size()); }
    };
    std::string pw(password.value_or(std::string_view{}));
    const WipeOnExit wipe{pw};

    // MuPDF's message from whichever step fails (#137). Taken with
    // fz_convert_error, which also marks the error handled, so dropping the
    // context does not log it a second time as an "UNHANDLED EXCEPTION!".
    // Copied into a fixed buffer: an allocating copy could throw before the
    // rollback that drops the document, leaking it and its file handle.
    const char* step = "";
    char reason[detail::kOpenFailureReasonSize] = "";
    fz_document* sdoc =
        open_scan_document(escrow.get(), path_str.c_str(), pw.c_str(), step, reason);
    if (!sdoc) throw std::runtime_error(detail::open_failure(step, reason));

    // (#232) After the open and authenticate, on the copy's own context: the
    // table only when this copy's chapter count matches it, else null (a file
    // replaced under the open Document), and the scans load by flat number.
    // noexcept.
    auto checked = detail::table_for_copy(escrow.get(), sdoc, std::move(table));

    // Commit; no step can throw (the last is a shared_ptr move).
    impl_->escrow   = std::move(escrow);
    impl_->sdoc     = sdoc;
    impl_->opened   = 1;
    impl_->chapters = std::move(checked);
}

SearchSession::~SearchSession() {
    // Drain every in-flight task before dropping the session's own document
    // and context, which those tasks use through raw pointers -- and, for a
    // shared session, before the tab Document whose document they borrow can
    // go (~DocumentView destroys the session first).
    //
    // Step 1: bump epoch so a task that has not started scanning yet --
    // one already popped, or one still queued on a dispatcher that cannot
    // discard (Step 2) -- returns without scanning, including one already
    // waiting on scan_mtx, which re-checks the epoch once it holds it. It
    // still pays one scope-guard decrement, which is what lets the drain
    // loop below terminate.
    // (#258) The extractor's tasks are cancelled the same way, in each step.
    auto& st = *impl_->state;
    auto& xs = *impl_->extract;
    st.epoch.fetch_add(1, std::memory_order_acq_rel);
    xs.epoch.fetch_add(1, std::memory_order_acq_rel);
    // Also abort the active generation's cookie so a task already building a
    // page's text stops at MuPDF's next cookie poll (before every content-
    // stream token in a PDF) and its match loop returns at once, instead of
    // finishing the page first. Formats whose build ignores the cookie
    // (ePub, FB2, SVG, CBZ) still finish the one page in progress (§3.4).
    impl_->gen.abort_active();

    // Step 2: discard this session's tasks still queued, and take their
    // count back -- they never run, so they never decrement it. Otherwise
    // they would have to wait for turns behind other tabs' scans before
    // each could return at its epoch check.
    // Both owners: the search's (`state`) and the extractor's (`extract`).
    const std::size_t discarded = impl_->dispatcher.discard(impl_->state);
    st.pending_tasks.fetch_sub(static_cast<int>(discarded), std::memory_order_acq_rel);
    const std::size_t x_discarded = impl_->dispatcher.discard(impl_->extract);
    xs.pending.fetch_sub(static_cast<int>(x_discarded), std::memory_order_acq_rel);

    // Step 3: spin-wait until every task not discarded, of either owner, has
    // executed its scope guard. On ThreadPoolDispatcher queued tasks were
    // discarded, so only tasks already popped are left. The pool runs one
    // task per owner at a time, and this session is two owners (#258 D8), so
    // both pool workers can be on this session at once, one of them waiting
    // on scan_mtx for the other (R4): this waits for at most one task of each
    // owner. A search task returns at its epoch check or stops at the cookie
    // poll (or, on a format whose build ignores the cookie, finishes its
    // page); an extractor task returns at its epoch check, the one waiting on
    // scan_mtx included (check #1b), or finishes the one page it is building
    // -- whose TextPage handle dies inside the task (ruling 2) -- and then
    // stores nothing (check #3); one in its D16 sleep wakes within 50 ms. A
    // task of a shared session (#229) may first wait for the Document's gate. Its
    // holder is the render worker, which finishes its hold, or a Foreground
    // caller on another thread -- never this (UI) thread, which holds the
    // gate only around MuPDF work and is here instead (detail/PriorityGate.hpp's
    // invariant). A waiting Scan is admitted after at most kScanAfterRenders
    // Render holds, so the wait is bounded while the engine still drains its
    // queue. A task already past epoch check #2 (an extractor task: past its
    // store) also calls its observer before its guard decrements; every
    // production observer posts, so the spin cannot deadlock on it.
    while (st.pending_tasks.load(std::memory_order_acquire) > 0 ||
           xs.pending.load(std::memory_order_acquire) > 0) {
        std::this_thread::yield();
    }

    // Step 4: no task can still be using the context or the document. Drop an
    // Own session's document on its own context; `escrow` drops the context
    // when Impl dies, after this. A shared session has none to drop.
    if (impl_->sdoc) {
        fz_drop_document(impl_->escrow.get(), impl_->sdoc);
        impl_->sdoc = nullptr;
    }
}

// ---------------------------------------------------------------------------
// set_query / clear
// ---------------------------------------------------------------------------
void SearchSession::set_query(std::wstring q, Flags f, std::size_t start_page) {
    auto& st = *impl_->state;

    // page_count() takes no lock. Read once, here: the scan starts at
    // `start` (reduced, so any start page is valid) and wraps forward.
    const std::size_t pages = impl_->doc.page_count();
    const std::size_t start = pages ? start_page % pages : 0;

    // Bump the epoch in the SAME critical section that clears the hits. A
    // superseded task re-checks the epoch under st.m before appending, so
    // it must never be able to take the mutex between the clear and the
    // bump -- it would see its own epoch and append stale hits to the
    // freshly cleared list.
    std::uint64_t ep = 0;
    {
        // Test seam (see set_after_reset_hook). Declared before the lock so
        // it fires on scope exit right AFTER the mutex is released: nothing
        // can sit between the unlock and the hook, so the seam's regression
        // test also catches a bump moved out of this block.
        struct AfterReset {
            const std::function<void()>& hook;
            ~AfterReset() { if (hook) hook(); }
        } after_reset{impl_->after_reset_hook};

        std::lock_guard<std::mutex> g(st.m);
        st.query           = std::move(q);
        st.flags           = f;
        st.hits.clear();
        st.landed.clear();
        st.cursor          = 0;
        st.origin_page     = start;
        st.anchored        = false;
        st.pages_remaining = 0;
        ep = st.epoch.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    // Discard the previous generations' tasks still queued, so this
    // generation's tasks do not wait behind them on this session's queue
    // (every generation shares `state`, one owner to the dispatcher). None
    // of them ran, so none will decrement pending_tasks: take their count
    // back here. Until then the count is briefly too high, never too low.
    // Above the empty-query return, so clear() discards too.
    const std::size_t discarded = impl_->dispatcher.discard(impl_->state);
    st.pending_tasks.fetch_sub(static_cast<int>(discarded), std::memory_order_acq_rel);

    // Start a new abort generation: this sets the PREVIOUS generation's
    // cookie `abort`, so a worker still building a page for the old query
    // stops at MuPDF's next poll, and mints a fresh cookie that this
    // generation's tasks share. (One shared cookie couldn't do this: MuPDF
    // forbids resetting `abort`, and this generation needs it at 0.)
    // Empty-query clears also abort prior in-flight work, which is the
    // desired behavior.
    std::shared_ptr<fz_cookie> cookie = impl_->gen.begin_generation();

    // Empty query: treat as "cleared" — no tasks, scan_complete=true
    // immediately (pages_remaining already zeroed above). This early return
    // MUST stay below begin_generation() above: clearing the query still has
    // to abort the prior generation's in-flight worker, so do not hoist this
    // check above the begin_generation() call.
    OnUpdate cb_snapshot;
    {
        std::lock_guard<std::mutex> g(st.m);
        cb_snapshot = st.on_update;
    }
    if (impl_->state->query.empty()) {
        if (cb_snapshot) cb_snapshot();
        return;
    }

    {
        std::lock_guard<std::mutex> g(st.m);
        st.pages_remaining = pages;
    }

    // If the document has no pages (unusual but not impossible), the
    // loop below is a no-op — just notify and return.
    if (pages == 0) {
        if (cb_snapshot) cb_snapshot();
        return;
    }

    // Capture a strong handle to State in each task's run lambda so the
    // state outlives the SearchSession in edge cases where a worker
    // thread is mid-execution when the session is destroyed. The
    // dispatcher itself holds a weak_ptr for the runnability gate.
    std::shared_ptr<Impl::State> state_strong = impl_->state;
    // The session's context, its own document or the Document to borrow
    // from, and its mutex (#130, #229), reached through Impl. A raw pointer:
    // ~SearchSession drains every task before Impl goes.
    Impl*                        self         = impl_.get();
    const std::string            needle_utf8  = utf16_to_utf8(state_strong->query);
    const Flags                  captured_flags = f;

    // All tasks at P2. The order pages complete in comes from the order they
    // are submitted -- the start page, then forward with wrap -- and the
    // dispatcher's per-owner FIFO, which runs one task of this session at a
    // time (spec #140 §3.1-3.3).
    for (std::size_t k = 0; k < pages; ++k) {
        const std::size_t i = (start + k) % pages;
        litepdf::app::ISearchDispatcher::Task t{};
        t.state_weak = std::weak_ptr<void>(
            std::static_pointer_cast<void>(state_strong));
        t.priority = 2;
        t.run = [state_strong, self, i, needle_utf8, captured_flags, ep, cookie]() {
            // RAII drain guard: always decrement pending_tasks on return,
            // whether we hit a stale-epoch exit below, a throw escapes the
            // scan, or we complete normally. This is what makes
            // ~SearchSession's spin-wait terminate. Declared first, so it
            // runs last: the scan lock below is already released when the
            // decrement lets ~SearchSession destroy the mutex.
            struct Guard {
                std::shared_ptr<Impl::State> s;
                ~Guard() {
                    s->pending_tasks.fetch_sub(1, std::memory_order_acq_rel);
                }
            } guard{state_strong};

            // Epoch check #1: caller may have bumped state->epoch after
            // we were submitted but before we started running.
            if (state_strong->epoch.load(std::memory_order_acquire) != ep) return;

            Document::SearchFlags df{ captured_flags.match_case,
                                      captured_flags.whole_word,
                                      captured_flags.regex };
            std::vector<Document::PageHit> raw_hits;
            {
                // One task at a time on the session's pair. Scoped to the
                // scan alone and opened after check #1, so it lives inside
                // the Guard's lifetime and unlocks before pending_tasks drops.
                std::lock_guard<std::mutex> scan_lock(self->scan_mtx);
                // Epoch check #1b: this task may have waited here while a
                // newer query superseded it. Without this re-check it would
                // run a whole stale build -- and on a format whose build
                // ignores the cookie (spec §3.4) nothing would cut it short.
                if (state_strong->epoch.load(std::memory_order_acquire) != ep) {
                    return;
                }
                // (#229) Shared: one gate hold in the Scan class around the
                // page's load, scan and drop (page_hits_on does all three), on
                // this session's context. scan_mtx is held while waiting for
                // the gate, which the lock order allows (PriorityGate.hpp). A
                // gate that refuses the acquire (std::system_error) leaves the
                // page with no hits, like a MuPDF failure. (#232) Both modes load
                // the page by chapter location when `chapters` holds it.
                if (self->shared) {
                    try {
                        detail::SharedDocumentAccess::with_document(
                            self->doc, detail::GateClass::Scan, [&](fz_document* d) {
                                raw_hits = detail::page_hits_on(self->escrow.get(), d,
                                                                self->chapters.get(), i,
                                                                needle_utf8, df, cookie.get());
                            });
                    } catch (const std::system_error&) {
                    }
                } else {
                    raw_hits = detail::page_hits_on(self->escrow.get(), self->sdoc,
                                                    self->chapters.get(), i, needle_utf8, df,
                                                    cookie.get());
                }
            }

            // Order this page's hits top to bottom before taking the state
            // mutex (#139). Stable, so hits sharing a line keep the order
            // the page reports them in: left to right.
            std::vector<Hit> page_hits;
            page_hits.reserve(raw_hits.size());
            for (auto& ph : raw_hits) page_hits.push_back(Hit{i, std::move(ph)});
            std::stable_sort(page_hits.begin(), page_hits.end(),
                [](const Hit& a, const Hit& b) { return a.geom.ul_y < b.geom.ul_y; });

            // Epoch check #2: we were busy in MuPDF; the user may have
            // typed more characters in the meantime. Drop stale results.
            OnUpdate cb;
            {
                std::lock_guard<std::mutex> g(state_strong->m);
                if (state_strong->epoch.load(std::memory_order_acquire) != ep) {
                    return;
                }
                // `hits` stays sorted by page, so this page's hits go in
                // as one block before the first hit of a later page. No
                // re-sort of the whole list under the mutex, which UI-thread
                // readers wait on (#139).
                auto& hits = state_strong->hits;
                const auto at = std::upper_bound(hits.begin(), hits.end(), i,
                    [](std::size_t p, const Hit& h) { return p < h.page; });
                // Keep the cursor on the hit it points at: hits inserted
                // at or before it push it right (#140).
                const auto index = static_cast<std::size_t>(at - hits.begin());
                const auto added = page_hits.size();
                hits.insert(at, std::make_move_iterator(page_hits.begin()),
                            std::make_move_iterator(page_hits.end()));
                if (added > 0) state_strong->landed.push_back(i);
                if (state_strong->anchored && index <= state_strong->cursor) {
                    state_strong->cursor += added;
                }
                if (state_strong->pages_remaining > 0) {
                    --state_strong->pages_remaining;
                }
                cb = state_strong->on_update;
            }
            if (cb) cb();
        };
        // Arm the drain counter per task, BEFORE its submit (the task may
        // run and decrement before submit returns). fetch_add (not store)
        // because a prior generation's tasks may still be in-flight — they
        // decrement via their own scope guards, so we must not clobber
        // their contribution by overwriting. The counter transiently
        // reflects "sum of in-flight across all generations", which is
        // exactly what ~SearchSession wants to drain down to zero. If
        // submit throws (e.g. bad_alloc on the queue push), the task never
        // reached a worker and will never decrement, so take its count
        // back — otherwise ~SearchSession would spin forever. The tasks
        // not yet built are simply never counted. This generation is left
        // partial (pages_remaining never reaches 0, so scan_complete()
        // stays false) until the next set_query resets it.
        st.pending_tasks.fetch_add(1, std::memory_order_acq_rel);
        try {
            impl_->dispatcher.submit(std::move(t));
        } catch (...) {
            st.pending_tasks.fetch_sub(1, std::memory_order_acq_rel);
            throw;
        }
    }
}

void SearchSession::set_after_reset_hook(std::function<void()> hook) {
    impl_->after_reset_hook = std::move(hook);
}

std::size_t SearchSession::documents_opened() const noexcept {
    return impl_->opened;
}

void SearchSession::clear() {
    set_query(L"", {});
}

bool SearchSession::query_compiles(const std::wstring& q, Flags f) const {
    const std::string utf8 = utf16_to_utf8(q);
    Document::SearchFlags df{ f.match_case, f.whole_word, f.regex };
    return impl_->doc.query_compiles(utf8, df);
}

// ---------------------------------------------------------------------------
// #258: the background text extractor (spec §3.3)
// ---------------------------------------------------------------------------
void SearchSession::start_extraction(std::uint64_t generation, int lo, int hi,
                                     const std::vector<int>& visible, int current) {
    auto& xs = *impl_->extract;

    // Bump the epoch and reset the store in ONE critical section, so a
    // superseded task's check-and-store (check #3, under the same mutex) is
    // atomic with it: it sees either the old epoch and stores before the
    // reset, or the new one and stores nothing.
    std::uint64_t ep = 0;
    {
        std::lock_guard<std::mutex> g(xs.m);
        ep = xs.epoch.fetch_add(1, std::memory_order_acq_rel) + 1;
        xs.reset();
        xs.generation = generation;
    }

    // Discard the previous extraction's tasks still queued and take their
    // count back, as set_query does: they never run, so never decrement it.
    const std::size_t discarded = impl_->dispatcher.discard(impl_->extract);
    xs.pending.fetch_sub(static_cast<int>(discarded), std::memory_order_acq_rel);

    std::shared_ptr<Impl::ExtractState> xs_strong = impl_->extract;
    Impl*                               self      = impl_.get();
    try {
        const std::vector<int> order = detail::extraction_order(lo, hi, visible, current);

        // `remaining` BEFORE the first submit: an inline dispatcher runs the
        // task inside submit(). Nothing to submit (a one-page range, or only
        // the current page) is Completed at once, with no observer call
        // (ruling 6): the caller drains once itself (D6).
        {
            std::lock_guard<std::mutex> g(xs.m);
            if (xs.epoch.load(std::memory_order_acquire) == ep) {
                xs.remaining = order.size();
                if (order.empty()) xs.end = ExtractionEnd::Completed;
            }
        }

        // One task per page in D7's order, at P2 like the search's. The
        // dispatcher runs one task of this owner at a time, in submission
        // order.
        for (const int page : order) {
            litepdf::app::ISearchDispatcher::Task t{};
            t.state_weak = std::weak_ptr<void>(std::static_pointer_cast<void>(xs_strong));
            t.priority   = 2;
            // `self` is a raw pointer, as in set_query: ~SearchSession drains
            // every task before Impl goes. The task reads self->hooks and
            // self->extract_delay when it runs, not here.
            t.run = [self, xs = xs_strong, ep, page, lo, hi]() {
                // RAII drain guard, declared first so it runs last: every
                // return below, and the catch, run before it decrements, and
                // the scan lock is already released when the decrement lets
                // ~SearchSession destroy the mutex.
                struct Guard {
                    std::shared_ptr<Impl::ExtractState> s;
                    ~Guard() { s->pending.fetch_sub(1, std::memory_order_acq_rel); }
                } guard{xs};

                // D11: every step below, the hooks included, is inside the try.
                try {
                    // D16: the delay, outside every lock.
                    if (self->extract_delay > std::chrono::milliseconds::zero()) {
                        std::this_thread::sleep_for(self->extract_delay);
                    }
                    if (self->hooks.at_delay) self->hooks.at_delay(page);

                    // Epoch check #1: a newer start, a cancel or the
                    // destructor may have run since the submit.
                    if (xs->epoch.load(std::memory_order_acquire) != ep) return;

                    // The selection the range builder sees: every page of
                    // [lo, hi] whole (D2). The ends' points stay default:
                    // nothing reads them (ruling 8).
                    TextSelection whole_sel;
                    whole_sel.anchor.page = lo;
                    whole_sel.extent.page = hi;
                    whole_sel.mode        = SelectMode::Chars;
                    whole_sel.whole       = true;

                    PageSpan span;
                    // Ruling 2 (spec §3.3, §7, the clone-outlives-root check):
                    // the page's TextPage handle is a local of this lambda, so
                    // it dies in here -- inside scan_mtx and, Shared, inside
                    // the Scan hold -- before the Guard decrements `pending`,
                    // which ~SearchSession waits on before it drops the
                    // session's context; the tab Document (the root) outlives
                    // the session. The handle must never outlive the task: its
                    // escrow clone would then outlive the context it was made
                    // from. Only the PageSpan, pure data, leaves.
                    bool entered = false;   // build_span ran: the gate admitted us
                    auto build_span = [&](fz_document* d) {
                        entered = true;
                        Document::TextPage text = detail::TextPageAccess::build(
                            self->escrow.get(), d, self->chapters.get(), page);
                        if (self->hooks.after_build) self->hooks.after_build(page);
                        SpanEnds e;
                        if (span_ends(whole_sel, page, text, e)) {
                            span = materialize_span(text, e, SelectMode::Chars, true);
                        }
                    };
                    {
                        // Both modes, scoped to the build: one task at a time
                        // on the session's context (and, Own, its document).
                        std::lock_guard<std::mutex> scan_lock(self->scan_mtx);
                        // Epoch check #1b: this task may have waited here
                        // while a newer start superseded it.
                        if (xs->epoch.load(std::memory_order_acquire) != ep) return;
                        if (self->hooks.before_build) self->hooks.before_build(page);
                        if (self->shared) {
                            // (#229) The Scan hold covers the build, the span
                            // and the handle's drop, inside scan_mtx: search's
                            // lock order. A gate that refuses the acquire
                            // (std::system_error) leaves the page an empty
                            // span (D11), like a page with no text; a
                            // system_error thrown from inside the build
                            // (`entered`) is a failure and propagates.
                            try {
                                detail::SharedDocumentAccess::with_document(
                                    self->doc, detail::GateClass::Scan, build_span);
                            } catch (const std::system_error&) {
                                if (entered) throw;
                            }
                        } else {
                            build_span(self->sdoc);
                        }
                    }

                    // Epoch check #3 (D11), under the store mutex: the commit
                    // point. A cancelled generation records nothing.
                    OnUpdate cb;
                    {
                        std::lock_guard<std::mutex> store(xs->m);
                        if (xs->epoch.load(std::memory_order_acquire) != ep) return;
                        xs->landed.emplace_back(page, std::move(span));
                        if (xs->remaining > 0 && --xs->remaining == 0) {
                            xs->end = ExtractionEnd::Completed;
                        }
                        cb = xs->on_update;
                    }
                    if (cb) cb();   // outside the store mutex (D9's post)
                } catch (...) {
                    // Ruling 7's helper: epoch-checked, absorbing, posts once.
                    self->fail_extraction(ep);
                }
            };
            // Arm the drain counter before the submit, and take it back if
            // the submit throws, as set_query does: the task then never
            // reached a worker and will never decrement.
            xs.pending.fetch_add(1, std::memory_order_acq_rel);
            try {
                impl_->dispatcher.submit(std::move(t));
            } catch (...) {
                xs.pending.fetch_sub(1, std::memory_order_acq_rel);
                throw;
            }
        }
    } catch (...) {
        // Ruling 7: a throw while building the order, a task or a submit is
        // the generation's Failed, through the workers' own fail path. The
        // tasks already queued return at their first check.
        impl_->fail_extraction(ep);
    }
}

void SearchSession::cancel_extraction() noexcept {
    auto& xs = *impl_->extract;
    {
        std::lock_guard<std::mutex> g(xs.m);
        xs.epoch.fetch_add(1, std::memory_order_acq_rel);
        xs.reset();
    }
    try {
        const std::size_t discarded = impl_->dispatcher.discard(impl_->extract);
        xs.pending.fetch_sub(static_cast<int>(discarded), std::memory_order_acq_rel);
    } catch (...) {
        // The tasks left queued return at their epoch check, and decrement.
    }
}

ExtractedBatch SearchSession::take_extracted() {
    auto& xs = *impl_->extract;
    ExtractedBatch b;
    std::lock_guard<std::mutex> g(xs.m);
    b.generation = xs.generation;
    b.spans      = std::move(xs.landed);
    xs.landed.clear();   // a moved-from vector is valid but unspecified
    // Ruling 5: a terminal state is reported by exactly one take.
    if (xs.end != ExtractionEnd::Running && !xs.end_reported) {
        b.end           = xs.end;
        xs.end_reported = true;
    }
    return b;
}

void SearchSession::set_on_extraction_update(OnUpdate cb) {
    std::lock_guard<std::mutex> g(impl_->extract->m);
    impl_->extract->on_update = std::move(cb);
}

void SearchSession::set_extraction_hooks(ExtractionTestHooks h) {
    impl_->hooks = std::move(h);
}

void SearchSession::set_extraction_delay(std::chrono::milliseconds d) {
    impl_->extract_delay = d;
}

std::mutex& SearchSession::scan_mutex_for_test() noexcept {
    return impl_->scan_mtx;
}

// ---------------------------------------------------------------------------
// Observer / cursor
// ---------------------------------------------------------------------------
void SearchSession::set_on_update(OnUpdate cb) {
    std::lock_guard<std::mutex> g(impl_->state->m);
    impl_->state->on_update = std::move(cb);
}

SearchSession::OnUpdate SearchSession::on_update() const {
    std::lock_guard<std::mutex> g(impl_->state->m);
    return impl_->state->on_update;
}

namespace {

// Index of the first hit on or after `page` in `hits` (sorted by page);
// hits.size() if there is none.
std::size_t first_hit_at_or_after(const std::vector<SearchSession::Hit>& hits,
                                  std::size_t page) {
    const auto it = std::lower_bound(hits.begin(), hits.end(), page,
        [](const SearchSession::Hit& h, std::size_t p) { return h.page < p; });
    return static_cast<std::size_t>(it - hits.begin());
}

bool same_rect(const Document::PageHit& a, const Document::PageHit& b) {
    return a.ul_x == b.ul_x && a.ul_y == b.ul_y && a.ur_x == b.ur_x && a.ur_y == b.ur_y &&
           a.ll_x == b.ll_x && a.ll_y == b.ll_y && a.lr_x == b.lr_x && a.lr_y == b.lr_y;
}

}  // namespace

void SearchSession::set_reference_page(std::size_t page) {
    auto& st = *impl_->state;
    std::lock_guard<std::mutex> g(st.m);
    if (st.hits.empty()) {
        st.cursor = 0;
        return;
    }
    // First hit at-or-after `page`, wrapping to the first hit.
    const std::size_t i = first_hit_at_or_after(st.hits, page);
    st.cursor = i == st.hits.size() ? 0 : i;
    st.anchored = true;
}

std::optional<SearchSession::Hit> SearchSession::current() const {
    std::lock_guard<std::mutex> g(impl_->state->m);
    if (!impl_->state->anchored) return std::nullopt;
    return impl_->state->hits[impl_->state->cursor];
}

std::optional<SearchSession::Hit>
SearchSession::next(std::optional<std::size_t> from_page) {
    auto& st = *impl_->state;
    std::lock_guard<std::mutex> g(st.m);
    if (st.hits.empty()) return std::nullopt;
    if (!st.anchored) {
        // First use: the first hit on or after the page on screen.
        const std::size_t i =
            first_hit_at_or_after(st.hits, from_page.value_or(st.origin_page));
        st.cursor = i == st.hits.size() ? 0 : i;
        st.anchored = true;
    } else {
        st.cursor = (st.cursor + 1) % st.hits.size();
    }
    return st.hits[st.cursor];
}

std::optional<SearchSession::Hit>
SearchSession::prev(std::optional<std::size_t> from_page) {
    auto& st = *impl_->state;
    std::lock_guard<std::mutex> g(st.m);
    if (st.hits.empty()) return std::nullopt;
    const auto n = st.hits.size();
    if (!st.anchored) {
        // First use: the hit just before the first one on or after the page
        // on screen, wrapping to the last.
        const std::size_t i =
            first_hit_at_or_after(st.hits, from_page.value_or(st.origin_page));
        st.cursor = (i + n - 1) % n;
        st.anchored = true;
    } else {
        st.cursor = (st.cursor + n - 1) % n;
    }
    return st.hits[st.cursor];
}

bool SearchSession::select_hit(const Hit& h, std::size_t index_on_page) {
    auto& st = *impl_->state;
    std::lock_guard<std::mutex> g(st.m);
    const std::size_t i = first_hit_at_or_after(st.hits, h.page) + index_on_page;
    st.anchored = i < st.hits.size() && st.hits[i].page == h.page &&
                  same_rect(st.hits[i].geom, h.geom);
    st.cursor = st.anchored ? i : 0;
    return st.anchored;
}

SearchSession::Progress SearchSession::progress() const {
    const auto& st = *impl_->state;
    std::lock_guard<std::mutex> g(st.m);
    Progress p;
    if (st.anchored) p.current = st.cursor;
    p.total    = st.hits.size();
    p.complete = st.pages_remaining == 0;
    return p;
}

std::size_t SearchSession::hit_count() const {
    std::lock_guard<std::mutex> g(impl_->state->m);
    return impl_->state->hits.size();
}

bool SearchSession::scan_complete() const {
    std::lock_guard<std::mutex> g(impl_->state->m);
    return impl_->state->pages_remaining == 0;
}

namespace {

// `hits` is sorted by page: the page's hits are one contiguous range.
std::vector<SearchSession::Hit> copy_page(
    const std::vector<SearchSession::Hit>& hits, std::size_t page) {
    const auto first = std::lower_bound(hits.begin(), hits.end(), page,
        [](const SearchSession::Hit& h, std::size_t p) { return h.page < p; });
    const auto last = std::upper_bound(first, hits.end(), page,
        [](std::size_t p, const SearchSession::Hit& h) { return p < h.page; });
    return std::vector<SearchSession::Hit>(first, last);
}

}  // namespace

std::vector<SearchSession::Hit>
SearchSession::hits_for_page(std::size_t page) const {
    std::lock_guard<std::mutex> g(impl_->state->m);
    return copy_page(impl_->state->hits, page);
}

SearchSession::Landed SearchSession::landed_since(LandedCursor from) const {
    const auto& st = *impl_->state;
    Landed out;
    std::lock_guard<std::mutex> g(st.m);
    // set_query bumps the epoch in the critical section that clears the hits,
    // so under the mutex the epoch names the query `landed` belongs to.
    out.next.generation = st.epoch.load(std::memory_order_acquire);
    out.next.pages      = st.landed.size();
    const std::size_t begin =
        from.generation == out.next.generation ? from.pages : 0;
    for (std::size_t k = begin; k < st.landed.size(); ++k) {
        out.pages.push_back(copy_page(st.hits, st.landed[k]));
    }
    return out;
}

}  // namespace litepdf::core
