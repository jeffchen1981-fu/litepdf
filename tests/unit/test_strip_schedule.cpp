#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "ui/detail/StripLayout.hpp"
#include "ui/detail/StripSchedule.hpp"

using namespace litepdf::ui;

namespace {

constexpr std::size_t kMiB = std::size_t{1} << 20;
constexpr std::size_t kGiB = std::size_t{1} << 30;

using Flag = std::shared_ptr<std::atomic<bool>>;

struct Submitted {
    int page;
    int priority;
    bool with_text;
    Flag flag;
    std::uint64_t seq;
};

class FakeSubmitter : public StripRenderState::Submitter {
public:
    std::uint64_t submit(int page, int priority, bool with_text, Flag flag) override {
        const std::uint64_t seq = next_seq_++;
        submitted.push_back({page, priority, with_text, std::move(flag), seq});
        return seq;
    }
    void cancel_thumbnails() override { ++thumbnail_cancels; }
    void released(int page) override { released_pages.push_back(page); }

    std::vector<int> pages_at(int priority) const {
        std::vector<int> out;
        for (const Submitted& s : submitted)
            if (s.priority == priority) out.push_back(s.page);
        return out;
    }
    int released_count(int page) const {
        return static_cast<int>(
            std::count(released_pages.begin(), released_pages.end(), page));
    }

    std::vector<Submitted> submitted;
    int thumbnail_cancels = 0;
    std::vector<int> released_pages;

private:
    std::uint64_t next_seq_ = 1;
};

// V in ascending order as visible_by_area, no prefetch, a wide retain range,
// scale 1, no invert, L1 5 entries / 1 GiB, 1 MiB per page, previous V empty.
ScheduleInput input(StripRange v, StripRange p = {}, StripRange retain = {0, 1000}) {
    ScheduleInput in;
    in.visible = to_set(v);
    for (int i = v.first; i <= v.last; ++i) in.visible_by_area.push_back(i);
    in.prefetch = to_set(p);
    in.retain = to_set(retain);
    in.travel = inferred_travel(v, p);
    in.scale = 1.0f;
    in.invert = false;
    in.l1_capacity = 5;
    in.l1_budget = kGiB;
    in.bytes_of = [](int) { return kMiB; };
    in.previous_visible = StripPageSet{};
    return in;
}

bool has(const std::vector<int>& v, int page) {
    return std::find(v.begin(), v.end(), page) != v.end();
}

PageSlot ready(float scale, bool invert = false) {
    PageSlot s;
    s.kind = PageStateKind::Ready;
    s.scale = scale;
    s.invert = invert;
    return s;
}

PageSlot failed(int priority) {
    PageSlot s;
    s.kind = PageStateKind::Failed;
    s.priority = priority;
    return s;
}

PageSlot pending(std::uint64_t seq, int priority, Flag flag) {
    PageSlot s;
    s.kind = PageStateKind::Pending;
    s.seq = seq;
    s.priority = priority;
    s.scale = 1.0f;
    s.cancel_flag = std::move(flag);
    return s;
}

Flag fresh_flag() { return std::make_shared<std::atomic<bool>>(false); }

// Task 1's three-page layout: pages at [8,208), [216,316), [324,624).
StripLayout three_pages() {
    return StripLayout({{100, 200}, {50, 100}, {100, 300}}, 1.0);
}

}  // namespace

TEST_CASE("StripSchedule: visible pages get P0 largest area first and the first carries text",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    ScheduleInput in = input({2, 4});
    in.visible_by_area = {3, 2, 4};

    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(plan.submit_p0 == std::vector<int>{3, 2, 4});
    CHECK(plan.text_on_p0 == std::vector<int>{3});
    REQUIRE(out.submitted.size() == 3);
    CHECK(out.pages_at(0) == std::vector<int>{3, 2, 4});
    CHECK(out.submitted[0].with_text);
    CHECK_FALSE(out.submitted[1].with_text);
    CHECK_FALSE(out.submitted[2].with_text);
    for (int p : {2, 3, 4}) {
        REQUIRE(s.slot(p) != nullptr);
        CHECK(s.slot(p)->kind == PageStateKind::Pending);
        CHECK(s.slot(p)->priority == 0);
    }
}

