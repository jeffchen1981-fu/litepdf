#pragma once

// core::TextSelection -- one tab's text selection (#52). Pure data: no MuPDF, no
// Win32, so it is headless-testable and cheap to read on the paint path.

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace litepdf::core {

// A position on a page in MuPDF page space: points, top-left origin, y down.
// MuPDF places the page box's top-left corner at (0, 0) for every format LitePDF
// opens -- pdf_page_obj_transform_box translates the CropBox origin, and the
// other formats' bound_page functions hard-code it -- so this is also the frame
// of the rendered bitmap. No translation exists anywhere in the selection path;
// tests/unit/test_document_selection.cpp pins it with a CropBox-offset page.
struct SelPoint {
    float x = 0.0f;
    float y = 0.0f;
};

// FZ_SELECT_CHARS / FZ_SELECT_WORDS / FZ_SELECT_LINES.
enum class SelectMode { Chars, Words, Lines };

struct Quad {
    float ul_x = 0.0f, ul_y = 0.0f;
    float ur_x = 0.0f, ur_y = 0.0f;
    float ll_x = 0.0f, ll_y = 0.0f;
    float lr_x = 0.0f, lr_y = 0.0f;
};

// One end of a selection: a page and a point on it (#168, D1).
struct SelEnd {
    int      page = -1;
    SelPoint pt{};
};

// One page's part of a selection (#168, D2).
struct PageSpan {
    std::vector<Quad> quads;
    std::string       text_utf8;   // CRLF line endings; never ends in a line break (D6)
};

struct TextSelection {
    // RAW, UN-SNAPPED pointer positions. fz_snap_selection reorders the points
    // it is given, so writing a snapped result back here would move the anchor
    // on every backward drag and walk the selection across the page (spec §2).
    // Select All sets `whole` (below), and then the ends' points are ignored
    // (#258 D2). The anchor is where the press landed; the extent is where the pointer is
    // now. Either may be on the lower page (#168, D1).
    SelEnd     anchor{};
    SelEnd     extent{};
    SelectMode mode = SelectMode::Chars;
    // #258 D2: every page in [lo_page(), hi_page()] covers its whole text; the
    // ends' pt are ignored. Select All sets it; a drag never does.
    bool       whole = false;

    // An entry per materialised page in [lo_page(), hi_page()] (#168, D2/D3).
    // A page in range with no text has an entry with empty quads and text; a
    // page with no entry has not been materialised. Afterwards painting, Ctrl+C
    // and a tab switch are pure data -- no MuPDF, no lock.
    std::map<int, PageSpan> spans;

    int lo_page() const noexcept { return anchor.page < extent.page ? anchor.page : extent.page; }
    int hi_page() const noexcept { return anchor.page < extent.page ? extent.page : anchor.page; }

    // The span stored for `page`, or nullptr when it has no entry.
    const PageSpan* span(int page) const noexcept {
        const auto it = spans.find(page);
        return it == spans.end() ? nullptr : &it->second;
    }

    // #258 D5: every page in [lo_page(), hi_page()] has an entry. False while
    // either end's page is -1 (no selection).
    bool complete() const noexcept {
        if (anchor.page < 0 || extent.page < 0) return false;
        return spans.size() == static_cast<std::size_t>(hi_page() - lo_page() + 1);
    }
};

// The copy text (#168, D6): the spans' text in ascending page order, one CRLF
// between consecutive non-empty texts, nothing added at either end. Empty when
// every span's text is empty. Defined in SelectionRange.cpp.
std::string join_text(const TextSelection& sel);

}  // namespace litepdf::core
