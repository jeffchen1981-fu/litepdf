// LitePDF -- detail::OpenXpsHandler (#246). OpenXPS opens with MuPDF's own XPS
// reader; only the recognition is litepdf's, the part upstream MuPDF fixed in
// 86e35f2a4 (Bug 708791), which is not in 1.27.2. Spec section 3.1.
//
// MuPDF rules (#178, #179, #146): both callbacks run inside MuPDF's fz_try and
// may be left by longjmp, so they hold no object with a destructor and throw
// no C++ exception; no fz_try body is left by return, break or continue.
#include "core/detail/OpenXpsHandler.hpp"

// MuPDF's XPS handler (source/xps/xps-doc.c), a non-static global with no
// public header; MuPDF declares it the same way in source/fitz/document-all.c.
extern "C" fz_document_handler xps_document_handler;

namespace litepdf::core::detail {

namespace {

const char* kExtensions[] = {"oxps", "xps", nullptr};
const char* kMimetypes[] = {nullptr};

// The start-part relationship type of OpenXPS. The Microsoft type is left to
// MuPDF's own handler.
constexpr char kOxpsStartPart[] = "http://schemas.openxps.org/oxps/v1.0/fixedrepresentation";

int openxps_recognize_content(fz_context* ctx, const fz_document_handler* /*handler*/,
                              fz_stream* stream, fz_archive* dir, void** state,
                              fz_document_recognize_state_free_fn** free_state) {
    if (state != nullptr) *state = nullptr;
    if (free_state != nullptr) *free_state = nullptr;

    fz_archive* arch = nullptr;
    fz_xml* xml = nullptr;
    int score = 0;
    fz_var(arch);
    fz_var(xml);
    fz_var(score);
    fz_try(ctx) {
        if (stream == nullptr) {
            arch = fz_keep_archive(ctx, dir);
        } else {
            arch = fz_try_open_archive_with_stream(ctx, stream);
        }
        if (arch != nullptr) {
            // The two names MuPDF's own recognizer tries (xps-doc.c).
            xml = fz_try_parse_xml_archive_entry(ctx, arch, "/_rels/.rels", 0);
            if (xml == nullptr) {
                xml = fz_try_parse_xml_archive_entry(ctx, arch, "\\_rels\\.rels", 0);
            }
            if (xml != nullptr &&
                fz_xml_find_dfs(xml, "Relationship", "Type", kOxpsStartPart) != nullptr) {
                score = 100;
            }
        }
    }
    fz_always(ctx) {
        fz_drop_xml(ctx, xml);
        fz_drop_archive(ctx, arch);
    }
    fz_catch(ctx) {
        // A format error scores 0 in MuPDF's caller; anything else ends the
        // open, as from MuPDF's own recognizers (spec section 4).
        fz_rethrow(ctx);
    }
    return score;
}

fz_document* openxps_open(fz_context* ctx, const fz_document_handler* /*handler*/,
                          fz_stream* file, fz_stream* accel, fz_archive* dir,
                          void* /*state*/) {
    return xps_document_handler.open(ctx, &xps_document_handler, file, accel, dir, nullptr);
}

const fz_document_handler kOpenXpsHandler = {
    nullptr,                    // recognize (by magic): the extensions do
    openxps_open,
    kExtensions,
    kMimetypes,
    openxps_recognize_content,
    0,                          // wants_dir
    0,                          // wants_file
    nullptr,                    // fin
};

}  // namespace

const fz_document_handler* openxps_handler() noexcept {
    return &kOpenXpsHandler;
}

// Retirement: see the declaration (drop this handler once MuPDF carries
// upstream 86e35f2a4).
void register_openxps_handler(fz_context* ctx) {
    fz_register_document_handler(ctx, openxps_handler());
}

}  // namespace litepdf::core::detail
