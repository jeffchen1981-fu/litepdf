// #258 whole-document Select All, PR 1: the background text extractor in
// core::SearchSession -- D7's order and D16's parser (pure, detail/Extraction.hpp),
// then the session's start / cancel / take / observer and its destructor.
//
// Uses search.pdf (7 pages, every page has text; "Lorem" 15 times in all).
// Most cases run on DeferredDispatcher, so the test thread decides when each
// task runs; the [threads] cases drive a real ThreadPoolDispatcher and bound
// every wait.

#include "app/SearchDispatcher.hpp"
#include "core/Document.hpp"
#include "core/SearchSession.hpp"
#include "core/SelectionExtraction.hpp"
#include "core/SelectionRange.hpp"
#include "core/TextSelection.hpp"
#include "core/detail/Extraction.hpp"
#include "core/detail/SharedDocumentAccess.hpp"
#include "gate_test_kit.hpp"
#include "search_session_test_access.hpp"
#include "search_test_kit.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace litepdf::core;
using namespace litepdf::app;
using litepdf::core::detail::extraction_order;
using litepdf::core::detail::parse_extract_delay_ms;
using litepdf::core::detail::GateClass;
using litepdf::core::detail::SharedDocumentAccess;
using litepdf::test_kit::DeferredDispatcher;

// --- D7's order and D16's parser (pure) ---------------------------------------

TEST_CASE("Extraction order puts visible pages first then wraps forward from the current page",
          "[search][extract]") {
    CHECK(extraction_order(0, 6, {2, 3, 4}, 3) == std::vector<int>{2, 4, 5, 6, 0, 1});
}

TEST_CASE("Extraction order submits each page once", "[search][extract]") {
    CHECK(extraction_order(0, 6, {3, 3, 4, 4, 9, -1}, 3) == std::vector<int>{4, 5, 6, 0, 1, 2});
    CHECK(extraction_order(0, 0, {}, 0).empty());
    CHECK(extraction_order(2, 4, {}, 7) == std::vector<int>{2, 3, 4});
}

TEST_CASE("Extraction delay parses digits and clamps to 50", "[search][extract]") {
    CHECK(parse_extract_delay_ms(L"") == 0);
    CHECK(parse_extract_delay_ms(L"abc") == 0);
    CHECK(parse_extract_delay_ms(L"-5") == 0);
    CHECK(parse_extract_delay_ms(L"7x") == 0);
    CHECK(parse_extract_delay_ms(L"20") == 20);
    CHECK(parse_extract_delay_ms(L"500") == 50);
    CHECK(parse_extract_delay_ms(L"99999999999999999999") == 50);
}

// --- The session --------------------------------------------------------------

namespace {

Document open_search_fixture() {
    Document doc;
    auto err = doc.open(std::filesystem::path("tests/fixtures/search.pdf"));
    REQUIRE_FALSE(err.has_value());
    return doc;
}

// The oracle: `page`'s whole text, built on the UI-thread path (the Document's
// own text_page) through the same range builder the extractor uses. Empty when
// span_ends finds no text.
std::string whole_text(const Document& doc, int page) {
    Document::TextPage text = doc.text_page(static_cast<std::size_t>(page));
    TextSelection sel;
    sel.anchor.page = page;
    sel.extent.page = page;
    sel.mode        = SelectMode::Chars;
    sel.whole       = true;
    SpanEnds e;
    if (!span_ends(sel, page, text, e)) return {};
    return materialize_span(text, e, SelectMode::Chars, true).text_utf8;
}

// Hooks that record every page whose build is about to start, in order.
SearchSession::ExtractionTestHooks recording_builds(std::vector<int>& built) {
    SearchSession::ExtractionTestHooks h;
    h.before_build = [&built](int page) { built.push_back(page); };
    return h;
}

std::vector<int> pages_of(const ExtractedBatch& b) {
    std::vector<int> out;
    for (const auto& s : b.spans) out.push_back(s.first);
    return out;
}

// Deletes `s` on a helper thread and waits up to `timeout` for it to return.
// A copy of test_search_session.cpp's helper: on timeout the thread is
// detached and the session leaked; the caller must then keep everything the
// spinning destructor can reach alive.
bool destroyed_within(std::unique_ptr<SearchSession> s,
                      std::chrono::milliseconds timeout) {
    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    if (done.wait_for(timeout) == std::future_status::ready) {
        t.join();
        return true;
    }
    t.detach();
    return false;
}

// Runs the first `fail_at - 1` submits inline and throws std::bad_alloc on
// the `fail_at`-th (#258 ruling 7: a throwing submit). Inline: the task runs
// inside submit(), as on the product's inline test dispatcher.
class FailOnSubmit final : public ISearchDispatcher {
public:
    explicit FailOnSubmit(int fail_at) : fail_at_(fail_at) {}
    void submit(Task t) override {
        if (++submits_ == fail_at_) throw std::bad_alloc();
        if (!t.state_weak.expired() && t.run) t.run();
    }

private:
    int fail_at_;
    int submits_ = 0;
};

Document open_fb2_fixture() {
    Document doc;
    auto err = doc.open(std::filesystem::path("tests/fixtures/strip-chapters.fb2"));
    REQUIRE_FALSE(err.has_value());
    return doc;
}

}  // namespace