TEST_CASE("StripSchedule: prefetch only while L1 has room", "[ui][strip]") {
    {
        StripRenderState s;
        FakeSubmitter out;
        // |V| = 4 of 5 entries: room for exactly one prefetch.
        const SchedulePlan plan = s.run_pass(input({0, 3}, {4, 5}), out);
        CHECK(plan.submit_p1 == std::vector<int>{4});
        CHECK(out.pages_at(1) == std::vector<int>{4});
        CHECK(s.slot(5) == nullptr);
    }
    {
        StripRenderState s;
        FakeSubmitter out;
        ScheduleInput in = input({0, 3}, {4, 5});
        in.bytes_of = [](int) { return 300 * kMiB; };  // V alone is 1200 MiB > 1 GiB
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK(plan.submit_p1.empty());
        CHECK(out.pages_at(1).empty());
        CHECK(out.pages_at(0).size() == 4);
    }
}

TEST_CASE("StripSchedule: pages leaving V and P are cancelled and their flags set",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.run_pass(input({0, 1}, {}, {0, 10}), out);
    REQUIRE(out.submitted.size() == 2);
    const Flag f0 = out.submitted[0].flag;
    const Flag f1 = out.submitted[1].flag;
    CHECK_FALSE(f0->load());
    CHECK_FALSE(f1->load());

    ScheduleInput in = input({5, 6}, {}, {0, 10});
    in.previous_visible = to_set({0, 1});
    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(f0->load());
    CHECK(f1->load());
    CHECK(has(plan.cancel, 0));
    CHECK(has(plan.cancel, 1));
    REQUIRE(s.slot(0) != nullptr);
    REQUIRE(s.slot(1) != nullptr);
    CHECK(s.slot(0)->kind == PageStateKind::None);
    CHECK(s.slot(1)->kind == PageStateKind::None);
    CHECK(out.released_pages.empty());
}

TEST_CASE("StripSchedule: a pending page whose flag was set outside is swept and requested again",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.run_pass(input({0, 0}), out);
    REQUIRE(out.submitted.size() == 1);
    const std::uint64_t first_seq = out.submitted[0].seq;
    out.submitted[0].flag->store(true);  // an outside cancel, no completion

    ScheduleInput in = input({0, 0});
    in.previous_visible = to_set({0, 0});
    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(plan.sweep == std::vector<int>{0});
    CHECK(plan.submit_p0 == std::vector<int>{0});
    REQUIRE(out.submitted.size() == 2);
    CHECK(out.submitted[1].page == 0);
    CHECK(out.submitted[1].priority == 0);
    REQUIRE(s.slot(0) != nullptr);
    CHECK(s.slot(0)->kind == PageStateKind::Pending);
    CHECK(s.slot(0)->seq == out.submitted[1].seq);
    CHECK(s.slot(0)->seq != first_seq);
    CHECK_FALSE(s.slot(0)->cancel_flag->load());
}

TEST_CASE("StripSchedule: a P1 page entering V is promoted", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.run_pass(input({0, 0}, {1, 1}), out);
    REQUIRE(out.pages_at(1) == std::vector<int>{1});
    const Flag p1_flag = out.submitted[1].flag;
    REQUIRE(s.slot(1) != nullptr);
    CHECK(s.slot(1)->priority == 1);

    ScheduleInput in = input({1, 1});
    in.previous_visible = to_set({0, 0});
    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(p1_flag->load());
    CHECK(has(plan.cancel, 1));
    CHECK(plan.submit_p0 == std::vector<int>{1});
    CHECK(out.submitted.back().page == 1);
    CHECK(out.submitted.back().priority == 0);
    CHECK(s.slot(1)->kind == PageStateKind::Pending);
    CHECK(s.slot(1)->priority == 0);
    CHECK(s.slot(1)->seq == out.submitted.back().seq);
}

