#pragma once
// LitePDF -- ui::PdfCanvas's private state, shared by the canvas's translation
// units (PdfCanvas.cpp and, for the continuous strip (#55), PdfCanvasStrip.cpp).
// Not part of the canvas's interface: include it from those files only, and
// from tests/unit/CanvasRig.hpp, whose PdfCanvasTestAccess
// reads it.

#include "ui/PdfCanvas.hpp"

#include "core/Document.hpp"
#include "core/SearchSession.hpp"
#include "core/TextSelection.hpp"
#include "core/detail/ViewRotation.hpp"
#include "ui/detail/PageAnchor.hpp"
#include "ui/detail/SelectionDrag.hpp"
#include "ui/detail/StripLayout.hpp"
#include "ui/detail/StripSchedule.hpp"
#include "ui/detail/StripViewport.hpp"

#include <d2d1.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace litepdf::ui {

// #168 spec D12: the selection drag's auto-scroll timer. A timer id is per window and
// the canvas has no other timer.
inline constexpr UINT_PTR kAutoScrollTimerId = 0xA5C1;

using Microsoft::WRL::ComPtr;

// #55: the continuous strip's rendered pages (spec 3.2, 5.1). `state` owns each
// page's render state; `bitmaps` holds the D2D bitmap of every page whose slot
// passes slot_holds_bitmap -- Ready, or Pending over its previous bitmap -- and
// nothing else, so the GPU bitmap count stays bounded by StripViewport::retain.
struct PageBitmapSet {
    std::map<int, ComPtr<ID2D1Bitmap>> bitmaps;
    StripRenderState                   state;
    // The strip's own submission counter, one value per request. Never the
    // paged next_seq, which binds paged page anchors (spec 3.1).
    std::uint64_t                      next_seq = 0;
    // V as of the last pass, so the next pass can tell whether V changed and the
    // queued thumbnails are to be cancelled (spec 5.2 step 4).
    StripPageSet                       previous_visible;
    // The render scale and polarity of the last pass. A change cancels every
    // Pending request and marks the Ready bitmaps stale (spec 5.2).
    float                              last_scale = 0;
    bool                               last_invert = false;

    // StripRenderState's Submitter for the canvas: real render requests against
    // `view`, completions posted to `target` as WM_USER_STRIP_DONE under `epoch`.
    // Defined in PdfCanvasStrip.cpp.
    class Submitter final : public StripRenderState::Submitter {
    public:
        Submitter(PageBitmapSet& set, litepdf::core::DocumentView* view, HWND target,
                  std::uint64_t epoch) noexcept
            : set_(set), view_(view), target_(target), epoch_(epoch) {}
        std::uint64_t submit(int page, int priority, bool with_text,
                             std::shared_ptr<std::atomic<bool>> flag) override;
        void cancel_thumbnails() override;
        void released(int page) override;

    private:
        PageBitmapSet&               set_;
        litepdf::core::DocumentView* view_;
        HWND                         target_;
        std::uint64_t                epoch_;
    };

    // The view goes away or the layout leaves the strip: every Pending request
    // is cancelled (flag store, spec 3.3), every slot and bitmap released, and
    // the per-pass memory forgotten. next_seq keeps counting.
    void clear();
};

