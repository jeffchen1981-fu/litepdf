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
#include "gate_test_kit.hpp"
#include "search_session_test_access.hpp"
#include "search_test_kit.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace litepdf::core;
using namespace litepdf::app;
using litepdf::core::detail::extraction_order;
using litepdf::core::detail::parse_extract_delay_ms;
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

    auto s = std::make_unique<SearchSession>(doc, pool);
    s->start_extraction(1, 0, 6, {}, 0);       // six queued behind G

    // Not destroyed_within: on a timeout the thread is joined here instead
    // of leaked. Opening G lets a spinning destructor's tasks drain.
    auto              destroyed = std::make_shared<std::promise<void>>();
    std::future<void> done      = destroyed->get_future();
    SearchSession*    raw       = s.release();
    std::thread t([raw, destroyed] {
        delete raw;
        destroyed->set_value();
    });
    const bool returned =
        done.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!returned) g.open();
    t.join();
    if (!returned) FAIL("~SearchSession waited on the extractor's queued tasks");
    SUCCEED("~SearchSession returned while G held the only worker");
}

// Ruling 2: after_build runs while the page's TextPage (and its escrow clone)
// is alive; the destructor must wait for that task before it drops the context.
TEST_CASE("SearchSession extract destructor waits for a build in flight",
          "[search][extract][threads]") {
    using litepdf::test_kit::Events;
    using litepdf::test_kit::Gate;
    using litepdf::test_kit::GateGuard;

    Gate   g;
    Events ev;
    Document doc = open_search_fixture();
    ThreadPoolDispatcher pool(1);
    std::unique_ptr<SearchSession> s = std::make_unique<SearchSession>(doc, pool);
    GateGuard guard(g);   // after `s`: opens the gate before a REQUIRE failure destroys it

    SearchSession::ExtractionTestHooks h;
    h.after_build = [&](int) {
        ev.record("B");
        g.wait();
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
    t.join();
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