TEST_CASE("StripSchedule: a page that failed at P1 gets one P0 when it enters V, one that failed at P0 does not",
          "[ui][strip]") {
    {
        StripRenderState s;
        FakeSubmitter out;
        s.slots()[2] = failed(1);
        const SchedulePlan plan = s.run_pass(input({2, 2}), out);
        CHECK(has(plan.fail_reset, 2));
        CHECK(plan.submit_p0 == std::vector<int>{2});
        CHECK(s.slot(2)->kind == PageStateKind::Pending);
        CHECK(s.slot(2)->priority == 0);
    }
    {
        StripRenderState s;
        FakeSubmitter out;
        s.slots()[3] = failed(0);
        const SchedulePlan in_v = s.run_pass(input({3, 3}), out);
        CHECK(in_v.submit_p0.empty());
        CHECK(in_v.fail_reset.empty());
        CHECK(out.submitted.empty());
        CHECK(s.slot(3)->kind == PageStateKind::Failed);

        ScheduleInput in = input({5, 5}, {}, {0, 10});
        in.previous_visible = to_set({3, 3});
        const SchedulePlan left = s.run_pass(in, out);
        CHECK(has(left.fail_reset, 3));
        REQUIRE(s.slot(3) != nullptr);
        CHECK(s.slot(3)->kind == PageStateKind::None);
    }
}

TEST_CASE("StripSchedule: two quick scale changes keep the stale bitmap", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[0] = ready(1.0f);

    s.change_render_params();
    CHECK(s.slot(0)->kind == PageStateKind::Ready);
    CHECK(is_stale(*s.slot(0), 2.0f, false));

    ScheduleInput in = input({0, 0});
    in.scale = 2.0f;
    s.run_pass(in, out);
    REQUIRE(s.slot(0) != nullptr);
    CHECK(s.slot(0)->kind == PageStateKind::Pending);
    CHECK(s.slot(0)->has_stale_bitmap);
    CHECK(s.slot(0)->stale_scale == 1.0f);
    CHECK(s.slot(0)->scale == 2.0f);
    const Flag first = s.slot(0)->cancel_flag;

    s.change_render_params();
    CHECK(first->load());
    CHECK(s.slot(0)->kind == PageStateKind::Ready);
    CHECK(s.slot(0)->scale == 1.0f);
    CHECK(is_stale(*s.slot(0), 3.0f, false));

    in.scale = 3.0f;
    in.previous_visible = to_set({0, 0});
    s.run_pass(in, out);
    CHECK(s.slot(0)->kind == PageStateKind::Pending);
    CHECK(s.slot(0)->has_stale_bitmap);
    CHECK(s.slot(0)->stale_scale == 1.0f);
    CHECK(s.slot(0)->scale == 3.0f);
}

TEST_CASE("StripSchedule: thumbnails are cancelled only when V changes", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    const SchedulePlan first = s.run_pass(input({0, 1}), out);
    CHECK(first.visible_changed);

    ScheduleInput same = input({0, 1});
    same.previous_visible = to_set({0, 1});
    const SchedulePlan second = s.run_pass(same, out);
    CHECK_FALSE(second.visible_changed);
    CHECK(out.thumbnail_cancels == 1);

    ScheduleInput moved = input({1, 2});
    moved.previous_visible = to_set({0, 1});
    const SchedulePlan third = s.run_pass(moved, out);
    CHECK(third.visible_changed);
    CHECK(out.thumbnail_cancels == 2);
}