struct PdfCanvas::Impl {
    ComPtr<ID2D1Factory>          factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1Bitmap>           current_bitmap;  // Task 6 populates
    D2D1_SIZE_U                   last_size = { 0, 0 };
    litepdf::core::DocumentView*  view = nullptr;  // non-owning
    // (#276) view->right_to_left(), kept for set_view, which may not ask an outgoing
    // view that is already destroyed. Everything else reads the view.
    bool                          view_right_to_left = false;
    // Monotonic render epoch, bumped on every set_view. Renders carry the
    // epoch they were submitted under; a completion whose epoch != this is
    // from a superseded view and is dropped, not painted (issue #35).
    std::uint64_t                 view_epoch = 0;
    // Monotonic submission counter, bumped once per submission BATCH by
    // next_render_seq(). Both halves of a spread carry the same value. Unlike
    // view_epoch it does not survive being compared across views -- it exists
    // only to tell two submissions of the SAME page apart, which is what a
    // same-page zoom or resize produces and what (epoch, page, slot) cannot
    // distinguish.
    std::uint64_t                 next_seq = 0;
    // Where the next left/single completion should put the page. Empty for a
    // same-page re-render, which must KEEP the current pan. See
    // ui/detail/PageAnchor.hpp for the lifetime rule.
    AnchorSlot                    anchor;
    // (#198) The newest batch that will bring no right bitmap. Only a match with
    // next_seq counts: the next batch renders the pair again and answers for
    // itself. See spread_landed() and right_half_failed().
    std::uint64_t                 right_failed_seq = 0;   // 0 = none
    // (#201) The same for the left half. It says what the pair can measure, whether
    // the wheel may leave it, and that a reader's move ends a pending anchor;
    // spread_landed() does not read it. See content_extent(),
    // newest_batch_failed(), reader_pan_y() and left_half_failed().
    std::uint64_t                 left_failed_seq = 0;    // 0 = none
    // Leftover wheel delta below one full notch. High-resolution wheels and
    // precision touchpads deliver |delta| < WHEEL_DELTA; without this the
    // canvas would either round every fragment up to a full notch or drop it.
    // See ui/detail/ScrollMath.hpp.
    int                           wheel_residual = 0;
    // The horizontal wheel's own leftover delta (#56), in "rightward" units
    // (see rightward_delta). Separate from wheel_residual so a diagonal
    // touchpad swipe cannot feed horizontal motion into a vertical notch.
    // Cleared only by on_hwheel_scroll, when the bitmap_is_stale() predicate
    // says the bitmap on screen belongs to another view or page -- never by the
    // pending-flip latch, since this axis never turns the page.
    int                           hwheel_residual = 0;
    // Non-zero between a wheel-driven page flip and the completion that lands the
    // new page. Without it, every further notch in that window flips again:
    // the pan and the bitmap still describe the OLD page, so apply_wheel keeps
    // reporting "already at the edge" and a brisk scroll walks several pages
    // without showing any of them. Cleared by the completion handler and by
    // set_view.
    //
    // It holds the SEQ of the flip's submission batch, not a bare flag, for two
    // reasons found in review. (a) A bare flag cleared by any completion could be
    // released by a stale one, and several stale P0s can be outstanding at once,
    // so "at most one extra flip" was not a bound anyone had proved. (b) If the
    // flip's completion is never posted at all -- post_render_done_impl returns
    // without posting on a clone failure, an allocation failure or a PostMessageW
    // failure -- a flag would latch forever and the wheel would be dead for the
    // rest of the session. Keyed by seq, the block lasts only while the flip's
    // batch is still the newest submitted, so any later render (a keystroke, a
    // zoom, a resize) releases it even when no completion ever arrives.
    std::uint64_t                 wheel_flip_seq = 0;   // 0 = nothing pending
    // The view_epoch that current_bitmap was created under. set_view does NOT
    // drop current_bitmap on a non-null swap -- only on the null one (see
    // set_view's null-view branch) -- so after a tab switch the canvas is
    // still holding, and still painting, the OUTGOING document's page until
    // the incoming render lands. Anything that MEASURES that bitmap has to
    // know it belongs to a different document; see scroll_into_view (Task 6).
    std::uint64_t                 bitmap_epoch = 0;
    // ...and which PAGE it shows. navigate_to_page's single-page branch does not
    // drop current_bitmap either, so between a page turn and its completion the
    // canvas is holding the OUTGOING page of the SAME document -- an epoch check
    // alone would call that bitmap trustworthy. Both fields are set together.
    int                           bitmap_page  = -1;
    // (#198) ...and which batch delivered it: a re-render of the same page keeps
    // the older bitmap, at the older zoom or viewport, until its own lands.
    std::uint64_t                 bitmap_seq   = 0;
    // Pan offset in canvas DIPs. An axis whose content fits the viewport is
    // centered and its pan is 0; an axis that overflows uses a TOP-LEFT
    // origin with the pan clamped to [viewport - content, 0]. Re-anchored and
    // re-clamped by apply_anchor when a completion lands -- never zeroed
    // unconditionally; see ui/detail/PageAnchor.hpp. In a spread read right to left
    // (#276) pan_x is measured from the RIGHT edge: 0 shows it, and a smaller pan
    // moves the content right.
    float                         pan_x = 0.0f;
    float                         pan_y = 0.0f;

