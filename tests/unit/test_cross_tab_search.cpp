// Tests for app::CrossTabSearch — cross-tab fan-out orchestrator
// (Phase 6 Task 11).
//
// Uses the deterministic search.pdf fixture (Phase 6 Task 2):
//   Lorem=15 per document, so 2 copies => 30 aggregated hits.
//
// InlineDispatcher runs tasks synchronously on submit(), so after
// dispatch() returns every page has already been scanned and every
// observer callback (including our chained aggregator) has fired.

#include "app/CrossTabSearch.hpp"
#include "app/SearchDispatcher.hpp"
#include "core/Document.hpp"
#include "core/DocumentView.hpp"
#include "core/SearchSession.hpp"
#include "search_test_kit.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace litepdf::app;
using namespace litepdf::core;
using litepdf::test_kit::DeferredDispatcher;

namespace {

Document open_search_fixture() {
    Document d;
    auto err = d.open(std::filesystem::path("tests/fixtures/search.pdf"));
    REQUIRE_FALSE(err.has_value());
    return d;
}

}  // namespace

TEST_CASE("CrossTabSearch aggregates hits from 2 views", "[crosstab]") {
    InlineDispatcher dispatcher;
    auto v1 = std::make_unique<DocumentView>(open_search_fixture(), dispatcher);
    auto v2 = std::make_unique<DocumentView>(open_search_fixture(), dispatcher);

    CrossTabSearch xts;
    xts.dispatch(L"Lorem", SearchSession::Flags{},
                 {{v1.get(), L"search1.pdf"}, {v2.get(), L"search2.pdf"}});

    // 15 Lorem hits per fixture copy * 2 tabs = 30.
    REQUIRE(xts.hit_count() == 30);

    // Every hit should carry a label and a live session_state weak_ptr.
    const auto all = xts.hits();
    REQUIRE(all.size() == 30);
    std::size_t from_v1 = 0, from_v2 = 0;
    for (const auto& h : all) {
        REQUIRE_FALSE(h.file_label.empty());
        REQUIRE_FALSE(h.session_state.expired());
        if (h.view_at_submit == v1.get()) ++from_v1;
        if (h.view_at_submit == v2.get()) ++from_v2;
    }
    REQUIRE(from_v1 == 15);
    REQUIRE(from_v2 == 15);

    // #272: one hit at a time, the same as the snapshot's, page text included.
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto one = xts.hit_at(i);
        REQUIRE(one.has_value());
        CHECK(one->view_at_submit == all[i].view_at_submit);
        CHECK(one->page == all[i].page);
        CHECK(one->geom.snippet_utf8 == all[i].geom.snippet_utf8);
        CHECK(one->geom.snippet_utf8.size() > std::string("Lorem").size());
    }
    CHECK_FALSE(xts.hit_at(all.size()).has_value());
}

// #274: a row click moves its tab's cursor to the row's hit, as MainWindow does.
TEST_CASE("CrossTabSearch: a row selects its own hit in its tab", "[crosstab]") {
    InlineDispatcher dispatcher;
    auto v1 = std::make_unique<DocumentView>(open_search_fixture(), dispatcher);
    auto v2 = std::make_unique<DocumentView>(open_search_fixture(), dispatcher);

    CrossTabSearch xts;
    xts.dispatch(L"Lorem", SearchSession::Flags{},
                 {{v1.get(), L"search1.pdf"}, {v2.get(), L"search2.pdf"}});
    const auto all = xts.hits();
    REQUIRE(all.size() == 30);

    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto row = xts.hit_at(i);
        REQUIRE(row.has_value());
        CHECK(row->index_on_page == all[i].index_on_page);
        auto& session = row->view_at_submit->search();
        CHECK(session.select_hit({row->page, row->geom}, row->index_on_page));
        CHECK(session.progress().current == i % 15);
    }
}

TEST_CASE("CrossTabSearch weak-ref protects against view destruction",
          "[crosstab]") {
    InlineDispatcher dispatcher;
    auto view = std::make_unique<DocumentView>(open_search_fixture(), dispatcher);

    CrossTabSearch xts;
    xts.dispatch(L"Lorem", SearchSession::Flags{},
                 {{view.get(), L"search.pdf"}});
    REQUIRE(xts.hit_count() == 15);

    // Close the tab. The Hit entries still live in xts.hits() and their
    // view_at_submit pointers now dangle — the weak_ptr liveness token
    // is what row-click handlers must consult before dereferencing.
    view.reset();

    // hits() must be callable without crashing; the entries' weak_ptrs
    // are still valid (they point to CrossTabSearch's sentinel, not the
    // view), but view_at_submit is dangling. We intentionally don't
    // deref view_at_submit here.
    auto snapshot = xts.hits();
    (void)snapshot;
    SUCCEED("no crash after view destruction");

    // clear() after the owning view is gone must also not crash — it
    // would previously try to detach observers via view->search(),
    // which is why CrossTabSearch::clear() moves tabs out under lock
    // BEFORE detaching. The tab is already gone by then.
    // NOTE: we don't call clear() here because detach touches the
    // destroyed view. The design contract is "the caller clears before
    // closing tabs" — matching the snapshot-frozen semantics of §D9.
}