TEST_CASE("StripSchedule: pages outside retain are released", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[2] = ready(1.0f);

    const SchedulePlan plan = s.run_pass(input({10, 10}, {}, {9, 11}), out);

    CHECK(plan.release == std::vector<int>{2});
    CHECK(out.released_count(2) == 1);
    CHECK(s.slot(2) == nullptr);
}

TEST_CASE("StripSchedule: drop_bitmaps keeps pending pages pending", "[ui][strip]") {
    StripRenderState s;
    s.slots()[0] = ready(1.0f);
    PageSlot p = pending(4, 0, fresh_flag());
    p.has_stale_bitmap = true;
    p.stale_scale = 1.0f;
    s.slots()[1] = p;

    s.drop_bitmaps();

    CHECK(s.slot(0)->kind == PageStateKind::None);
    CHECK(s.slot(1)->kind == PageStateKind::Pending);
    CHECK(s.slot(1)->seq == 4);
    CHECK_FALSE(s.slot(1)->has_stale_bitmap);
    CHECK_FALSE(s.slot(1)->cancel_flag->load());
}

TEST_CASE("StripSchedule: a text request goes out only for a page still in L1",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    const Flag own = fresh_flag();
    s.slots()[4] = pending(7, 0, own);

    auto slot4_unchanged = [&] {
        REQUIRE(s.slot(4) != nullptr);
        CHECK(s.slot(4)->kind == PageStateKind::Pending);
        CHECK(s.slot(4)->seq == 7);
        CHECK(s.slot(4)->priority == 0);
        CHECK(s.slot(4)->cancel_flag == own);
        CHECK_FALSE(own->load());
    };

    CHECK(s.request_text(4, false, false, true, out));
    REQUIRE(out.submitted.size() == 1);
    CHECK(out.submitted[0].page == 4);
    CHECK(out.submitted[0].priority == 1);
    CHECK(out.submitted[0].with_text);
    slot4_unchanged();

    CHECK(s.request_text(5, false, false, true, out));
    REQUIRE(out.submitted.size() == 2);
    CHECK(out.submitted[0].flag->load());  // page 4's text-only request
    CHECK(out.submitted[1].page == 5);
    CHECK(out.submitted[1].priority == 1);
    CHECK(out.submitted[1].with_text);
    CHECK(s.slot(5) == nullptr);
    slot4_unchanged();

    CHECK_FALSE(s.request_text(6, false, false, false, out));  // not in L1
    CHECK_FALSE(s.request_text(6, true, false, true, out));    // text in the slot
    CHECK_FALSE(s.request_text(6, false, true, true, out));    // text pending
    CHECK(out.submitted.size() == 2);
    CHECK_FALSE(out.submitted[1].flag->load());
    slot4_unchanged();
}

TEST_CASE("StripSchedule: both pages of the row carry text", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    ScheduleInput in = input({1, 4});
    in.visible_by_area = {2, 1, 3, 4};
    in.text_row = {1, 2};

    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(plan.text_on_p0 == std::vector<int>{2, 1});
    REQUIRE(out.submitted.size() == 4);
    for (const Submitted& x : out.submitted)
        CHECK(x.with_text == (x.page == 1 || x.page == 2));
}

TEST_CASE("StripSchedule: a row page that needs no render carries no text", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[1] = ready(1.0f);
    ScheduleInput in = input({1, 4});
    in.visible_by_area = {2, 1, 3, 4};
    in.text_row = {1, 2};

    const SchedulePlan plan = s.run_pass(in, out);

    CHECK(plan.text_on_p0 == std::vector<int>{2});
    REQUIRE(out.submitted.size() == 3);
    for (const Submitted& x : out.submitted) CHECK(x.with_text == (x.page == 2));
}