TEST_CASE("SearchSession extract builds every other page in D7 order", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    std::vector<int> built;
    SearchSessionTestAccess::set_extraction_hooks(s, recording_builds(built));

    s.start_extraction(1, 0, 6, {2, 3, 4}, 3);
    CHECK(d.queued() == 6);
    d.run_all();
    CHECK(built == std::vector<int>{2, 4, 5, 6, 0, 1});

    const ExtractedBatch b = s.take_extracted();
    CHECK(b.generation == 1);
    REQUIRE(b.spans.size() == 6);
    CHECK(pages_of(b) == std::vector<int>{2, 4, 5, 6, 0, 1});
    for (const auto& [page, span] : b.spans) {
        INFO("page " << page);
        const std::string expected = whole_text(doc, page);
        CHECK_FALSE(expected.empty());   // every search.pdf page has text
        CHECK(span.text_utf8 == expected);
        CHECK_FALSE(span.quads.empty());
    }
    CHECK(b.end == ExtractionEnd::Completed);

    const ExtractedBatch again = s.take_extracted();
    CHECK(again.spans.empty());
    CHECK(again.end == ExtractionEnd::Running);
}

TEST_CASE("SearchSession extract calls the observer after each store", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });

    s.start_extraction(1, 0, 6, {}, 0);
    CHECK(calls == 0);
    d.run_all();
    CHECK(calls == 6);
}

TEST_CASE("SearchSession extract on a one-page range completes at once", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });

    s.start_extraction(1, 3, 3, {}, 3);
    CHECK(d.queued() == 0);
    CHECK(calls == 0);
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.generation == 1);
    CHECK(b.spans.empty());
    CHECK(b.end == ExtractionEnd::Completed);
}

TEST_CASE("SearchSession extract a new start cancels the previous one", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);

    s.start_extraction(1, 0, 6, {}, 0);
    d.run(0);                                  // generation 1 stores page 1
    s.start_extraction(2, 0, 6, {}, 0);
    CHECK(d.queued() == 6);                    // generation 1's five were discarded
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    CHECK(b.generation == 2);
    REQUIRE(b.spans.size() == 6);              // generation 1's page 1 is not among them
    CHECK(pages_of(b) == std::vector<int>{1, 2, 3, 4, 5, 6});
    CHECK(b.end == ExtractionEnd::Completed);
}

// #258 D8: the extractor is its own dispatcher owner, so set_query's discard
// of the search owner leaves its tasks queued.
TEST_CASE("SearchSession extract survives a find-bar query change", "[search][extract][threads]") {
    auto doc = std::make_unique<Document>(open_search_fixture());
    auto d   = std::make_unique<DeferredDispatcher>();
    auto s   = std::make_unique<SearchSession>(*doc, *d);

    s->start_extraction(1, 0, 6, {}, 0);
    s->set_query(L"Lorem", SearchSession::Flags{});
    CHECK(d->queued() == 13);                  // six extract tasks + seven search tasks
    d->run_all();

    const ExtractedBatch b = s->take_extracted();
    CHECK(b.spans.size() == 6);
    CHECK(b.end == ExtractionEnd::Completed);
    CHECK(s->hit_count() == 15);

    if (destroyed_within(std::move(s), std::chrono::seconds(5))) {
        SUCCEED("~SearchSession returned");
    } else {
        // Keep everything the spinning destructor can reach alive forever.
        (void)doc.release();
        (void)d.release();
        FAIL("~SearchSession still spinning 5 s after a query change during an extraction");
    }
}

TEST_CASE("SearchSession extract cancel discards and stores nothing", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });

    s.start_extraction(1, 0, 6, {}, 0);
    s.cancel_extraction();
    CHECK(d.queued() == 0);
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    CHECK(b.spans.empty());
    CHECK(b.end == ExtractionEnd::Running);
    CHECK(calls == 0);
}

