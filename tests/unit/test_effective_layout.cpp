#include <catch2/catch_test_macros.hpp>

#include "ui/detail/EffectiveLayout.hpp"

using namespace litepdf::ui;

namespace {

struct Expect {
    KickReason reason;
    bool refit;
    bool refresh_readout;
    bool restore_tab_position;
    bool relayout;
    bool restyle;
    bool reschedule;
};

bool matches(const Expect& e) {
    const StripKickActions a = strip_kick_actions(e.reason);
    return a.refit == e.refit && a.refresh_readout == e.refresh_readout &&
           a.restore_tab_position == e.restore_tab_position &&
           a.relayout == e.relayout && a.restyle == e.restyle &&
           a.reschedule == e.reschedule;
}

}  // namespace

// #167 spec 4.1's table, every input: with a view, in the order spread, continuous
// preference, two-page preference, format.
TEST_CASE("EffectiveLayout: the layout table", "[effective_layout]") {
    constexpr EffectiveLayout single{LayoutKind::PagedSingle, 1};
    constexpr EffectiveLayout spread{LayoutKind::PagedSpread, 1};
    constexpr EffectiveLayout one{LayoutKind::Strip, 1};
    constexpr EffectiveLayout two{LayoutKind::Strip, 2};
    struct Row { bool spread, pref, pref2, format_ok; EffectiveLayout want; };
    const Row rows[] = {
        {false, false, false, false, single},
        {false, false, false, true,  single},
        {false, false, true,  false, single},
        {false, false, true,  true,  single},
        {false, true,  false, false, single},
        {false, true,  false, true,  one},
        {false, true,  true,  false, single},
        {false, true,  true,  true,  one},
        {true,  false, false, false, spread},
        {true,  false, false, true,  spread},
        {true,  false, true,  false, spread},
        {true,  false, true,  true,  two},
        {true,  true,  false, false, spread},
        {true,  true,  false, true,  spread},
        {true,  true,  true,  false, spread},
        {true,  true,  true,  true,  two},
    };
    for (const Row& r : rows) {
        INFO("spread " << r.spread << " pref " << r.pref << " pref2 " << r.pref2
                       << " format " << r.format_ok);
        CHECK(effective_layout(true, r.spread, r.pref, r.pref2, r.format_ok) == r.want);
        CHECK(effective_layout(false, r.spread, r.pref, r.pref2, r.format_ok) == single);
    }
    CHECK(one != two);
    CHECK(single != spread);
}

TEST_CASE("EffectiveLayout: kick reasons map to the spec table",
          "[effective_layout]") {
    //                    reason                refit  readout restore relayout restyle resched
    CHECK(matches({KickReason::Layout,    true,  true,  false, true,  false, true}));
    CHECK(matches({KickReason::Zoom,      false, true,  false, true,  false, true}));
    CHECK(matches({KickReason::Navigate,  false, false, false, false, false, true}));
    CHECK(matches({KickReason::TabSwitch, true,  true,  true,  true,  false, true}));
    CHECK(matches({KickReason::Restore,   true,  true,  false, true,  false, true}));
    CHECK(matches({KickReason::Restyle,   false, false, false, false, true,  true}));
    CHECK(matches({KickReason::Spread,    true,  true,  false, true,  false, true}));
}

TEST_CASE("EffectiveLayout: a rotation refits, refreshes the readout and relays out",
          "[effective_layout][rotation]") {
    //                    reason                refit  readout restore relayout restyle resched
    CHECK(matches({KickReason::Rotate,    true,  true,  false, true,  false, true}));
}

TEST_CASE("EffectiveLayout: a same-index tab switch only reschedules",
          "[effective_layout]") {
    CHECK(tab_switch_reason(2, 2) == KickReason::Navigate);
    CHECK(tab_switch_reason(2, 1) == KickReason::TabSwitch);
    CHECK(tab_switch_reason(0, 3) == KickReason::TabSwitch);
}

TEST_CASE("l1_capacity_for: ten for a two-column strip, five otherwise", "[ui][strip]") {
    using litepdf::ui::EffectiveLayout;
    using litepdf::ui::LayoutKind;
    using litepdf::ui::l1_capacity_for;
    CHECK(l1_capacity_for(EffectiveLayout{LayoutKind::Strip, 2}) == 10);
    CHECK(l1_capacity_for(EffectiveLayout{LayoutKind::Strip, 1}) == 5);
    CHECK(l1_capacity_for(EffectiveLayout{LayoutKind::PagedSpread, 1}) == 5);
    CHECK(l1_capacity_for(EffectiveLayout{LayoutKind::PagedSingle, 1}) == 5);
}