TEST_CASE("StripSchedule: text requests of one row do not cancel each other", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;

    CHECK(s.request_text(1, false, false, true, out, {1, 2}));
    CHECK(s.request_text(2, false, false, true, out, {1, 2}));
    REQUIRE(out.submitted.size() == 2);
    CHECK_FALSE(out.submitted[0].flag->load());
    CHECK_FALSE(out.submitted[1].flag->load());

    CHECK(s.request_text(2, false, false, true, out, {1, 2}));
    REQUIRE(out.submitted.size() == 3);
    CHECK_FALSE(out.submitted[0].flag->load());
    CHECK(out.submitted[1].flag->load());
    CHECK_FALSE(out.submitted[2].flag->load());

    CHECK(s.request_text(3, false, false, true, out, {3, 4}));
    REQUIRE(out.submitted.size() == 4);
    CHECK(out.submitted[0].flag->load());
    CHECK(out.submitted[2].flag->load());
    CHECK_FALSE(out.submitted[3].flag->load());
    CHECK_FALSE(s.has_text_request(1));
    CHECK_FALSE(s.has_text_request(2));
    CHECK(s.has_text_request(3));

    s.clear(out);
    CHECK(out.submitted[3].flag->load());
    CHECK_FALSE(s.has_text_request(3));
}

TEST_CASE("StripSchedule: a cold row still cancels the last row's text requests", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;

    CHECK(s.request_text(1, false, false, true, out, {1, 2}));
    CHECK(s.request_text(2, false, false, true, out, {1, 2}));
    REQUIRE(s.has_text_request(1));
    REQUIRE(s.has_text_request(2));

    CHECK_FALSE(s.request_text(3, false, false, false, out, {3, 4}));  // not in L1
    REQUIRE(out.submitted.size() == 2);
    CHECK(out.submitted[0].flag->load());
    CHECK(out.submitted[1].flag->load());
    CHECK_FALSE(s.has_text_request(1));
    CHECK_FALSE(s.has_text_request(2));

    // The page's own request may be the one that makes it pending: it stays.
    CHECK(s.request_text(3, false, false, true, out, {3, 4}));
    REQUIRE(out.submitted.size() == 3);
    CHECK_FALSE(s.request_text(3, false, true, true, out, {3, 4}));
    CHECK_FALSE(out.submitted[2].flag->load());
    CHECK(s.has_text_request(3));

    // One column: a call that submits nothing touches nothing.
    CHECK_FALSE(s.request_text(3, false, false, false, out));
    CHECK_FALSE(s.request_text(5, false, false, false, out));
    CHECK_FALSE(out.submitted[2].flag->load());
    CHECK(s.has_text_request(3));
    CHECK(out.submitted.size() == 3);
}

TEST_CASE("StripSchedule: prefetch range follows the travel direction", "[ui][strip]") {
    const StripLayout l = three_pages();

    const StripRange down_from_top = prefetch_range(l, 100, 100, StripTravel::Down);
    CHECK(down_from_top.first == 1);
    CHECK(down_from_top.last == 1);

    const StripRange up_from_bottom = prefetch_range(l, 400, 100, StripTravel::Up);
    CHECK(up_from_bottom.first == 1);
    CHECK(up_from_bottom.last == 1);

    CHECK(prefetch_range(l, 400, 100, StripTravel::Down).empty());
    CHECK(prefetch_range(l, 0, 100, StripTravel::Up).empty());
}

TEST_CASE("StripSchedule: a page that failed at P0 is requested again after a scale change",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[3] = failed(0);

    s.change_render_params();
    CHECK(s.slot(3)->kind == PageStateKind::None);

    ScheduleInput in = input({3, 3});
    in.scale = 2.0f;
    const SchedulePlan plan = s.run_pass(in, out);
    CHECK(plan.submit_p0 == std::vector<int>{3});
    CHECK(s.slot(3)->kind == PageStateKind::Pending);
    CHECK(s.slot(3)->scale == 2.0f);
}