TEST_CASE("CrossTabSearch: each tab scans from its own page first",
          "[crosstab]") {
    DeferredDispatcher d;
    auto v1 = std::make_unique<DocumentView>(open_search_fixture(), d);
    auto v2 = std::make_unique<DocumentView>(open_search_fixture(), d);
    v1->set_current_page(5);
    v2->set_current_page(2);

    CrossTabSearch xts;
    xts.dispatch(L"Page", SearchSession::Flags{},
                 {{v1.get(), L"a"}, {v2.get(), L"b"}});

    // v1's seven tasks were queued before v2's, in submission order, so
    // slot 0 is v1's first page and slot 7 is v2's first page.
    d.run(0);
    d.run(7);
    CHECK(!v1->search().hits_for_page(5).empty());
    CHECK(!v2->search().hits_for_page(2).empty());

    // Run the tail for completeness; the views do not require it
    // (~SearchSession discards whatever is still queued).
    d.run_all();
}

namespace {

// What a results row shows, without the liveness token.
struct Row {
    std::wstring  label;
    std::size_t   page;
    float         x, y;
    std::string   snippet;
    DocumentView* view;

    bool operator==(const Row& o) const {
        return label == o.label && page == o.page && x == o.x && y == o.y &&
               snippet == o.snippet && view == o.view;
    }
};

std::vector<Row> rows(const CrossTabSearch& xts) {
    std::vector<Row> out;
    for (const auto& h : xts.hits()) {
        out.push_back({h.file_label, h.page, h.geom.ul_x, h.geom.ul_y,
                       h.geom.snippet_utf8, h.view_at_submit});
    }
    return out;
}

// The rows the sessions themselves hold: tab order, then page order.
std::vector<Row> expected_rows(
    const std::vector<std::pair<DocumentView*, std::wstring>>& tabs) {
    std::vector<Row> out;
    for (const auto& [view, label] : tabs) {
        for (std::size_t p = 0; p < static_cast<std::size_t>(view->page_count()); ++p) {
            for (const auto& h : view->search().hits_for_page(p)) {
                out.push_back({label, h.page, h.geom.ul_x, h.geom.ul_y,
                               h.geom.snippet_utf8, view});
            }
        }
    }
    return out;
}

// Runs the tasks it was given on several threads at once, with no per-owner
// turn: two pages of one session can finish at the same time, in any order.
class RacingDispatcher final : public ISearchDispatcher {
public:
    void submit(Task t) override { tasks_.push_back(std::move(t)); }
    std::size_t discard(const std::weak_ptr<void>&) override { return 0; }

    void run_all(std::size_t threads) {
        std::atomic<std::size_t> next{0};
        std::vector<std::thread> pool;
        for (std::size_t t = 0; t < threads; ++t) {
            pool.emplace_back([&] {
                for (std::size_t i; (i = next.fetch_add(1)) < tasks_.size();) {
                    if (!tasks_[i].state_weak.expired()) tasks_[i].run();
                }
            });
        }
        for (auto& th : pool) th.join();
        tasks_.clear();
    }

private:
    std::vector<Task> tasks_;
};

}  // namespace

TEST_CASE("CrossTabSearch: rows stay in tab and page order when pages finish out of order",
          "[crosstab]") {
    DeferredDispatcher d;
    auto v1 = std::make_unique<DocumentView>(open_search_fixture(), d);
    auto v2 = std::make_unique<DocumentView>(open_search_fixture(), d);
    const auto pages = static_cast<std::size_t>(v1->page_count());
    REQUIRE(pages == 7);

    CrossTabSearch xts;
    std::size_t updates = 0;
    xts.set_on_update([&] { ++updates; });
    xts.dispatch(L"m", SearchSession::Flags{}, {{v1.get(), L"a"}, {v2.get(), L"b"}});

    // v1's pages are slots 0-6 and v2's are 7-13. The last one run is v1's.
    for (std::size_t slot : {12u, 5u, 7u, 0u, 6u, 13u, 2u, 8u, 9u, 1u, 11u, 4u, 10u, 3u}) {
        d.run(slot);
        const auto want = expected_rows({{v1.get(), L"a"}, {v2.get(), L"b"}});
        const auto got  = rows(xts);
        CHECK(got == want);
        // The row lookup the list view uses agrees with the snapshot.
        REQUIRE(xts.hit_count() == got.size());
        for (std::size_t i = 0; i < got.size(); ++i) {
            const auto one = xts.hit_at(i);
            REQUIRE(one.has_value());
            CHECK(one->page == got[i].page);
            CHECK(one->geom.ul_y == got[i].y);
            CHECK(one->view_at_submit == got[i].view);
        }
        CHECK_FALSE(xts.hit_at(got.size()).has_value());
    }
    CHECK(updates == 2 * pages);
    CHECK(xts.hit_count() > 2 * pages);
}