    // --- Phase 6 Task 9: search hit overlay ---
    // Device-bound brushes. Created in create_render_target, released
    // in discard_render_target (mirroring the rt lifecycle).
    ComPtr<ID2D1SolidColorBrush>  brush_hit_other_fill;
    ComPtr<ID2D1SolidColorBrush>  brush_hit_current_fill;
    ComPtr<ID2D1SolidColorBrush>  brush_hit_current_stroke;

    // #52: selection fill. Device-bound like the hit brushes above.
    ComPtr<ID2D1SolidColorBrush>  brush_selection_fill;

    // #52: the one live mouse gesture. Its gesture() is the single source of
    // truth for "is a drag in progress" -- there is no separate flag (spec §4.2).
    GestureState                  gesture;
    ClickCounter                  clicks;
    // #168: what a selection gesture holds, only while it is live. The text
    // handles are escrow-backed, so they stay safe to drop even if closing the
    // tab destroys their Document mid-drag (text-selection spec §3.3).
    struct DragText {
        // spec D8: anchor, extent and previous extent; at most three handles.
        std::map<int, litepdf::core::Document::TextPage> handles;
        // spec D8: every page whose build failed in this gesture; never trimmed,
        // cleared only with the whole DragText.
        std::set<int> failed;
        // spec §3.4 last_pointer_px: the last press or move the drag received, client px.
        int last_x_px = 0;
        int last_y_px = 0;
    };
    DragText drag;
    // #168 spec D12 Clock: arming and every step read it. The rig replaces it (PR3-R8).
    std::function<std::uint64_t()> now_ms = [] { return static_cast<std::uint64_t>(GetTickCount64()); };
    // #168 spec D12: the selection drag's auto-scroll. running() iff kAutoScrollTimerId is
    // set. stop_auto_scroll clears it beside KillTimer; AutoScroll::begin clears it too,
    // so begin_selection calls stop_auto_scroll first (PR3-R5).
    AutoScroll auto_scroll;
    // The selection being dragged out. Painted INSTEAD of the view's committed
    // selection while a gesture is live, and simply discarded on cancel --
    // which is what leaves a double click's committed word intact when a
    // following drag is cancelled.
    std::optional<litepdf::core::TextSelection> live_selection;

    // Hits source and current-hit marker. hits_fn may be null if the
    // owner hasn't wired search yet — paint loop treats that as "no
    // overlay". current_hit is std::nullopt when no hit is selected.
    PdfCanvas::HitsFn             hits_fn;
    std::optional<litepdf::core::SearchSession::Hit> current_hit;
    // #135: the hits the last paint drew -- overlay_hits() as of that paint --
    // so on_search_hits_changed can tell whether another paint would differ.
    std::vector<litepdf::core::SearchSession::Hit> painted_hits;
    // #168 (PR-R3), test observability only: the pages whose selection span the
    // last paint drew with at least one quad. Nothing reads it in production.
    std::vector<int> painted_selection_pages;

    // (Phase 8 D7) chrome polarity. Default off (light); flipped on
    // Ctrl+Shift+I via the active view's set_invert_colors handler.
    bool                          invert_chrome = false;