// The hook fires after check #1b, under scan_mtx: only the store's re-check
// (check #3, under the store mutex) can drop the superseded page.
TEST_CASE("SearchSession extract a stale task stores nothing", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });

    s.start_extraction(1, 0, 6, {}, 0);
    bool fired = false;

    SECTION("a newer start while the page builds") {
        SearchSession::ExtractionTestHooks h;
        h.before_build = [&](int) {
            if (fired) return;
            fired = true;
            s.start_extraction(2, 0, 6, {}, 0);
        };
        SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));
        d.run(0);
        CHECK(fired);

        const ExtractedBatch b = s.take_extracted();
        CHECK(b.generation == 2);
        CHECK(b.spans.empty());
        CHECK(b.end == ExtractionEnd::Running);
        CHECK(calls == 0);
    }

    SECTION("a newer start, then a throw") {
        SearchSession::ExtractionTestHooks h;
        h.before_build = [&](int) {
            if (fired) return;
            fired = true;
            s.start_extraction(2, 0, 6, {}, 0);
            throw std::bad_alloc();
        };
        SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));
        d.run(0);
        CHECK(fired);

        // The stale task's failure is not generation 2's: nothing recorded.
        const ExtractedBatch b = s.take_extracted();
        CHECK(b.generation == 2);
        CHECK(b.spans.empty());
        CHECK(b.end == ExtractionEnd::Running);
        CHECK(calls == 0);
    }
}

// The pool's one worker is held by another owner's task, so none of the
// extractor's six tasks can run: the destructor returns only if it discards
// them. Shape of "SearchSession: destructor discards queued tasks".
TEST_CASE("SearchSession extract destructor discards queued tasks", "[search][extract][threads]") {
    using litepdf::test_kit::Events;
    using litepdf::test_kit::Gate;
    using litepdf::test_kit::GateGuard;

    // Heap-owned so a spinning destructor's reach can be leaked (A3).
    auto g_owner = std::make_shared<Gate>();
    auto ev_owner = std::make_shared<Events>();
    Gate&   g  = *g_owner;
    Events& ev = *ev_owner;
    auto doc_owner  = std::make_unique<Document>(open_search_fixture());
    auto pool_owner = std::make_unique<ThreadPoolDispatcher>(1);
    Document&             doc  = *doc_owner;
    ThreadPoolDispatcher& pool = *pool_owner;
    GateGuard guard(g);

    auto other = std::make_shared<int>(0);
    ISearchDispatcher::Task gt{};
    gt.state_weak = std::weak_ptr<void>(std::static_pointer_cast<void>(other));
    gt.run = [g_owner, ev_owner] {
        ev_owner->record("G");
        g_owner->wait();
    };
    pool.submit(std::move(gt));
    REQUIRE(ev.wait_for("G"));

    auto s = std::make_unique<SearchSession>(doc, pool);
    s->start_extraction(1, 0, 6, {}, 0);       // six queued behind G

    // Not destroyed_within: G must open on every path. A destructor that
    // waits on the queued tasks (plan Task 7 mutation 1) may spin for good:
    // then the thread is detached and everything it reaches is leaked, and
    // the test fails instead of hanging the run (#258 A3).
    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    const bool returned =
        done.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    g.open();
    if (returned || done.wait_for(std::chrono::seconds(2)) == std::future_status::ready) {
        t.join();
        if (!returned) FAIL("~SearchSession waited on the extractor's queued tasks");
        SUCCEED("~SearchSession returned while G held the only worker");
    } else {
        t.detach();
        (void)doc_owner.release();
        (void)pool_owner.release();
        FAIL("~SearchSession still spinning after G opened (queued tasks not discarded)");
    }
}

// Ruling 2: after_build runs while the page's TextPage (and its escrow clone)
// is alive; the destructor must wait for that task before it drops the context.
TEST_CASE("SearchSession extract destructor waits for a build in flight",
          "[search][extract][threads]") {
    using litepdf::test_kit::Events;
    using litepdf::test_kit::Gate;
    using litepdf::test_kit::GateGuard;

    // Heap-owned so a spinning destructor's reach can be leaked (A3).
    auto g_owner = std::make_shared<Gate>();
    auto ev_owner = std::make_shared<Events>();
    Gate&   g  = *g_owner;
    Events& ev = *ev_owner;
    auto doc_owner  = std::make_unique<Document>(open_search_fixture());
    auto pool_owner = std::make_unique<ThreadPoolDispatcher>(1);
    std::unique_ptr<SearchSession> s = std::make_unique<SearchSession>(*doc_owner, *pool_owner);
    GateGuard guard(g);   // after `s`: opens the gate before a REQUIRE failure destroys it

    SearchSession::ExtractionTestHooks h;
    h.after_build = [g_owner, ev_owner](int) {
        ev_owner->record("B");
        g_owner->wait();
    };
    SearchSessionTestAccess::set_extraction_hooks(*s, std::move(h));   // before the start
    s->start_extraction(1, 0, 6, {}, 0);
    REQUIRE(ev.wait_for("B"));

    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    const bool early =
        done.wait_for(std::chrono::milliseconds(200)) == std::future_status::ready;
    g.open();
    const bool returned =
        done.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (returned) {
        t.join();
    } else {
        // Plan Task 7 mutation 1: the destructor spins for good. Detach and
        // leak what it reaches, so the test fails instead of hanging (A3).
        t.detach();
        (void)doc_owner.release();
        (void)pool_owner.release();
    }
    CHECK_FALSE(early);
    CHECK(returned);
}

