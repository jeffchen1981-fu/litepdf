#pragma once

// #167 (spec 4.1): applying a tab's effective layout to its view and the canvas,
// and the page a Two-Page toggle renders. Out of MainWindow, so the canvas rig
// runs the same code.

#include "core/DocumentView.hpp"
#include "ui/PdfCanvas.hpp"
#include "ui/PdfCanvasLayout.hpp"
#include "ui/detail/EffectiveLayout.hpp"

namespace litepdf::ui {

// Puts `canvas`, which already shows `view` (null: no tab left), in `target`. The
// caller kicks the render. `carry_position` as in PdfCanvas::switch_layout.
inline void apply_layout(PdfCanvas& canvas, litepdf::core::DocumentView* view,
                         const EffectiveLayout& target, bool carry_position) {
    // On every call, a tab switch that changes no canvas layout included: the
    // incoming view still needs its own flag and cap (#55 spec 4.3, #167 spec 4.5).
    if (view) {
        view->set_continuous(target.kind == LayoutKind::Strip);
        view->set_l1_capacity(l1_capacity_for(target));
    }
    const EffectiveLayout current{canvas.layout(), canvas.strip_columns()};
    const bool strip_involved =
        target.kind == LayoutKind::Strip || current.kind == LayoutKind::Strip;
    if (strip_involved && target != current) {
        canvas.switch_layout(target.kind, target.columns, carry_position);
    } else {
        // Paged single <-> spread (#55 spec deviation 2), or nothing to change.
        canvas.set_dual_page(target.kind == LayoutKind::PagedSpread);
    }
}

// The page to kick after a Two-Page toggle. The paged spread shows pairs, so it
// takes the pair's left page. A strip keeps the page the carry pinned, a right one
// included: a snap would drop its text and record a move back (#167 spec 4.1).
inline int two_page_kick_page(PdfCanvas& canvas, litepdf::core::DocumentView& view) {
    if (canvas.layout() != LayoutKind::PagedSpread) return view.current_page();
    const int left = dual_page_compute_left(view.current_page(), view.page_count());
    canvas.change_current_page(left);   // a snap: no anchor
    return left;
}

}  // namespace litepdf::ui
