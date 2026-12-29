// #167 PR 1: StripLayout built on rows (spec §4.2, §5.1).
//
// The first case is a regression oracle: inline copies of the #55 one-column
// formulas, compared with `==` against the row-based class, so one column stays
// bit-identical (spec §5.1 "Probe for bit-identity").

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "core/Document.hpp"
#include "ui/detail/StripLayout.hpp"

using Catch::Approx;
using litepdf::core::Document;
using litepdf::ui::kStripGapDip;
using litepdf::ui::StripLayout;
using litepdf::ui::StripPageSize;
using litepdf::ui::StripPos;
using litepdf::ui::StripRange;

namespace {

// Today's #55 formulas, kept verbatim as the oracle (spec §5.1).
struct OldLayout {
    std::vector<StripPageSize> sizes;
    double zoom = 1.0;
    std::vector<double> tops;
    double total = 0.0;

    OldLayout(std::vector<StripPageSize> s, double z) : sizes(std::move(s)), zoom(z) {
        double y = kStripGapDip;
        for (const StripPageSize& p : sizes) {
            tops.push_back(y);
            y += p.h_pt * zoom + kStripGapDip;
        }
        total = sizes.empty() ? 0.0 : y;
    }

    double height(int i) const { return sizes[static_cast<std::size_t>(i)].h_pt * zoom; }
    double top(int i) const { return tops[static_cast<std::size_t>(i)]; }
    double bottom(int i) const { return top(i) + height(i); }

    StripRange visible(double y0, double y1) const {
        if (sizes.empty() || !(y0 < y1)) return {};
        const int after =
            static_cast<int>(std::upper_bound(tops.begin(), tops.end(), y0) - tops.begin());
        int first = after;
        if (after > 0 && bottom(after - 1) > y0) first = after - 1;
        const int last =
            static_cast<int>(std::lower_bound(tops.begin(), tops.end(), y1) - tops.begin()) - 1;
        if (first > last) return {};
        return {first, last};
    }

    StripPos position_at(double y) const {
        StripPos pos;
        pos.kind = StripPos::Kind::InGapAfter;
        pos.page = -1;
        if (sizes.empty()) return pos;
        if (!(y > 0.0)) y = 0.0;
        if (!(y < total)) y = std::nextafter(total, 0.0);
        const int after =
            static_cast<int>(std::upper_bound(tops.begin(), tops.end(), y) - tops.begin());
        if (after == 0) {
            pos.fraction = y / kStripGapDip;
            return pos;
        }
        const int p = after - 1;
        const double t = tops[static_cast<std::size_t>(p)];
        const double h = height(p);
        if (y < t + h) {
            pos.kind = StripPos::Kind::InPage;
            pos.page = p;
            pos.fraction = (y - t) / h;
        } else {
            pos.page = p;
            pos.fraction = (y - (t + h)) / kStripGapDip;
        }
        return pos;
    }

    double y_of(const StripPos& p) const {
        if (p.kind == StripPos::Kind::InPage) return top(p.page) + p.fraction * height(p.page);
        if (p.page < 0) return p.fraction * kStripGapDip;
        return bottom(p.page) + p.fraction * kStripGapDip;
    }
};

std::vector<StripPageSize> fixture_sizes(const char* path) {
    Document doc;
    REQUIRE_FALSE(doc.open(path).has_value());
    std::vector<StripPageSize> out;
    for (std::size_t i = 0; i < doc.page_count(); ++i) {
        const auto s = doc.page_size(i);
        out.push_back({static_cast<double>(s.width_pt), static_cast<double>(s.height_pt)});
    }
    return out;
}

void check_identical(const std::vector<StripPageSize>& sizes, double zoom) {
    INFO("pages " << sizes.size() << ", zoom " << zoom);
    const OldLayout old(sizes, zoom);
    const StripLayout l(sizes, zoom);

    REQUIRE(l.page_count() == static_cast<int>(sizes.size()));
    CHECK(l.total_height() == old.total);
    // std::mismatch, never CHECK(vec == vec) on 10,000 entries (#242).
    std::vector<double> tops;
    tops.reserve(sizes.size());
    for (int i = 0; i < l.page_count(); ++i) tops.push_back(l.top(i));
    const auto diff = std::mismatch(tops.begin(), tops.end(), old.tops.begin());
    CHECK(diff.first - tops.begin() == static_cast<std::ptrdiff_t>(sizes.size()));

    std::vector<double> ys{-1.0, 0.0, old.total, old.total + 100.0};
    for (int k = 0; k < 50; ++k) ys.push_back(old.total * k / 50.0);
    for (double y : ys) {
        INFO("y " << y);
        const StripPos a = l.position_at(y);
        const StripPos b = old.position_at(y);
        CHECK(a.kind == b.kind);
        CHECK(a.page == b.page);
        CHECK(a.fraction == b.fraction);
        CHECK(l.y_of(a) == old.y_of(b));
        for (double h : {1.0, 300.0, 2000.0}) {
            const StripRange va = l.visible(y, y + h);
            const StripRange vb = old.visible(y, y + h);
            CHECK(va.first == vb.first);
            CHECK(va.last == vb.last);
        }
    }
}

}  // namespace