TEST_CASE("CrossTabSearch: two workers finishing one tab's pages at once lose no row",
          "[crosstab][threads]") {
    RacingDispatcher d;
    auto view = std::make_unique<DocumentView>(open_search_fixture(), d);
    const auto pages = static_cast<std::size_t>(view->page_count());
    REQUIRE(pages % 2 == 1);

    // The tab's own observer runs first, so it can hold each worker until
    // another one has landed a page too: both then add their pages at once. The
    // last page has no partner and does not wait.
    std::atomic<std::size_t> arrived{0};
    view->search().set_on_update([&] {
        const std::size_t me   = arrived.fetch_add(1);
        const std::size_t pair = (me / 2 + 1) * 2;
        while (me + 1 < pages && arrived.load() < pair) std::this_thread::yield();
    });

    CrossTabSearch xts;
    for (int iter = 0; iter < 200; ++iter) {
        arrived = 0;
        xts.dispatch(L"m", SearchSession::Flags{}, {{view.get(), L"a"}});
        d.run_all(2);

        const auto want = expected_rows({{view.get(), L"a"}});
        const auto got  = rows(xts);
        REQUIRE(want.size() > pages);
        REQUIRE(xts.hit_count() == want.size());
        REQUIRE(got == want);
    }
    xts.clear();
}

TEST_CASE("CrossTabSearch: a tab's own new query replaces that tab's rows",
          "[crosstab]") {
    DeferredDispatcher d;
    auto v1 = std::make_unique<DocumentView>(open_search_fixture(), d);
    auto v2 = std::make_unique<DocumentView>(open_search_fixture(), d);

    CrossTabSearch xts;
    xts.dispatch(L"Lorem", SearchSession::Flags{}, {{v1.get(), L"a"}, {v2.get(), L"b"}});
    d.run_all();
    REQUIRE(xts.hit_count() == 30);

    // The find bar searches the first tab while the results panel is open. Its
    // first page to land takes the old query's rows out of every page.
    v1->search().set_query(L"Page", SearchSession::Flags{});
    d.run(14 + 4);
    CHECK(rows(xts) == expected_rows({{v1.get(), L"a"}, {v2.get(), L"b"}}));
    d.run_all();
    CHECK(rows(xts) == expected_rows({{v1.get(), L"a"}, {v2.get(), L"b"}}));

    // Emptying the find bar empties that tab's rows, and no others.
    v1->search().clear();
    CHECK(xts.hit_count() == 15);
    CHECK(rows(xts) == expected_rows({{v1.get(), L"a"}, {v2.get(), L"b"}}));
}

TEST_CASE("CrossTabSearch: a superseded dispatch adds nothing and observers come back",
          "[crosstab]") {
    DeferredDispatcher d;
    auto view = std::make_unique<DocumentView>(open_search_fixture(), d);
    std::size_t own = 0;
    view->search().set_on_update([&] { ++own; });

    CrossTabSearch xts;
    std::size_t updates = 0;
    xts.set_on_update([&] { ++updates; });
    xts.dispatch(L"Page", SearchSession::Flags{}, {{view.get(), L"a"}});
    const auto first = view->search().on_update();
    d.run(3);
    d.run(1);
    const auto old_hits = xts.hits();
    REQUIRE_FALSE(old_hits.empty());
    CHECK(own == 2);

    xts.dispatch(L"m", SearchSession::Flags{}, {{view.get(), L"a"}});
    CHECK(old_hits.front().session_state.expired());
    CHECK(xts.hit_count() == 0);
    // A worker that copied the first dispatch's observer before the second
    // one runs it late: the tab's own observer fires, the rows do not move.
    d.run(7);
    const auto before = rows(xts);
    const auto count  = updates;
    first();
    CHECK(rows(xts) == before);
    CHECK(updates == count);
    d.run_all();
    CHECK(rows(xts) == expected_rows({{view.get(), L"a"}}));

    // clear() puts the tab's own observer back: it alone hears the next scan.
    xts.clear();
    CHECK(xts.hit_count() == 0);
    const auto own_before = own;
    const auto upd_before = updates;
    view->search().set_query(L"Lorem", SearchSession::Flags{});
    d.run_all();
    CHECK(own == own_before + 7);
    CHECK(updates == upd_before);
    CHECK(xts.hit_count() == 0);
}
