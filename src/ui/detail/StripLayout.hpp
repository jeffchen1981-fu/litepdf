#pragma once

// #55: the continuous-scroll strip as pure geometry. No Win32, no Direct2D, no
// MuPDF -- so it is unit-testable headless, like ViewportMath.hpp.
//
// The strip stacks every page of a document top to bottom with a fixed gap G
// above the first page, between neighbours and below the last page:
//
//     y = 0       +-------------------+
//                 |  gap (G)          |
//     top(0)      +-------------------+
//                 |  page 0           |
//                 +-------------------+
//                 |  gap (G)          |
//     top(1)      +-------------------+
//                 |  page 1           |
//                 ...
//     total       |  gap (G)          |
//                 +-------------------+
//
// UNITS. Document coordinates are DIPs in `double` (a float runs out of
// integer resolution near 2^24: a 10,000-page document at 800 % zoom is about
// 67 million DIPs tall, where float's spacing is 8). Page sizes come in as PDF
// points; `zoom_pct` is the scale factor applied to them, so 1.0 maps 1 pt to
// 1 DIP and 8.0 is 800 %. The gap is in DIPs and does not scale with zoom.
//
// ROWS (#167 spec §4.2). The prefix sums run over rows, not pages. A row's top
// is the top of every page in it, and its height is its tallest page's. With
// one page per row, every number is the #55 one bit for bit.
//
// All prefix sums are built once in the constructor, so every query is O(1) or
// a binary search. Pages are 0-indexed.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

namespace litepdf::ui {

// Space above the first page, between pages and below the last page, in DIPs.
inline constexpr double kStripGapDip = 8.0;

// One page's natural size in PDF points.
struct StripPageSize {
    double w_pt = 0;
    double h_pt = 0;
};

// #167 spec 4.2: two columns only. A page with no size of its own (a stand-in in
// `sizes`) takes its row partner's when the partner has one, as the fit does, so
// the row is no wider than the fit made it. With neither, both keep the stand-in.
inline void use_partner_sizes(std::vector<StripPageSize>& sizes,
                              const std::function<bool(int)>& has_own_size) {
    const int n = static_cast<int>(sizes.size());
    for (int left = 1; left + 1 < n; left += 2) {
        const int right = left + 1;
        const bool left_own = has_own_size(left);
        if (left_own == has_own_size(right)) continue;
        const auto l = static_cast<std::size_t>(left);
        const auto r = static_cast<std::size_t>(right);
        if (left_own) sizes[r] = sizes[l];
        else          sizes[l] = sizes[r];
    }
}

// An inclusive page range. The default is the canonical empty range.
struct StripRange {
    int first = 0;
    int last = -1;
    bool empty() const noexcept { return last < first; }
    bool contains(int p) const noexcept { return p >= first && p <= last; }
};

// A vertical position in the strip, expressed relative to the layout so it
// survives a zoom change. `fraction` is in [0, 1): the share of the page's
// height (InPage) or of the gap (InGapAfter) that lies above the position.
// InGapAfter with page == -1 is the gap above page 0.
struct StripPos {
    enum class Kind { InPage, InGapAfter };
    Kind kind = Kind::InPage;
    int page = 0;
    double fraction = 0;
};

// A tab's saved strip position (spec 4.5, 7.4): the viewport-top point, relative to
// the layout so it survives a zoom change, and the shared horizontal pan. `zoom_pct`
// is the zoom the pan was saved at, so a restore after a zoom or DPI change can
// scale it.
struct StripTabState {
    StripPos top;
    double desired_pan_x = 0;
    double zoom_pct = 1;
};

class StripLayout {
public:
    StripLayout() = default;

    // `columns` is 1 or 2; anything else is treated as 1. In two columns row 0
    // is page 0 alone (the cover) and row r >= 1 holds pages 2r-1 and 2r, the
    // second absent for an odd tail: the pairs of dual_page_compute_left/_right
    // (#167 spec §4.2).
    StripLayout(std::vector<StripPageSize> sizes, double zoom_pct, int columns = 1)
        : sizes_(std::move(sizes)), zoom_(zoom_pct), columns_(columns == 2 ? 2 : 1) {
        build_rows();
    }

    int page_count() const noexcept { return static_cast<int>(sizes_.size()); }
    double zoom_pct() const noexcept { return zoom_; }
    int columns() const noexcept { return columns_; }

    int row_count() const noexcept { return static_cast<int>(row_first_.size()); }

    // The row that holds page i.
    int row_of(int page) const {
        if (columns_ == 1) return page;
        return page == 0 ? 0 : (page + 1) / 2;
    }

    // The column page i sits in: 0 left, 1 right (#167 spec 4.3). Always 0 in
    // one column; the cover and an odd tail sit in the left column, so only
    // page 2r of a two-page row is right.
    int column_of(int page) const noexcept {
        return columns_ == 2 && page > 0 && page % 2 == 0 ? 1 : 0;
    }

    // The pages of row r, inclusive; a cover row or an odd tail is {p, p}.
    StripRange row_pages(int row) const { return {row_first_[idx(row)], row_last_page(row)}; }

    // The height of row r: its tallest page's.
    double row_height(int row) const { return row_h_[idx(row)]; }