// Two owners on one session (D8): the pool serves the least recently served
// ready owner next, so the extractor and the search alternate on one worker.
TEST_CASE("SearchSession extract and search take turns on the pool",
          "[search][extract][threads]") {
    using litepdf::test_kit::Events;
    using litepdf::test_kit::Gate;
    using litepdf::test_kit::GateGuard;
    using litepdf::test_kit::poll_until;

    Gate   g;
    Events ev;
    Document doc = open_search_fixture();
    ThreadPoolDispatcher pool(1);
    GateGuard guard(g);

    auto other = std::make_shared<int>(0);
    ISearchDispatcher::Task gt{};
    gt.state_weak = std::weak_ptr<void>(std::static_pointer_cast<void>(other));
    gt.run = [&] {
        ev.record("G");
        g.wait();
    };
    pool.submit(std::move(gt));
    REQUIRE(ev.wait_for("G"));

    SearchSession s(doc, pool);
    SearchSession::ExtractionTestHooks h;
    h.before_build = [&](int) { ev.record("x"); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));   // before the start
    s.set_on_update([&] { ev.record("s"); });

    s.start_extraction(1, 0, 6, {}, 0);
    s.set_query(L"Lorem", SearchSession::Flags{});
    g.open();

    REQUIRE(poll_until([&] { return ev.snapshot().size() >= 5; }));   // "G" + four
    const std::vector<std::string> e = ev.snapshot();
    const std::vector<std::string> first4(e.begin() + 1, e.begin() + 5);
    INFO("events after G: " << first4[0] << first4[1] << first4[2] << first4[3]);
    CHECK((first4 == std::vector<std::string>{"x", "s", "x", "s"} ||
           first4 == std::vector<std::string>{"s", "x", "s", "x"}));
}

