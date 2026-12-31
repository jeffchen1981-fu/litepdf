#include "core/detail/HitSnippet.hpp"

#include <mupdf/ucdn.h>

namespace litepdf::core::detail {

namespace {

constexpr int kEllipsis = 0x2026;
constexpr int kReplacement = 0xFFFD;

bool is_blank(const fz_stext_position& p) noexcept {
    if (!p.ch) return true;
    const int c = p.ch->c;
    return c <= 0x20 || (c >= 0x7F && c <= 0x9F) || fz_is_unicode_whitespace(c);
}

// A character drawn on the one before it: it must not start a snippet or be cut
// off the end of one.
bool is_mark(const fz_stext_position& p) noexcept {
    if (!p.ch || p.ch->c < 0x300) return false;
    const int category = ucdn_get_general_category(static_cast<uint32_t>(p.ch->c));
    return category == UCDN_GENERAL_CATEGORY_MN || category == UCDN_GENERAL_CATEGORY_MC
        || category == UCDN_GENERAL_CATEGORY_ME;
}

}  // namespace

void append_hit_snippet(fz_context* ctx, fz_buffer* out, const fz_stext_position* map,
                        int len, int begin, int end) {
    // `first` is the first entry shown and `last` one past the last. A run of
    // blanks counts as one character, because it is shown as one space.
    int first = begin;
    for (int used = 0; first > 0 && used < kSnippetContext; --first) {
        const bool in_run = first < begin && is_blank(map[first]) && is_blank(map[first - 1]);
        if (!in_run) ++used;
    }
    while (first < begin && (is_blank(map[first]) || is_mark(map[first]))) ++first;

    int last = begin;
    for (int used = 0; last <= end && used < kSnippetMaxMatch; ++last) {
        const bool in_run = last > begin && is_blank(map[last]) && is_blank(map[last - 1]);
        if (!in_run) ++used;
    }
    if (last > end) {
        for (int used = 0; last < len && used < kSnippetContext; ++last) {
            const bool in_run = last > end + 1 && is_blank(map[last]) && is_blank(map[last - 1]);
            if (!in_run) ++used;
        }
    }
    while (last < len && is_mark(map[last])) ++last;

    // Blanks alone are not cut text: no ellipsis for them.
    int before = first;
    while (before > 0 && is_blank(map[before - 1])) --before;
    int after = last;
    while (after < len && is_blank(map[after])) ++after;

    if (before > 0) fz_append_rune(ctx, out, kEllipsis);
    bool wrote = false;
    bool space = false;
    for (int i = first; i < last; ++i) {
        if (is_blank(map[i])) {
            space = wrote;
            continue;
        }
        if (space) fz_append_rune(ctx, out, ' ');
        space = false;
        wrote = true;
        const int c = map[i].ch->c;
        // A lone surrogate has no UTF-8 form, and fz_append_rune would write one.
        fz_append_rune(ctx, out, c >= 0xD800 && c <= 0xDFFF ? kReplacement : c);
    }
    if (after < len) fz_append_rune(ctx, out, kEllipsis);
}

}  // namespace litepdf::core::detail
