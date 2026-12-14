// Cross-page selection (#168): join_text, and the range builder that decides
// and materialises each page's part of a selection.
#include "core/SelectionRange.hpp"

namespace litepdf::core {

bool span_ends(const TextSelection& sel, int page, const Document::TextPage& text,
               SpanEnds& out) noexcept {
    if (page < sel.lo_page() || page > sel.hi_page()) return false;
    if (sel.whole) {
        // #258 D2: the whole page, whatever the points say (checked before the
        // same-page case). A page with no text has no part (#168 D3).
        SelPoint first, last;
        if (!text.full_range(first, last)) return false;
        out = SpanEnds{first, last};
        return true;
    }
    if (sel.anchor.page == sel.extent.page) {
        // Today's single-page case: the two raw points, whatever the page holds.
        out = SpanEnds{sel.anchor.pt, sel.extent.pt};
        return true;
    }
    SelPoint first, last;
    if (!text.full_range(first, last)) return false;
    const bool forward = sel.anchor.page < sel.extent.page;
    if (page == sel.anchor.page) {
        out = forward ? SpanEnds{sel.anchor.pt, last} : SpanEnds{first, sel.anchor.pt};
    } else if (page == sel.extent.page) {
        out = forward ? SpanEnds{first, sel.extent.pt} : SpanEnds{sel.extent.pt, last};
    } else {
        out = SpanEnds{first, last};
    }
    return true;
}

PageSpan materialize_span(const Document::TextPage& text, SpanEnds e, SelectMode mode,
                          bool with_text) {
    // snap() returns copies; the selection's own points stay raw (spec §2, D1).
    const auto s = text.snap(e.a, e.b, mode);
    PageSpan span;
    span.quads = text.highlight(s.a, s.b);
    if (with_text) span.text_utf8 = text.copy(s.a, s.b);
    return span;
}

std::string join_text(const TextSelection& sel) {
    // D6: fz_copy_selection never ends its output with a line break, so one
    // CRLF between pages pastes a page break like a line break. Empty texts
    // (an image-only page, an end clamped to a page edge) add nothing.
    std::string out;
    for (const auto& [page, span] : sel.spans) {
        (void)page;
        if (span.text_utf8.empty()) continue;
        if (!out.empty()) out += "\r\n";
        out += span.text_utf8;
    }
    return out;
}

}  // namespace litepdf::core