// Production runs ThreadPoolDispatcher(2), and a session is two owners (D8),
// so both workers can be on one session at once (spec §3.3, R4). Step 3 of
// ~SearchSession must then wait for the in-flight task of EACH owner. The
// first two sections park one task of each owner -- the search's in its
// observer, which runs before its drain guard, outside every lock; the
// extractor's in after_build, holding scan_mtx with a live TextPage -- delete
// the session on a helper thread, and open the two gates one at a time: the
// delete may return only after the second opens. Each order kills one
// counter dropped from Step 3's wait. The third section is R4 itself: the
// search's task waits on scan_mtx behind the parked build. It pins only that
// the destructor neither returns nor deadlocks there: it kills neither
// dropped counter, since the search's task cannot finish before the build
// releases the lock, and the extractor's task touches only its shared state
// after that.
TEST_CASE("SearchSession extract with two workers the destructor waits for both in-flight tasks",
          "[search][extract][threads]") {
    using litepdf::test_kit::Events;
    using litepdf::test_kit::Gate;
    using litepdf::test_kit::GateGuard;

    // Heap-owned so a spinning destructor's reach can be leaked (A3).
    auto gs_owner = std::make_shared<Gate>();   // the search's task parks here
    auto gx_owner = std::make_shared<Gate>();   // the extractor's task parks here
    auto ev_owner = std::make_shared<Events>();
    auto builds   = std::make_shared<std::atomic<int>>(0);
    auto searched = std::make_shared<std::atomic<int>>(0);
    Gate&   gs = *gs_owner;
    Gate&   gx = *gx_owner;
    Events& ev = *ev_owner;
    auto doc_owner  = std::make_unique<Document>(open_search_fixture());
    auto pool_owner = std::make_unique<ThreadPoolDispatcher>(2);
    std::unique_ptr<SearchSession> s = std::make_unique<SearchSession>(*doc_owner, *pool_owner);
    GateGuard guard(gs, gx);   // after `s`: opens both before a REQUIRE failure destroys it

    // Every build is counted; only the first parks.
    SearchSession::ExtractionTestHooks h;
    h.after_build = [gx_owner, ev_owner, builds](int) {
        if (builds->fetch_add(1) == 0) {
            ev_owner->record("B");
            gx_owner->wait();
        }
    };
    SearchSessionTestAccess::set_extraction_hooks(*s, std::move(h));   // before the start

    // The search's task first, on one worker; then the extractor's, on the
    // other (the search's owner is in flight, so its next task cannot start).
    auto park_both = [&] {
        s->set_on_update([gs_owner, ev_owner, searched] {
            if (searched->fetch_add(1) == 0) {
                ev_owner->record("S");
                gs_owner->wait();
            }
        });
        s->set_query(L"Lorem", SearchSession::Flags{});
        REQUIRE(ev.wait_for("S"));
        s->start_extraction(1, 0, 6, {}, 0);
        REQUIRE(ev.wait_for("B"));
    };

    Gate* first  = nullptr;   // opened once the delete has had 200 ms
    Gate* second = nullptr;   // if set, opened 200 ms after `first`
    SECTION("the extractor's task is released first") {
        park_both();
        first  = &gx;
        second = &gs;
    }
    SECTION("the search's task is released first") {
        park_both();
        first  = &gs;
        second = &gx;
    }
    SECTION("the search's task waits on the scan lock behind the parked build") {
        s->start_extraction(1, 0, 6, {}, 0);
        REQUIRE(ev.wait_for("B"));
        s->set_query(L"Lorem", SearchSession::Flags{});
        // The pool's other worker now takes the search's first task, which
        // waits on scan_mtx. Nothing in src marks that wait (after_reset_hook
        // fires on this thread, before any submit), so give it a settle time.
        // A worker that has not got there yet only makes this run weaker: the
        // destructor then discards the search's tasks instead.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        first = &gx;
    }

    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    const bool early =
        done.wait_for(std::chrono::milliseconds(200)) == std::future_status::ready;
    first->open();
    bool early_second = false;
    if (second) {
        early_second =
            done.wait_for(std::chrono::milliseconds(200)) == std::future_status::ready;
        second->open();
    }
    const bool returned =
        done.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (returned) {
        t.join();
    } else {
        // The destructor spins for good. Detach and leak what it reaches, so
        // the test fails instead of hanging (A3).
        t.detach();
        (void)doc_owner.release();
        (void)pool_owner.release();
    }
    CHECK_FALSE(early);          // both tasks were in flight
    CHECK_FALSE(early_second);   // the other owner's task was still parked
    CHECK(returned);
    // The destructor's epoch bump and discard came before the parked build
    // resumed, so no second build started.
    CHECK(builds->load() == 1);
}