    double width(int i) const { return sizes_[idx(i)].w_pt * zoom_; }
    double height(int i) const { return sizes_[idx(i)].h_pt * zoom_; }

    // The top of page i's row: G + sum over the rows above of (row height + G).
    double top(int i) const { return row_tops_[idx(row_of(i))]; }

    // Where navigating to page i puts the viewport: the top of the gap above it.
    double anchor(int i) const { return top(i) - kStripGapDip; }

    // G + sum of (row height + G); 0 for a document with no pages.
    double total_height() const noexcept { return total_; }

    // Pages of the rows whose [top, top + row height) intersects [y0, y1).
    StripRange visible(double y0, double y1) const {
        if (sizes_.empty() || !(y0 < y1)) return {};
        // First row whose bottom lies below y0: the last row starting at or
        // above y0, unless that one ends first, in which case the next.
        const int after = static_cast<int>(
            std::upper_bound(row_tops_.begin(), row_tops_.end(), y0) - row_tops_.begin());
        int first = after;
        if (after > 0 && row_bottom(after - 1) > y0) first = after - 1;
        // Last row whose top lies above y1.
        const int last = static_cast<int>(
            std::lower_bound(row_tops_.begin(), row_tops_.end(), y1) - row_tops_.begin()) - 1;
        if (first > last) return {};
        return {row_first_[idx(first)], row_last_page(last)};
    }

    // The widest page in r, 0 when r is empty.
    double widest(StripRange r) const {
        double w = 0.0;
        for (int p = std::max(r.first, 0); p <= r.last && p < page_count(); ++p)
            w = std::max(w, width(p));
        return w;
    }

    // The strip position at document y. y is clamped to [0, total_height()), so
    // the result is always a valid position (the gap above page 0 for an empty
    // layout).
    StripPos position_at(double y) const {
        StripPos pos;
        pos.kind = StripPos::Kind::InGapAfter;
        pos.page = -1;
        if (sizes_.empty()) return pos;
        if (!(y > 0.0)) y = 0.0;
        if (!(y < total_)) y = std::nextafter(total_, 0.0);

        const int after = static_cast<int>(
            std::upper_bound(row_tops_.begin(), row_tops_.end(), y) - row_tops_.begin());
        if (after == 0) {                       // the gap above the first row
            pos.fraction = y / kStripGapDip;
            return pos;
        }
        const int r = after - 1;
        const double t = row_tops_[idx(r)];
        const double h = row_h_[idx(r)];
        if (y < t + h) {
            pos.kind = StripPos::Kind::InPage;
            pos.page = row_tallest_[idx(r)];
            pos.fraction = (y - t) / h;         // y < t + h, so h > 0 here
        } else {
            pos.page = row_last_page(r);        // the gap below row r
            pos.fraction = (y - (t + h)) / kStripGapDip;
        }
        return pos;
    }

    // The document y of a position; the exact inverse of position_at.
    double y_of(const StripPos& p) const {
        if (p.kind == StripPos::Kind::InPage) {
            const int r = row_of(p.page);
            return row_tops_[idx(r)] + p.fraction * row_h_[idx(r)];
        }
        if (p.page < 0) return p.fraction * kStripGapDip;
        return row_bottom(row_of(p.page)) + p.fraction * kStripGapDip;
    }

private:
    static std::size_t idx(int i) { return static_cast<std::size_t>(i); }

    int row_last_page(int r) const {
        return r + 1 < static_cast<int>(row_first_.size()) ? row_first_[idx(r + 1)] - 1
                                                           : page_count() - 1;
    }
    double row_bottom(int r) const { return row_tops_[idx(r)] + row_h_[idx(r)]; }

    // spec §4.2: a row's height is its tallest page's (ties to the lower
    // index), the max started from the row's first page (so a one-page row
    // passes through unchanged), and the running sum adds (row height + G) as
    // one term, exactly as #55's `y += h * zoom + G` did: one column stays
    // bit-identical.
    void build_rows() {
        const int n = page_count();
        row_first_.reserve(sizes_.size());
        row_tallest_.reserve(sizes_.size());
        row_tops_.reserve(sizes_.size());
        row_h_.reserve(sizes_.size());
        double y = kStripGapDip;
        for (int first = 0; first < n;) {
            const int last = (columns_ == 1 || first == 0) ? first : std::min(first + 1, n - 1);
            int tallest = first;
            double h = height(first);
            for (int p = first + 1; p <= last; ++p) {
                if (height(p) > h) {
                    h = height(p);
                    tallest = p;
                }
            }
            row_first_.push_back(first);
            row_tallest_.push_back(tallest);
            row_tops_.push_back(y);
            row_h_.push_back(h);
            y += h + kStripGapDip;
            first = last + 1;
        }
        total_ = sizes_.empty() ? 0.0 : y;
    }

    std::vector<StripPageSize> sizes_;
    std::vector<int> row_first_;     // first page of each row
    std::vector<int> row_tallest_;   // the page position_at names inside the row
    std::vector<double> row_tops_;
    std::vector<double> row_h_;
    double zoom_ = 1.0;
    int columns_ = 1;
    double total_ = 0.0;
};

}  // namespace litepdf::ui