TEST_CASE("StripLayout rows: one column is bit-identical to the #55 formula", "[ui][strip]") {
    const std::vector<StripPageSize> rounding{{100, 800.1}, {100, 120.2}};
    const std::vector<StripPageSize> strip1000 = fixture_sizes("tests/fixtures/strip-1000.pdf");
    std::vector<StripPageSize> tiled;
    for (int k = 0; k < 10; ++k) tiled.insert(tiled.end(), strip1000.begin(), strip1000.end());
    REQUIRE(tiled.size() == 10000);
    const std::vector<StripPageSize> unequal = fixture_sizes("tests/fixtures/spread-unequal.pdf");

    for (double zoom : {0.25, 1.0 / 3.0, 1.0, 1.37, 2.0, 8.0}) {
        check_identical(rounding, zoom);
        check_identical(strip1000, zoom);
        check_identical(tiled, zoom);
        check_identical(unequal, zoom);
        check_identical({}, zoom);
    }
}

namespace {

// Six pages, all 100 pt wide, two columns at zoom 1 -> rows [0] [1,2] [3,4] [5]:
// tops 8, 216, 1024, 1532; total 1640.
StripLayout six_pages_two_columns() {
    return StripLayout({{100, 200}, {100, 800}, {100, 400}, {100, 300}, {100, 500}, {100, 100}},
                       1.0, 2);
}

}  // namespace

TEST_CASE("StripLayout rows: two columns pair the pages like the spread", "[ui][strip]") {
    const StripLayout l = six_pages_two_columns();
    CHECK(l.columns() == 2);
    CHECK(l.row_count() == 4);
    CHECK(l.row_pages(0).first == 0);
    CHECK(l.row_pages(0).last == 0);
    CHECK(l.row_pages(1).first == 1);
    CHECK(l.row_pages(1).last == 2);
    CHECK(l.row_pages(3).first == 5);
    CHECK(l.row_pages(3).last == 5);
    CHECK(l.row_of(0) == 0);
    CHECK(l.row_of(1) == 1);
    CHECK(l.row_of(2) == 1);
    CHECK(l.row_of(3) == 2);
    CHECK(l.row_of(5) == 3);
    CHECK(StripLayout({{100, 200}}, 1.0).columns() == 1);
}

TEST_CASE("StripLayout rows: two-column tops and total", "[ui][strip]") {
    const StripLayout l = six_pages_two_columns();
    CHECK(l.top(0) == 8.0);
    CHECK(l.top(1) == 216.0);
    CHECK(l.top(2) == 216.0);
    CHECK(l.top(3) == 1024.0);
    CHECK(l.top(4) == 1024.0);
    CHECK(l.top(5) == 1532.0);
    CHECK(l.total_height() == 1640.0);
    CHECK(l.height(2) == 400.0);
    CHECK(l.row_height(1) == 800.0);
    CHECK(l.row_height(2) == 500.0);
    CHECK(l.anchor(2) == 208.0);
}

TEST_CASE("StripLayout rows: visible keeps the tall page beside a short one", "[ui][strip]") {
    const StripLayout l = six_pages_two_columns();
    // Below page 2's bottom (616) but inside page 1.
    const StripRange a = l.visible(700, 800);
    CHECK(a.first == 1);
    CHECK(a.last == 2);
    CHECK(l.visible(1016, 1024).empty());   // the gap between rows 1 and 2
    const StripRange b = l.visible(1000, 1100);
    CHECK(b.first == 1);
    CHECK(b.last == 4);
}