// #258 spec §3.3 check #1b: on a real pool an extractor task can pass check
// #1 and then wait on scan_mtx -- in production behind the same session's
// search task on the pool's other worker (R4). A cancel that lands while it
// waits must stop it at check #1b, once it holds the lock: nothing is built.
// A holder thread stands in for the search's task on scan_mtx.
TEST_CASE("SearchSession extract with two workers a task superseded while waiting on the scan lock builds nothing",
          "[search][extract][threads]") {
    using litepdf::test_kit::Events;

    // Heap-owned so a spinning destructor's reach can be leaked (A3).
    auto ev_owner = std::make_shared<Events>();
    auto delayed  = std::make_shared<std::atomic<bool>>(false);
    Events& ev = *ev_owner;
    auto doc_owner  = std::make_unique<Document>(open_search_fixture());
    auto pool_owner = std::make_unique<ThreadPoolDispatcher>(2);
    std::unique_ptr<SearchSession> s = std::make_unique<SearchSession>(*doc_owner, *pool_owner);

    SearchSession::ExtractionTestHooks h;
    h.at_delay = [ev_owner, delayed](int) {
        if (!delayed->exchange(true)) ev_owner->record("D");
    };
    h.before_build = [ev_owner](int page) { ev_owner->record("build " + std::to_string(page)); };
    SearchSessionTestAccess::set_extraction_hooks(*s, std::move(h));   // before the start

    std::mutex&              scan = SearchSessionTestAccess::scan_mutex(*s);
    std::promise<void>       held;
    std::promise<void>       release;
    std::shared_future<void> release_f = release.get_future().share();
    bool released = false;
    auto do_release = [&] {
        if (!released) {
            released = true;
            release.set_value();
        }
    };
    // Declared after `s` and before the guard, so on any exit the guard
    // releases scan_mtx first, then the future's destructor joins the holder,
    // and only then can `s` (if still owned) be destroyed.
    std::future<void> holder;
    struct Releaser {
        std::function<void()> f;
        ~Releaser() { f(); }
    } releaser{do_release};

    holder = std::async(std::launch::async, [&scan, &held, release_f] {
        std::lock_guard<std::mutex> lk(scan);
        held.set_value();
        release_f.wait_for(std::chrono::seconds(5));
    });
    REQUIRE(held.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    s->start_extraction(1, 0, 6, {}, 0);
    REQUIRE(ev.wait_for("D"));
    // Check #1 is an atomic load right after at_delay, and scan_mtx comes
    // next; no hook sits between them, so give the worker a settle time to
    // pass check #1 and block on the lock. A worker that has not got there
    // by the cancel returns at check #1 instead: the run is then weaker,
    // never wrong.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    s->cancel_extraction();
    do_release();
    holder.get();

    // Nothing may be stored: the task is cancelled before it could store.
    const ExtractedBatch b = s->take_extracted();

    // Drain: the delete returns once the waiting task has run its guard.
    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    const bool returned =
        done.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (returned) {
        t.join();
    } else {
        t.detach();
        (void)doc_owner.release();
        (void)pool_owner.release();
    }
    CHECK(returned);
    const std::vector<std::string> e = ev.snapshot();
    std::string seen;
    for (const auto& name : e) seen += "[" + name + "]";
    INFO("events: " << seen);
    CHECK(e == std::vector<std::string>{"D"});   // no "build N": check #1b stopped it
    CHECK(b.spans.empty());
}

// --- Failure, refused gate, FB2 and password (D11, D13) -----------------------

TEST_CASE("SearchSession extract a failed page build gives an empty span", "[search][extract]") {
    Document doc;
    REQUIRE_FALSE(doc.open(std::filesystem::path("tests/fixtures/damaged-pages-text.pdf"))
                      .has_value());
    DeferredDispatcher d;
    SearchSession s(doc, d);

    s.start_extraction(1, 0, 7, {}, 0);
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    REQUIRE(b.spans.size() == 7);
    for (const auto& [page, span] : b.spans) {
        INFO("page " << page);
        if (page == 2 || page == 3 || page == 5 || page == 6) {
            CHECK(span.quads.empty());
            CHECK(span.text_utf8.empty());
        } else if (page == 1) {
            CHECK(span.text_utf8 == "Damaged fixture page 2.");
        }
    }
    CHECK(b.end == ExtractionEnd::Completed);
}

TEST_CASE("SearchSession extract a throw gives Failed and one final post", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });
    SearchSession::ExtractionTestHooks h;
    h.before_build = [](int page) { if (page == 4) throw std::bad_alloc(); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    s.start_extraction(1, 0, 6, {}, 0);   // order 1..6
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    CHECK(pages_of(b) == std::vector<int>{1, 2, 3});
    CHECK(b.end == ExtractionEnd::Failed);
    CHECK(calls == 4);   // three stores, one Failed

    CHECK(s.take_extracted().end == ExtractionEnd::Running);
}

TEST_CASE("SearchSession extract Failed is absorbing", "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    std::vector<int> built;
    SearchSession::ExtractionTestHooks h;
    h.before_build = [&built](int page) {
        built.push_back(page);
        if (page == 4) throw std::bad_alloc();
    };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    s.start_extraction(1, 0, 6, {}, 0);
    d.run_all();

    CHECK(built == std::vector<int>{1, 2, 3, 4});   // 5 and 6 never reach the hook
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.end == ExtractionEnd::Failed);
    CHECK(s.take_extracted().end != ExtractionEnd::Completed);
    CHECK(s.take_extracted().end != ExtractionEnd::Completed);
}

TEST_CASE("SearchSession extract a throwing submit gives Failed", "[search][extract]") {
    Document doc = open_search_fixture();
    FailOnSubmit d(3);
    int calls = 0;
    {
        SearchSession s(doc, d);
        s.set_on_extraction_update([&calls] { ++calls; });

        s.start_extraction(1, 0, 6, {}, 0);   // returns normally

        const ExtractedBatch b = s.take_extracted();
        CHECK(pages_of(b) == std::vector<int>{1, 2});
        CHECK(b.end == ExtractionEnd::Failed);
        CHECK(calls == 3);   // two stores, one Failed
    }   // the destructor returns: the pending count was taken back
    SUCCEED("~SearchSession returned");
}

