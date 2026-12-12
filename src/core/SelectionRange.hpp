#pragma once

// core::SelectionRange -- the range builder of a cross-page selection (#168,
// spec §3.3). span_ends decides which part of one page a selection covers;
// materialize_span snaps that part and turns it into quads and text. Pure
// functions over a Document::TextPage, so the drag, the commit and Select All
// share one construction path. join_text is declared in TextSelection.hpp.

#include "core/Document.hpp"
#include "core/TextSelection.hpp"

namespace litepdf::core {

// One page's raw (unsnapped) bracket of a selection.
struct SpanEnds {
    SelPoint a, b;
};

// D5. Fills `out` with `page`'s part of `sel`, where `text` is that page's
// handle:
//   - `sel.whole` (checked first, #258 D2): (first, last) on every page in
//     range, the one-page case included; the ends' points are ignored;
//   - the anchor and extent on one page: (anchor.pt, extent.pt), with no need
//     for the page's text, so it holds on a page with no text;
//   - forward (anchor page < extent page): the anchor page (anchor.pt, last),
//     the extent page (first, extent.pt), a page between them (first, last);
//   - backward: the anchor page (first, anchor.pt), the extent page
//     (extent.pt, last), a page between them (first, last).
// `first` and `last` are text.full_range's bracket. Returns false when the
// case needs them and the page has none (no text) -- the caller then stores an
// empty PageSpan (D3) -- and when `page` is outside [sel.lo_page(),
// sel.hi_page()].
bool span_ends(const TextSelection& sel, int page, const Document::TextPage& text,
               SpanEnds& out) noexcept;

// D4. Snaps (e.a, e.b) in `mode`, then takes highlight quads and, iff
// `with_text`, the copy text. `with_text` false is the live drag's per-move
// path, which needs only the quads. An empty handle gives an empty span. May
// throw std::bad_alloc, as highlight() and copy() do.
PageSpan materialize_span(const Document::TextPage& text, SpanEnds e, SelectMode mode,
                          bool with_text);

}  // namespace litepdf::core
