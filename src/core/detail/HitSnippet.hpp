#pragma once

// core-internal (#272): the text a search result shows for a match, cut from the
// page text the search itself ran on. Names MuPDF types, so it is included only
// by translation units that already build against <mupdf/fitz.h>.

#include <mupdf/fitz.h>

namespace litepdf::core::detail {

// Characters of page text kept on each side of the match.
inline constexpr int kSnippetContext = 15;
// Characters kept of the match itself. A regex can match a whole page.
inline constexpr int kSnippetMaxMatch = 120;

// Appends to `out`, as UTF-8, the match `map[begin..end]` (both inclusive) with
// up to kSnippetContext characters on each side. `map` is the `len`-entry map of
// fz_new_buffer_from_flattened_stext_page: one entry per character, with a null
// `ch` for a space that stands for a line or paragraph break.
//
// The result is one line: each run of whitespace and control characters becomes a
// single space, with none at either end. U+2026 marks a side where page text was
// cut. A cut never separates a combining mark from its base character.
//
// Requires 0 <= begin <= end < len. Throws only MuPDF errors (from growing
// `out`), so call it inside a fz_try.
void append_hit_snippet(fz_context* ctx, fz_buffer* out, const fz_stext_position* map,
                        int len, int begin, int end);

}  // namespace litepdf::core::detail
