#pragma once

// core-internal (#276): whether a PDF asks to be read right to left, from
// /ViewerPreferences /Direction in its catalog.

#include <cstring>

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

namespace litepdf::core::detail {

// True when `doc` is a PDF whose /Direction is the name R2L. Anything else is
// left to right: no key, L2R, a value that is not a name, another format, or an
// error, which is reported and never fails the open.
//
// The read can change the document. A PDF whose cross-reference table is wrong
// about the viewer-preferences object is repaired by MuPDF on the way, and a
// repaired file can have another page tree, so another page count. Hence two
// rules. Document reads the direction BEFORE it counts the pages. And every copy
// of the document (the render workers', the search session's) makes the same
// read right after its own open and authenticate, or a page number would name
// one page in the Document and another in the copy.
//
// On an encrypted PDF, call it only once the password has been accepted.
inline bool read_right_to_left(fz_context* ctx, fz_document* doc) noexcept {
    int r2l = 0;
    fz_var(r2l);
    fz_try(ctx) {
        if (pdf_document* pdf = pdf_specifics(ctx, doc)) {
            pdf_obj* const dir = pdf_dict_getp(ctx, pdf_trailer(ctx, pdf),
                                               "Root/ViewerPreferences/Direction");
            r2l = std::strcmp(pdf_to_name(ctx, dir), "R2L") == 0;
        }
    }
    fz_catch(ctx) {
        fz_report_error(ctx);   // also marks it handled (#146)
        return false;
    }
    return r2l != 0;
}

}  // namespace litepdf::core::detail