TEST_CASE("SearchSession extract a worker failure then a throwing submit fails once",
          "[search][extract]") {
    Document doc = open_search_fixture();
    FailOnSubmit d(3);
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });
    SearchSession::ExtractionTestHooks h;
    h.before_build = [](int) { throw std::bad_alloc(); };   // the first page's build
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    s.start_extraction(1, 0, 6, {}, 0);

    CHECK(calls == 1);
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.spans.empty());
    CHECK(b.end == ExtractionEnd::Failed);
    CHECK(s.take_extracted().end == ExtractionEnd::Running);
}

TEST_CASE("SearchSession extract a throwing hook at the delay point gives Failed",
          "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] { ++calls; });
    SearchSession::ExtractionTestHooks h;
    h.at_delay = [](int) { throw std::bad_alloc(); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    s.start_extraction(1, 0, 6, {}, 0);
    d.run(0);

    CHECK(calls == 1);
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.spans.empty());
    CHECK(b.end == ExtractionEnd::Failed);
}

// D11: a gate that refuses the Scan acquire is an empty page, not a failure.
// The test thread already holds the document's gate (Foreground), so the Scan
// acquire inside the task is re-entrant and PriorityGate throws system_error.
TEST_CASE("SearchSession extract a refused Scan gate gives an empty span", "[search][extract]") {
    Document doc = open_fb2_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d, std::nullopt, DocumentShare::Shared);

    s.start_extraction(1, 0, 1, {}, 0);   // page 1 only
    REQUIRE(d.queued() == 1);
    SharedDocumentAccess::with_document(doc, GateClass::Foreground,
                                        [&](fz_document*) { d.run_all(); });

    const ExtractedBatch b = s.take_extracted();
    REQUIRE(b.spans.size() == 1);
    CHECK(b.spans[0].first == 1);
    CHECK(b.spans[0].second.quads.empty());
    CHECK(b.spans[0].second.text_utf8.empty());
    CHECK(b.end == ExtractionEnd::Completed);
}

// A1 (D11): only a refused gate is an empty span; a system_error thrown from
// inside the build is a failure.
TEST_CASE("SearchSession extract a system_error inside a shared build gives Failed",
          "[search][extract]") {
    Document doc = open_fb2_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d, std::nullopt, DocumentShare::Shared);
    SearchSession::ExtractionTestHooks h;
    h.after_build = [](int) {
        throw std::system_error(std::make_error_code(std::errc::io_error));
    };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    s.start_extraction(1, 0, 1, {}, 0);
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    CHECK(b.spans.empty());
    CHECK(b.end == ExtractionEnd::Failed);
}

// A2 (D11, ruling 5): a recorded Completed is absorbing too.
TEST_CASE("SearchSession extract an observer throw after the last store keeps Completed",
          "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);
    int calls = 0;
    s.set_on_extraction_update([&calls] {
        ++calls;
        throw std::bad_alloc();
    });

    s.start_extraction(1, 5, 6, {}, 5);   // one task: page 6
    REQUIRE(d.queued() == 1);
    d.run_all();

    CHECK(calls == 1);   // fail_extraction records nothing and posts nothing
    const ExtractedBatch b = s.take_extracted();
    CHECK(pages_of(b) == std::vector<int>{6});
    CHECK(b.end == ExtractionEnd::Completed);
}

TEST_CASE("SearchSession extract builds FB2 pages under the shared gate", "[search][extract]") {
    Document doc = open_fb2_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d, std::nullopt, DocumentShare::Shared);
    const int n = static_cast<int>(doc.page_count());
    REQUIRE(n > 1);

    s.start_extraction(1, 0, n - 1, {}, 0);
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    REQUIRE(b.spans.size() == static_cast<std::size_t>(n - 1));
    for (const auto& [page, span] : b.spans) {
        INFO("page " << page);
        CHECK(span.text_utf8 == whole_text(doc, page));
    }
    CHECK(b.end == ExtractionEnd::Completed);
    CHECK(s.documents_opened() == 0);
}

TEST_CASE("SearchSession extract reads an encrypted PDF with the session's password",
          "[search][extract]") {
    Document doc;
    const auto err = doc.open(std::filesystem::path("tests/fixtures/encrypted-text.pdf"));
    REQUIRE(err.has_value());
    REQUIRE(*err == Document::OpenError::NeedsPassword);
    REQUIRE(doc.authenticate("test"));
    REQUIRE(doc.page_count() == 1);

    DeferredDispatcher d;
    SearchSession s(doc, d, std::string_view{"test"});
    s.start_extraction(1, 0, 0, {}, -1);   // current outside the range: page 0 submitted
    REQUIRE(d.queued() == 1);
    d.run_all();

    const ExtractedBatch b = s.take_extracted();
    REQUIRE(b.spans.size() == 1);
    CHECK(b.spans[0].first == 0);
    CHECK(b.spans[0].second.text_utf8.find("ENCRYPTED") != std::string::npos);
    CHECK(b.end == ExtractionEnd::Completed);
}

