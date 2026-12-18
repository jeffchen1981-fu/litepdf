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