TEST_CASE("StripLayout rows: positions inside a short page's empty space", "[ui][strip]") {
    const StripLayout l = six_pages_two_columns();

    const StripPos a = l.position_at(700);
    CHECK(a.kind == StripPos::Kind::InPage);
    CHECK(a.page == 1);
    CHECK(a.fraction == (700.0 - 216.0) / 800.0);
    CHECK(l.y_of(a) == Approx(700.0));

    const StripPos b = l.position_at(1100);     // the right page is the tallest
    CHECK(b.kind == StripPos::Kind::InPage);
    CHECK(b.page == 4);
    CHECK(b.fraction == 76.0 / 500.0);
    CHECK(l.y_of(b) == Approx(1100.0));

    const StripPos c = l.position_at(1020);
    CHECK(c.kind == StripPos::Kind::InGapAfter);
    CHECK(c.page == 2);
    CHECK(c.fraction == 0.5);
    CHECK(l.y_of(c) == Approx(1020.0));

    // A position naming a short page measures by its row's height.
    CHECK(l.y_of({StripPos::Kind::InPage, 2, 0.5}) == 616.0);
    CHECK(l.y_of({StripPos::Kind::InPage, 3, 0.5}) == 1274.0);
}

TEST_CASE("StripLayout rows: equal heights name the left page", "[ui][strip]") {
    const StripLayout l({{100, 100}, {100, 300}, {100, 300}}, 1.0, 2);
    CHECK(l.position_at(l.top(1) + 10).page == 1);
}

TEST_CASE("StripLayout rows: an empty document has no rows", "[ui][strip]") {
    const StripLayout l({}, 1.0, 2);
    CHECK(l.total_height() == 0.0);
    CHECK(l.row_count() == 0);
    CHECK(l.visible(0, 100).empty());
    const StripPos p = l.position_at(5);
    CHECK(p.kind == StripPos::Kind::InGapAfter);
    CHECK(p.page == -1);
    CHECK(p.fraction == 0.0);
}

TEST_CASE("StripLayout rows: a one-page document is the cover row", "[ui][strip]") {
    const StripLayout l({{100, 200}}, 1.0, 2);
    CHECK(l.row_count() == 1);
    CHECK(l.row_pages(0).first == 0);
    CHECK(l.row_pages(0).last == 0);
    CHECK(l.total_height() == 216.0);
}

TEST_CASE("StripLayout rows: a zero-height row", "[ui][strip]") {
    const std::vector<StripPageSize> sizes{{100, 100}, {100, 0}, {100, 0}, {100, 100}};
    const StripLayout two(sizes, 1.0, 2);       // rows [0] [1,2] [3]
    CHECK(two.row_height(1) == 0.0);
    const StripPos p = two.position_at(two.top(1));
    CHECK(p.kind == StripPos::Kind::InGapAfter);
    CHECK(p.page == 2);
    CHECK(p.fraction == 0.0);
    // visible() keeps the #55 search: a zero-height row whose top lies inside
    // [y0, y1) counts, as a zero-height page does in one column today.
    const StripRange v2 = two.visible(115, 117);
    CHECK(v2.first == 1);
    CHECK(v2.last == 2);
    const StripRange v1 = StripLayout(sizes, 1.0).visible(115, 117);
    CHECK(v1.first == 1);
    CHECK(v1.last == 1);
}

// #167 PR 4 (spec 4.2): in two columns a page with no size of its own is laid out
// at its row partner's.
TEST_CASE("StripLayout: an unsized page takes its row partner's size", "[ui][strip]") {
    // damaged-pages.pdf's shape: 0, 1, 4 and 7 read; 2, 3, 5 and 6 do not.
    std::vector<StripPageSize> sizes;
    for (int i = 0; i < 8; ++i) sizes.push_back({100.0 + i, 200.0 + i});
    const std::vector<StripPageSize> before = sizes;
    const auto own = [](int p) { return p == 0 || p == 1 || p == 4 || p == 7; };
    litepdf::ui::use_partner_sizes(sizes, own);
    const auto same = [&](int page, int source) {
        const auto& a = sizes[static_cast<std::size_t>(page)];
        const auto& b = before[static_cast<std::size_t>(source)];
        return a.w_pt == b.w_pt && a.h_pt == b.h_pt;
    };
    CHECK(same(2, 1));
    CHECK(same(3, 4));
    for (int p : {0, 1, 4, 5, 6, 7}) {
        INFO("page " << p);
        CHECK(same(p, p));
    }

    // An odd tail has no partner: page 5 of 6 stays as it is.
    std::vector<StripPageSize> tail(before.begin(), before.begin() + 6);
    litepdf::ui::use_partner_sizes(tail, [](int p) { return p != 5; });
    CHECK(tail[5].w_pt == before[5].w_pt);
    CHECK(tail[5].h_pt == before[5].h_pt);
}