TEST_CASE("StripSchedule: a pending page outside retain is cancelled once and released",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    const Flag f = fresh_flag();
    s.slots()[2] = pending(1, 0, f);

    const SchedulePlan plan = s.run_pass(input({10, 10}, {}, {9, 11}), out);

    CHECK(has(plan.release, 2));
    CHECK_FALSE(has(plan.cancel, 2));
    CHECK(f->load());
    CHECK(out.released_count(2) == 1);
    CHECK(s.slot(2) == nullptr);
}

TEST_CASE("StripSchedule: an identical second pass adds no prefetch", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    // |V| = 4 of 5 entries: page 4 takes the last one.
    const SchedulePlan first = s.run_pass(input({0, 3}, {4, 5}), out);
    CHECK(first.submit_p1 == std::vector<int>{4});

    ScheduleInput again = input({0, 3}, {4, 5});
    again.previous_visible = to_set({0, 3});
    const SchedulePlan second = s.run_pass(again, out);
    CHECK(second.submit_p1.empty());
    CHECK(second.submit_p0.empty());
    CHECK(out.pages_at(1) == std::vector<int>{4});
    CHECK(s.slot(5) == nullptr);
    // The prefetch in flight is left alone, not cancelled and sent again.
    CHECK_FALSE(has(second.cancel, 4));
    REQUIRE(s.slot(4) != nullptr);
    CHECK(s.slot(4)->kind == PageStateKind::Pending);
    CHECK_FALSE(s.slot(4)->cancel_flag->load());
}

TEST_CASE("StripSchedule: a resident prefetch page counts against L1 wherever it sits in P",
          "[ui][strip]") {
    // |V| = 4 of 5 entries, and page 6 (the far end of P) already holds the last.
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[6] = ready(1.0f);
    const SchedulePlan plan = s.run_pass(input({0, 3}, {4, 6}), out);
    CHECK(plan.submit_p1.empty());
    CHECK(out.pages_at(1).empty());
}

TEST_CASE("StripSchedule: travelling up, the nearest prefetch page goes first",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    ScheduleInput in = input({5, 5}, {3, 4});
    in.l1_capacity = 2;  // room for one beside V
    const SchedulePlan plan = s.run_pass(in, out);
    CHECK(plan.submit_p1 == std::vector<int>{4});
}

TEST_CASE("StripSchedule: prefetch stops at the first page that does not fit",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    ScheduleInput in = input({0, 3}, {4, 5});
    in.l1_capacity = 10;
    in.bytes_of = [](int page) { return page == 4 ? 2 * kGiB : kMiB; };
    const SchedulePlan plan = s.run_pass(in, out);
    CHECK(plan.submit_p1.empty());
}

TEST_CASE("StripSchedule: a failed prefetch page holds no L1 room", "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[4] = failed(1);
    // |V| = 4 of 5 entries: page 4 has nothing resident, so page 5 gets the last.
    const SchedulePlan plan = s.run_pass(input({0, 3}, {4, 5}), out);
    CHECK(plan.submit_p1 == std::vector<int>{5});
    CHECK(s.slot(4)->kind == PageStateKind::Failed);
}

TEST_CASE("StripSchedule: a page that failed at P0 and left V into P is prefetched in the same pass",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[4] = failed(0);
    ScheduleInput in = input({5, 5}, {4, 4}, {0, 10});
    in.previous_visible = to_set({4, 4});
    const SchedulePlan plan = s.run_pass(in, out);
    CHECK(has(plan.fail_reset, 4));
    CHECK(plan.submit_p1 == std::vector<int>{4});
    REQUIRE(s.slot(4) != nullptr);
    CHECK(s.slot(4)->kind == PageStateKind::Pending);
    CHECK(s.slot(4)->priority == 1);
}

TEST_CASE("StripSchedule: no text rides on P0 when the current page needs no render",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[3] = ready(1.0f);
    ScheduleInput in = input({2, 4});
    in.visible_by_area = {3, 2, 4};
    const SchedulePlan plan = s.run_pass(in, out);
    CHECK(plan.submit_p0 == std::vector<int>{2, 4});
    CHECK(plan.text_on_p0.empty());
    for (const Submitted& x : out.submitted) CHECK_FALSE(x.with_text);
}

