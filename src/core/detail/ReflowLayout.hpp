#pragma once

// core-internal: the page geometry litepdf lays out reflowable documents
// (ePub, FB2) at, applied right after each fz_open_document.
//
// MuPDF lays out a reflowable document it was not told how to at its own
// default size. MuPDF 1.27.2 used 450 x 600 pt with a 12 pt em; 1.28 changed
// that default to A5 (420 x 595 pt, 11 pt em). litepdf keeps the 1.27.2
// geometry on purpose: it decides the page count and every page's place, so
// a new default would move the page a reader's saved session points at in
// every ePub and FB2 book, and change the page counts litepdf's earlier
// fixes were measured on (#229, #230, #232).
//
// Every open site applies it (Document, the render workers, the search
// session): what they pass between them, page numbers and the ePub chapter
// table Document builds at open (#232), holds only if they all lay out the
// document the same way. In MuPDF 1.28 fz_layout_document only records
// the geometry; the layout itself happens on the first call that needs it, so
// applying it costs nothing on a document that is never laid out (a PDF has no
// layout at all).

#include <mupdf/fitz.h>

namespace litepdf::core::detail {

inline constexpr float kReflowPageWidthPt = 450.0f;
inline constexpr float kReflowPageHeightPt = 600.0f;
inline constexpr float kReflowEmPt = 12.0f;

// Call inside the fz_try that opened `doc`.
inline void apply_reflow_layout(fz_context* ctx, fz_document* doc) {
    fz_layout_document(ctx, doc, kReflowPageWidthPt, kReflowPageHeightPt, kReflowEmPt);
}

}  // namespace litepdf::core::detail
