// LitePDF -- detail::OpenXpsHandler: OpenXPS (.oxps) opens as XPS (#246).
#pragma once

#include <mupdf/fitz.h>

// MuPDF 1.27.2's XPS recognizer looks only for the Microsoft start-part
// relationship type, so an OpenXPS package (Microsoft XPS Document Writer's
// default output) scores 0 as XPS, and when it holds an image (MXDW's
// thumbnail) MuPDF's CBZ handler claims it as a one-page comic. litepdf
// registers one more document handler: it recognises the OpenXPS start-part
// relationship type and opens the file with MuPDF's own XPS reader. Spec:
// docs/superpowers/specs/2026-11-30-openxps-handler-246-design.md.
namespace litepdf::core::detail {

// litepdf's OpenXPS document handler. Exposed so tests can call its
// recognize_content directly.
const fz_document_handler* openxps_handler() noexcept;

// Registers openxps_handler() on `ctx`'s handler list. Call once per root
// context, after fz_register_document_handlers. Like
// fz_register_document_handler it fz_throws when the list is full; at a call
// site with no fz_try (Document::Impl's constructor) MuPDF then ends the
// process, as it would for fz_register_document_handlers there.
//
// Retirement: upstream MuPDF fixed its recognizer in 86e35f2a4 (Bug 708791).
// When MuPDF is bumped to a version that carries it, drop this file and its
// .cpp, the call in Document::Impl, and the "MuPDF alone" half of the test
// "OpenXPS: MuPDF alone opens the fixture as one page, the handler as three".
// cmake/ImportMuPDF.cmake hashes xps-doc.c, so such a bump stops the configure.
void register_openxps_handler(fz_context* ctx);

}  // namespace litepdf::core::detail