TEST_CASE("StripSchedule: a failed prefetch is not retried while it stays in P",
          "[ui][strip]") {
    StripRenderState s;
    FakeSubmitter out;
    s.slots()[1] = failed(1);
    auto submits_of_1 = [&] {
        return std::count_if(out.submitted.begin(), out.submitted.end(),
                             [](const Submitted& x) { return x.page == 1; });
    };

    const SchedulePlan first = s.run_pass(input({0, 0}, {1, 1}), out);
    CHECK_FALSE(has(first.fail_reset, 1));
    CHECK(s.slot(1)->kind == PageStateKind::Failed);

    ScheduleInput again = input({0, 0}, {1, 1});
    again.previous_visible = to_set({0, 0});
    const SchedulePlan second = s.run_pass(again, out);
    CHECK_FALSE(has(second.fail_reset, 1));
    CHECK(s.slot(1)->kind == PageStateKind::Failed);
    CHECK(submits_of_1() == 0);

    ScheduleInput entered = input({1, 1});
    entered.previous_visible = to_set({0, 0});
    const SchedulePlan third = s.run_pass(entered, out);
    CHECK(has(third.fail_reset, 1));
    CHECK(third.submit_p0 == std::vector<int>{1});
    CHECK(submits_of_1() == 1);
    CHECK(out.submitted.back().page == 1);
    CHECK(out.submitted.back().priority == 0);
}

// #167 PR 1: page sets and explicit travel (spec §4.5 Types).

TEST_CASE("StripSchedule: to_set lists a range's pages", "[ui][strip]") {
    CHECK(to_set({2, 4}).pages == std::vector<int>{2, 3, 4});
    CHECK(to_set({}).empty());
    const StripPageSet one = to_set({3, 3});
    CHECK(one.size() == 1);
    CHECK(one.contains(3));
    CHECK_FALSE(one.contains(4));
}

TEST_CASE("StripSchedule: inferred travel is the #55 rule", "[ui][strip]") {
    CHECK(inferred_travel({5, 5}, {3, 4}) == StripTravel::Up);
    CHECK(inferred_travel({0, 3}, {4, 5}) == StripTravel::Down);
    CHECK(inferred_travel({}, {3, 4}) == StripTravel::Down);   // V empty
    // An empty P is {0, -1} and -1 < 5: today's expression, kept as is. The
    // pass never reads travel when P is empty.
    CHECK(inferred_travel({5, 5}, {}) == StripTravel::Up);
}

TEST_CASE("StripSchedule: a gap filled in V counts as a change", "[ui][strip]") {
    {
        StripRenderState s;
        FakeSubmitter out;
        ScheduleInput in = input({2, 4});
        in.previous_visible = StripPageSet{{2, 4}};
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK(plan.visible_changed);
        CHECK(out.thumbnail_cancels == 1);
    }
    {
        StripRenderState s;
        FakeSubmitter out;
        ScheduleInput in = input({2, 4});
        in.previous_visible = StripPageSet{{2, 3, 4}};
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK_FALSE(plan.visible_changed);
        CHECK(out.thumbnail_cancels == 0);
    }
}

TEST_CASE("StripSchedule: prefetch walks a split set in travel order", "[ui][strip]") {
    struct Case {
        StripRange v;
        std::vector<int> p;
        StripTravel travel;
        std::vector<int> want;
    };
    // The second and fourth cases disagree with the old inference
    // p.last < v.first, so a pass that ignores in.travel fails one of them.
    const Case cases[] = {
        {{4, 4}, {1, 3}, StripTravel::Up, {3, 1}},
        {{4, 4}, {1, 3}, StripTravel::Down, {1, 3}},
        {{0, 0}, {2, 5}, StripTravel::Down, {2, 5}},
        {{0, 0}, {2, 5}, StripTravel::Up, {5, 2}},
    };
    for (const Case& c : cases) {
        StripRenderState s;
        FakeSubmitter out;
        ScheduleInput in = input(c.v);
        in.prefetch = StripPageSet{c.p};
        in.travel = c.travel;
        in.l1_capacity = 3;
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK(plan.submit_p1 == c.want);
    }
}

