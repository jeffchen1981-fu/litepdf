#include "app/CrossTabSearch.hpp"

#include "core/DocumentView.hpp"
#include "ui/PdfCanvasLayout.hpp"

#include <mutex>
#include <utility>

namespace litepdf::app {

// ---------------------------------------------------------------------------
// Impl
//
// Per-dispatch state:
//   * `sentinel` — a shared_ptr<void> whose lifetime defines the current
//     dispatch's liveness. Every Hit holds a weak_ptr<void> to it. When
//     clear() or the next dispatch() runs, we drop this shared_ptr, so
//     all hits from the superseded dispatch observe an expired weak_ptr
//     on .lock(). This gives row-click handlers a cheap "is this result
//     from a still-live dispatch?" check.
//
//   * `tabs_snapshot` — the frozen list of TabRefs handed to dispatch().
//     Tabs opened after dispatch() are not joined (§D9).
//
//   * `observers` — per-tab record of (view, previous_observer) so we
//     can chain the caller's observer ahead of our aggregation callback.
//     On clear() we restore each session's previous observer so that
//     per-tab find-bar counter updates resume immediately (see I1 fix).
//     SearchSession::set_on_update takes the session's own mutex, so
//     the restore race-free against a worker that has already COPIED
//     the observer out from under the mutex: the worker runs the old
//     chained observer once more, future events see the restored one.
// ---------------------------------------------------------------------------
struct CrossTabSearch::Impl {
    mutable std::mutex                  m;
    OnUpdate                            on_update;

    // Bumped by dispatch() and clear() to invalidate in-flight
    // aggregation callbacks from the previous generation. The sentinel
    // is the user-visible half of the same invariant.
    std::shared_ptr<void>               sentinel;

    // One entry per TabRef in the current snapshot. `prev_observer`
    // is whatever was installed on the SearchSession at dispatch() time;
    // our chained observer calls it first, then our aggregator, then
    // CrossTabSearch::on_update.
    struct TabRec {
        litepdf::core::DocumentView*         view;
        std::wstring                         label;
        litepdf::core::SearchSession::OnUpdate prev_observer;

        // This tab's rows, by page: pages[p] is page p's hits, empty until it
        // lands. A page that lands touches its own slot only, whatever order
        // pages finish in. `taken` is how much of the session's landing list
        // is in here, and of which query.
        std::vector<std::vector<litepdf::core::SearchSession::Hit>> pages;
        std::size_t                                hit_count = 0;
        litepdf::core::SearchSession::LandedCursor taken;
    };
    // In dispatch order, which is the order of the rows.
    std::vector<TabRec>                 tabs;