// --- D16: the delay ------------------------------------------------------------

// #258 D16: the sleep runs before the epoch check and outside every lock. The
// at_delay hook runs right after the sleep, so a free scan mutex there proves
// the sleep did not hold it; a cancel there proves check #1 follows the delay.
TEST_CASE("SearchSession extract sleeps before the epoch check and outside the locks",
          "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);

    s.start_extraction(1, 0, 6, {}, 0);   // queue the generation-1 tasks
    REQUIRE(d.queued() == 6);

    bool             scan_free_at_delay = false;
    std::vector<int> built;
    SearchSession::ExtractionTestHooks h;
    h.at_delay = [&](int) {
        // try_lock from ANOTHER thread: one by the owning thread is undefined.
        scan_free_at_delay = std::async(std::launch::async, [&s] {
                                 if (!SearchSessionTestAccess::scan_mutex(s).try_lock()) {
                                     return false;
                                 }
                                 SearchSessionTestAccess::scan_mutex(s).unlock();
                                 return true;
                             }).get();
        s.cancel_extraction();
    };
    h.before_build = [&built](int page) { built.push_back(page); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));
    SearchSessionTestAccess::set_extraction_delay(s, std::chrono::milliseconds(1));

    d.run(0);

    CHECK(scan_free_at_delay);
    CHECK(built.empty());
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.spans.empty());
}

// #258 D16: a selection superseded during the delay is caught by check #1.
TEST_CASE("SearchSession extract a selection superseded during the delay builds nothing",
          "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);

    s.start_extraction(1, 0, 6, {}, 0);
    REQUIRE(d.queued() == 6);

    bool             fired = false;
    std::vector<int> built;
    SearchSession::ExtractionTestHooks h;
    h.at_delay = [&](int) {
        if (fired) return;
        fired = true;
        s.start_extraction(2, 0, 6, {}, 0);
    };
    h.before_build = [&built](int page) { built.push_back(page); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));
    SearchSessionTestAccess::set_extraction_delay(s, std::chrono::milliseconds(1));

    d.run(0);   // the generation-1 task for page 1

    CHECK(fired);
    CHECK(built.empty());
    const ExtractedBatch b = s.take_extracted();
    CHECK(b.generation == 2);
    CHECK(b.spans.empty());
}

// #258 D16 / spec §3.3: check #1 sits before scan_mtx, so a superseded task
// returns without waiting on it. Another thread holds scan_mtx for the whole
// run; DeferredDispatcher::run is called from one other thread only, and the
// test thread touches nothing of the dispatcher meanwhile.
TEST_CASE("SearchSession extract a superseded task does not wait on the scan lock",
          "[search][extract]") {
    Document doc = open_search_fixture();
    DeferredDispatcher d;
    SearchSession s(doc, d);

    s.start_extraction(1, 0, 6, {}, 0);
    REQUIRE(d.queued() == 6);

    std::vector<int> built;
    SearchSession::ExtractionTestHooks h;
    h.at_delay     = [&s](int) { s.cancel_extraction(); };
    h.before_build = [&built](int page) { built.push_back(page); };
    SearchSessionTestAccess::set_extraction_hooks(s, std::move(h));

    std::promise<void> held;
    std::promise<void> release;
    std::shared_future<void> release_f = release.get_future().share();
    bool released = false;
    auto do_release = [&] {
        if (!released) {
            released = true;
            release.set_value();
        }
    };
    // Declared before the guard so the guard (which releases) runs first on
    // scope exit, then the futures' destructors wait for finished threads.
    std::future<void> holder;
    std::future<void> runner;
    struct Releaser {
        std::function<void()> f;
        ~Releaser() { f(); }
    } releaser{do_release};

    holder = std::async(std::launch::async, [&] {
        std::lock_guard<std::mutex> lk(SearchSessionTestAccess::scan_mutex(s));
        held.set_value();
        release_f.wait_for(std::chrono::seconds(5));
    });
    REQUIRE(held.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    runner = std::async(std::launch::async, [&d] { d.run(0); });
    const bool returned =
        runner.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    do_release();   // before any FAIL: the run must be able to finish
    runner.get();
    holder.get();

    CHECK(returned);   // the task returned while scan_mtx was held
    CHECK(built.empty());
    CHECK(s.take_extracted().spans.empty());
}