// #167 PR 2: a two-column V can skip the page between its columns (spec 4.5).
TEST_CASE("StripSchedule: a split V does not count the page between", "[ui][strip]") {
    // Page 3 Pending at P1 after a first pass with V {2}, P {3}.
    auto primed = [](StripRenderState& s, FakeSubmitter& out) {
        s.run_pass(input({2, 2}, {3, 3}), out);
        REQUIRE(out.pages_at(1) == std::vector<int>{3});
    };
    auto split = [](ScheduleInput in) {
        in.visible = StripPageSet{{2, 4}};
        in.visible_by_area = {2, 4};
        return in;
    };
    SECTION("inside retain, outside V and P: cancelled, not released") {
        StripRenderState s;
        FakeSubmitter out;
        primed(s, out);
        const SchedulePlan plan = s.run_pass(split(input({2, 4})), out);
        CHECK(has(plan.cancel, 3));
        CHECK_FALSE(has(plan.release, 3));
        CHECK_FALSE(has(plan.submit_p0, 3));
    }
    SECTION("outside retain: released") {
        StripRenderState s;
        FakeSubmitter out;
        primed(s, out);
        ScheduleInput in = split(input({2, 4}));
        in.retain = StripPageSet{{2, 4}};
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK(has(plan.release, 3));
    }
    SECTION("inside P: neither") {
        StripRenderState s;
        FakeSubmitter out;
        primed(s, out);
        ScheduleInput in = split(input({2, 4}));
        in.prefetch = StripPageSet{{3}};
        const SchedulePlan plan = s.run_pass(in, out);
        CHECK_FALSE(has(plan.cancel, 3));
        CHECK_FALSE(has(plan.release, 3));
    }
    SECTION("the entry count is over the set") {
        ScheduleInput in = split(input({2, 4}, {5, 5}));
        in.l1_capacity = 3;
        CHECK(plan_strip_pass({}, in).submit_p1 == std::vector<int>{5});
    }
    SECTION("the byte count is over the set") {
        ScheduleInput in = split(input({2, 4}, {5, 5}));
        in.l1_capacity = 10;
        in.l1_budget = 3 * kMiB;
        CHECK(plan_strip_pass({}, in).submit_p1 == std::vector<int>{5});
    }
}

// #167 spec 4.5's table: cap 10, budget 1 GiB, page bytes scaled by zoom.
TEST_CASE("StripSchedule: the two-column L1 table at cap 10", "[ui][strip]") {
    struct Row {
        std::size_t mib;
        std::size_t one_row;   // V {1, 2}, P {3, 4}
        std::size_t two_rows;  // V {1, 2, 3, 4}, P {5, 6}
    };
    const Row rows[] = {{489, 0, 0}, {275, 1, 0}, {191, 2, 1}, {122, 2, 2}};
    for (const Row& r : rows) {
        const std::size_t bytes = r.mib * kMiB;
        ScheduleInput a = input({1, 2}, {3, 4});
        a.l1_capacity = 10;
        a.bytes_of = [bytes](int) { return bytes; };
        CHECK(plan_strip_pass({}, a).submit_p1.size() == r.one_row);
        ScheduleInput b = input({1, 4}, {5, 6});
        b.l1_capacity = 10;
        b.bytes_of = [bytes](int) { return bytes; };
        CHECK(plan_strip_pass({}, b).submit_p1.size() == r.two_rows);
    }
}