    Hit make_hit(const TabRec& tab, const std::vector<litepdf::core::SearchSession::Hit>& page,
                 std::size_t i) const {
        return Hit{tab.label, page[i].page, i, page[i].geom, sentinel, tab.view};
    }
    std::size_t total() const {
        std::size_t n = 0;
        for (const auto& tab : tabs) n += tab.hit_count;
        return n;
    }
};

// ---------------------------------------------------------------------------
// ctor / dtor
// ---------------------------------------------------------------------------
CrossTabSearch::CrossTabSearch() : impl_(std::make_unique<Impl>()) {}
CrossTabSearch::~CrossTabSearch() = default;

// ---------------------------------------------------------------------------
// dispatch
// ---------------------------------------------------------------------------
void CrossTabSearch::dispatch(std::wstring                        query,
                              litepdf::core::SearchSession::Flags flags,
                              std::vector<TabRef>                 tabs) {
    // Phase 0: restore per-session observers from any previous dispatch
    // before we capture `sess.on_update()` below. Without this, a
    // second cross-tab scan would read the *previous* dispatch's
    // chained lambda as its "prev" and nest indefinitely on every
    // Ctrl+Shift+F. clear() is safe to call on a fresh instance too
    // (no-op).
    clear();

    // Phase 1: drop old state under lock. Dropping the old sentinel
    // here expires every Hit from the previous dispatch, even ones
    // a caller still holds a copy of. This is the epoch bump — in-flight
    // aggregation lambdas from the prior generation look up a weak_ptr to
    // this sentinel and bail when it's expired.
    std::shared_ptr<void> new_sentinel = std::make_shared<int>(0);
    std::weak_ptr<void>   weak_sentinel = new_sentinel;

    std::vector<Impl::TabRec> new_recs;
    new_recs.reserve(tabs.size());
    for (const auto& t : tabs) {
        if (!t.view) continue;
        auto& sess = t.view->search();
        new_recs.push_back(Impl::TabRec{
            t.view, t.label, sess.on_update()  // capture whatever MainWindow set
        });
    }

    {
        std::lock_guard<std::mutex> g(impl_->m);
        impl_->sentinel = new_sentinel;
        impl_->tabs     = std::move(new_recs);
    }

    // Phase 2: install chained observer on each captured session and
    // kick off the search. We snapshot what we need by value into the
    // lambda; its body touches `impl_->tabs` (which a subsequent dispatch()
    // / clear() replaces) only under the mutex, after the epoch check.
    std::vector<Impl::TabRec> snapshot_copy;
    {
        std::lock_guard<std::mutex> g(impl_->m);
        snapshot_copy = impl_->tabs;  // shallow copy: pointers + labels + prev cb
    }

    for (std::size_t t = 0; t < snapshot_copy.size(); ++t) {
        const auto& rec = snapshot_copy[t];
        auto* view  = rec.view;
        auto* sess  = &view->search();
        auto  prev  = rec.prev_observer;

        // Capture `this` + weak_sentinel so the aggregator can detect a
        // superseded dispatch and return without touching impl_.
        sess->set_on_update([this, weak_sentinel, t, prev, sess]() {
            // Chain: let MainWindow's observer fire first so find-bar
            // counters keep refreshing.
            if (prev) prev();

            // Epoch check: if our dispatch has been superseded, our
            // sentinel is gone and we must not touch impl_ (which may
            // belong to a newer generation's state).
            auto live = weak_sentinel.lock();
            if (!live) return;

            // Take the pages that landed since this tab's last update: usually
            // the one that just did. The copy is made with our mutex free, so
            // two workers can both copy a page here; each puts it in the same
            // slot below. Never hold both mutexes.
            litepdf::core::SearchSession::LandedCursor from;
            {
                std::lock_guard<std::mutex> g(impl_->m);
                if (impl_->sentinel.get() != live.get()) return;
                from = impl_->tabs[t].taken;
            }
            auto landed = sess->landed_since(from);

            OnUpdate cb;
            // Rows this update takes out; freed after the mutex is released.
            decltype(Impl::TabRec::pages) dropped;
            {
                std::lock_guard<std::mutex> g(impl_->m);
                // Re-check epoch under lock; the sentinel might have
                // been dropped since the check above.
                if (impl_->sentinel.get() != live.get()) return;

                auto&       tab  = impl_->tabs[t];
                const auto& next = landed.next;
                // Another worker got here first with a newer query's pages.
                if (next.generation < tab.taken.generation) return;
                if (next.generation > tab.taken.generation) {
                    // The tab's own find bar searched: its rows follow it.
                    dropped.swap(tab.pages);
                    tab.hit_count = 0;
                    tab.taken     = {next.generation, 0};
                }
                for (auto& hits : landed.pages) {
                    const std::size_t p = hits.front().page;
                    if (p >= tab.pages.size()) tab.pages.resize(p + 1);
                    tab.hit_count += hits.size();
                    tab.hit_count -= tab.pages[p].size();
                    tab.pages[p].swap(hits);
                }
                if (next.pages > tab.taken.pages) tab.taken.pages = next.pages;
                cb = impl_->on_update;
            }
            if (cb) cb();
        });

        // (#140) Scan from the page on screen, wrapping to the front.
        const auto start = static_cast<std::size_t>(litepdf::ui::search_start_page(
            view->current_page(), view->page_count(), view->dual_page()));
        sess->set_query(query, flags, start);
    }
}

// ---------------------------------------------------------------------------
// clear
// ---------------------------------------------------------------------------
void CrossTabSearch::clear() {
    std::vector<Impl::TabRec> to_detach;
    {
        std::lock_guard<std::mutex> g(impl_->m);
        impl_->sentinel.reset();          // expire all outstanding weak_ptrs
        to_detach = std::move(impl_->tabs);   // the rows go with them
        impl_->tabs.clear();
    }

    // Restore each captured SearchSession's previous observer (I1 fix).
    // Without this, the first cross-tab scan permanently detaches the
    // per-tab find-bar counter observer that MainWindow installed at
    // WM_USER_OPEN_OK, so a post-scan Ctrl+F shows a stuck counter.
    //
    // Race analysis: SearchSession::set_on_update takes state->m; a
    // worker currently running the chained observer has already
    // *copied* the old observer out from under that mutex (see
    // SearchSession.cpp task lambda, the "cb = state->on_update" copy
    // under lock) and is executing outside the mutex — safe. Future
    // on_update() events see the restored observer.
    for (const auto& rec : to_detach) {
        if (rec.view) {
            rec.view->search().set_on_update(rec.prev_observer);
        }
    }
}

// ---------------------------------------------------------------------------
// observer / accessors
// ---------------------------------------------------------------------------
void CrossTabSearch::set_on_update(OnUpdate cb) {
    std::lock_guard<std::mutex> g(impl_->m);
    impl_->on_update = std::move(cb);
}

std::vector<CrossTabSearch::Hit> CrossTabSearch::hits() const {
    std::lock_guard<std::mutex> g(impl_->m);
    std::vector<Hit> out;
    out.reserve(impl_->total());
    for (const auto& tab : impl_->tabs) {
        for (const auto& page : tab.pages) {
            for (std::size_t i = 0; i < page.size(); ++i) {
                out.push_back(impl_->make_hit(tab, page, i));
            }
        }
    }
    return out;
}

std::size_t CrossTabSearch::hit_count() const {
    std::lock_guard<std::mutex> g(impl_->m);
    return impl_->total();
}

std::optional<CrossTabSearch::Hit> CrossTabSearch::hit_at(std::size_t index) const {
    std::lock_guard<std::mutex> g(impl_->m);
    for (const auto& tab : impl_->tabs) {
        if (index >= tab.hit_count) {
            index -= tab.hit_count;
            continue;
        }
        for (const auto& page : tab.pages) {
            if (index < page.size()) return impl_->make_hit(tab, page, index);
            index -= page.size();
        }
    }
    return std::nullopt;
}

}  // namespace litepdf::app