    // (Phase 8 D10) two-page-spread layout state. The right slot
    // bitmap is populated by WM_USER_RENDER_DONE_RIGHT handler when
    // dual_page is on. Reset to null on dual→single transition, by
    // navigate_to_page (which resets current_bitmap too), and by
    // apply_viewport for a pair with no right page.
    bool                          dual_page = false;
    ComPtr<ID2D1Bitmap>           right_bitmap;
    // #191: what right_bitmap shows, the counterpart of bitmap_epoch/bitmap_page.
    // A kick that moves the pair keeps painting the outgoing right bitmap until
    // the incoming one lands.
    std::uint64_t                 right_bitmap_epoch = 0;
    int                           right_bitmap_page  = -1;
    // (#194) The batch right_bitmap came from, the counterpart of bitmap_seq. A
    // same-pair re-render (zoom, resize) keeps the older render in the slot until
    // this batch's lands; content_extent then sizes the page instead.
    std::uint64_t                 right_bitmap_seq   = 0;
    // The page of this spread the strip carried the reader in on, or the page of
    // the last search hit that was not already on screen (#214). A spread
    // remembers no page and either page of a pair reaches the same pan, so the
    // carry back to the strip asks this one, while the viewport top is on it, until
    // the reader leaves the pair (spec 7.3, #211): an anchor that names a place
    // (set_pending_anchor, which every move to another pair installs), except a
    // hit, which holds its own page instead; another view; set_dual_page. A scroll inside the pair, a clamp, a zoom or a resize
    // is no such move, whatever it does to the pan.
    std::optional<int>            held_page;
    // (#217) Where in held_page the strip carried the reader in: the offset below
    // its top, at the zoom and viewport height of the carry. A spread that fits has
    // no pan and one that overflows clamps it, so the pan cannot give this back. It
    // answers the carry out while the reader has not moved since (any anchor that
    // names a place, any change of the pan by the reader) and the zoom and the
    // viewport height are still the carry's. Read only while held_page stands:
    // every write of held_page either sets this (the carry in) or comes after an
    // anchor cleared it (a search hit, navigate_to_page's same-pair restore).
    struct HeldPlace {
        double offset_dip = 0.0;
        float  zoom       = 0.0f;
        double vp_h       = 0.0;
    };
    std::optional<HeldPlace>      held_place;

    // --- Phase 7 Task 7: page-change observer ---
    // Fired by change_current_page() after a real page transition, and
    // by set_view() when a non-null view is installed (so a freshly
    // switched tab's listener learns the page immediately, not "stale
    // until first PgDn"). May be null — checked at the fire site.
    PdfCanvas::PageChangedCb      on_page_changed;
    // Fired after a successful Ctrl+wheel zoom so the owner can persist it.
    PdfCanvas::ZoomChangedCb      on_zoom_changed;
    // Fired at the entry of the render-completion arm (#57).
    PdfCanvas::CompletionArrivedCb on_completion_arrived;

    // --- #55: the continuous strip ---
    // The canvas shows the strip. PdfCanvas::layout() derives the layout from
    // this and dual_page; only switch_layout writes it.
    bool                          strip = false;
    // #167: 2 while the strip is laid out in two columns, else 1. Written only by
    // switch_layout, with `strip`.
    int                           strip_columns = 1;
    // The strip's viewport model: layout, scroll, pan, current page, scrollbar.
    StripViewport                 strip_view;
    // The strip's rendered pages and their render state.
    PageBitmapSet                 strip_set;
    // A scrollbar thumb drag is in progress (live), and a re-layout or layout
    // switch has ended it logically (dead): the queued track messages are then
    // ignored until SB_ENDSCROLL (spec 4.5). Set by strip_on_vscroll and
    // strip_end_thumb_drag, cleared by SB_ENDSCROLL.
    bool                          thumb_drag_live = false;
    bool                          thumb_drag_dead = false;
};

// (#53, spec 3.4) A page bitmap's extent in the view frame, in its own pixels:
// GetSize() swapped at 90 and 270. Every reader that places, measures or scales
// against a drawn page asks this, never GetSize() itself.
inline D2D1_SIZE_F view_px(ID2D1Bitmap& bm, litepdf::core::Rotation r) noexcept {
    const D2D1_SIZE_F px = bm.GetSize();
    const litepdf::core::ViewSize v = litepdf::core::view_size(px.width, px.height, r);
    return D2D1::SizeF(v.w, v.h);
}

// The pure transform's affine as a Direct2D matrix: the two share the layout and
// the row-vector convention.
inline D2D1_MATRIX_3X2_F to_d2d(const litepdf::core::Affine& a) noexcept {
    return D2D1::Matrix3x2F(a.m11, a.m12, a.m21, a.m22, a.dx, a.dy);
}

}  // namespace litepdf::ui
