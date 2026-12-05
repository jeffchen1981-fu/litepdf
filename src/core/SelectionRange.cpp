// Cross-page selection (#168): join_text, and the range builder that decides
// and materialises each page's part of a selection.
#include "core/TextSelection.hpp"

namespace litepdf::core {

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
