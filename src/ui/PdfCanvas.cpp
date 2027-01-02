// LitePDF — ui::PdfCanvas: child HWND with a Direct2D render target.
#include "ui/PdfCanvas.hpp"

#include "MainMenu.rc.h"
#include "core/DocumentView.hpp"
#include "core/EscrowContext.hpp"
#include "core/SelectionRange.hpp"
#include "ui/ColdStartTimer.hpp"
#include "ui/Clipboard.hpp"
#include "ui/PdfCanvasImpl.hpp"
#include "ui/PdfCanvasLayout.hpp"
#include "ui/detail/ExtractionDrain.hpp"
#include "ui/detail/HitOverlay.hpp"
#include "ui/detail/ViewportMath.hpp"
#include "ui/detail/SelectionDrag.hpp"
#include "ui/detail/StripOverlay.hpp"

#include <d2d1.h>
#include <d2d1_1.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#pragma comment(lib, "d2d1.lib")

// Forward-decl MuPDF APIs we need on the UI thread so we don't have to
// pull <mupdf/fitz.h> into this translation unit. fz_context / fz_pixmap
// are already forward-declared via core/DocumentView.hpp.
extern "C" {
    int  fz_pixmap_width(fz_context*, fz_pixmap*);
    int  fz_pixmap_height(fz_context*, fz_pixmap*);
    int  fz_pixmap_stride(fz_context*, fz_pixmap*);
    unsigned char* fz_pixmap_samples(fz_context*, fz_pixmap*);
    void fz_drop_pixmap(fz_context*, fz_pixmap*);
}

using Microsoft::WRL::ComPtr;

namespace {
constexpr wchar_t kCanvasClassName[] = L"LitePDFPdfCanvas";
std::once_flag g_class_registered;

// #168: `page`'s part of `sel`, from that page's handle, through the range
// builder (span_ends, then materialize_span); an empty span when the page has no
// part (D3), or no text where its part needs the page's own range.
litepdf::core::PageSpan page_span(const litepdf::core::TextSelection& sel, int page,
                                  const litepdf::core::Document::TextPage& text,
                                  bool with_text) {
    litepdf::core::SpanEnds ends;
    if (!litepdf::core::span_ends(sel, page, text, ends)) return {};
    return litepdf::core::materialize_span(text, ends, sel.mode, with_text);
}

// PR-A1 placement/pan math. These are the ONLY places the canvas converts
// between bitmap pixels, canvas DIPs and PDF points -- see ViewportMath.hpp
// for the unit contract.
using litepdf::ui::bitmap_px_to_dip;
using litepdf::ui::clamp_pan;
using litepdf::ui::pdf_point_to_dip;
using litepdf::ui::place_bitmap;
using litepdf::ui::Placement;
using litepdf::ui::accept_completion;
using litepdf::ui::Slot;
using litepdf::ui::apply_wheel;
using litepdf::ui::consume_notches;
using litepdf::ui::Flip;
using litepdf::ui::wheel_step_dip;
using litepdf::ui::WheelResult;
using litepdf::ui::HWheelSource;
using litepdf::ui::rightward_delta;
using litepdf::ui::canvas_dip_to_page_point;
using litepdf::ui::ClickCounter;
using litepdf::ui::client_px_to_dip;
using litepdf::ui::Gesture;
using litepdf::ui::GestureState;
using litepdf::ui::MouseButton;
using litepdf::ui::PointerMetrics;
using litepdf::ui::ReleaseAction;
using litepdf::ui::canvas_cursor;
using litepdf::ui::CanvasCursor;
using litepdf::ui::content_overflows;
using litepdf::ui::PanStep;

// Per-monitor, not system: the process is PerMonitorV2 (resources/manifest.xml),
// so a window on a second display reports mouse positions in THAT monitor's
// pixels while GetSystemMetrics keeps answering in the primary's. Comparing the
// two turns hand wander into a drag, or degrades a triple click to a double, by
// the ratio of the two scale factors.
PointerMetrics pointer_metrics(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    PointerMetrics m;
    m.drag_cx   = GetSystemMetricsForDpi(SM_CXDRAG, dpi);
    m.drag_cy   = GetSystemMetricsForDpi(SM_CYDRAG, dpi);
    m.dblclk_cx = GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi);
    m.dblclk_cy = GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi);
    m.dblclk_ms = GetDoubleClickTime();   // a time, not a distance: DPI-free
    return m;
}

// Axis-aligned bounds of a page-space quad, in canvas DIPs. Serves both
// Document::PageHit and core::Quad, which share their corner field names.
template <class QuadT>
D2D1_RECT_F quad_bounds_dip(const QuadT& q, float ox, float oy, float zoom_pct) {
    const float min_x = std::min({ q.ul_x, q.ur_x, q.ll_x, q.lr_x });
    const float max_x = std::max({ q.ul_x, q.ur_x, q.ll_x, q.lr_x });
    const float min_y = std::min({ q.ul_y, q.ur_y, q.ll_y, q.lr_y });
    const float max_y = std::max({ q.ul_y, q.ur_y, q.ll_y, q.lr_y });
    return D2D1::RectF(ox + pdf_point_to_dip(min_x, zoom_pct),
                       oy + pdf_point_to_dip(min_y, zoom_pct),
                       ox + pdf_point_to_dip(max_x, zoom_pct),
                       oy + pdf_point_to_dip(max_y, zoom_pct));
}
}  // namespace

namespace litepdf::ui {

// Heap payload riding the completion message's LPARAM: the escrow ctx
// (clone of the worker ctx) plus the identity of the render that produced
// it. Allocated on the worker thread, freed on the UI thread in the
// WM_USER_RENDER_DONE[_RIGHT] handler. wParam still carries the fz_pixmap*
// directly. A failed render has no pixmap, so its meta has an empty escrow.
//
// epoch  which VIEW (bumped by set_view)          -> is this the current tab?
// page   which PAGE was rendered                  -> has the user paged away?
// slot   which HALF of a spread                   -> see CompletionMath.hpp
// seq    which SUBMISSION BATCH (both halves of a spread share one) -> may
//        this completion consume the pending page anchor?
namespace {
struct RenderMeta {
    litepdf::core::EscrowContext escrow;
    std::uint64_t     epoch = 0;
    int               page  = 0;
    litepdf::ui::Slot slot  = litepdf::ui::Slot::Left;
    std::uint64_t     seq   = 0;
};

// Internal helper: shared escrow + Post logic for both the LEFT/single
// slot (msg = WM_USER_RENDER_DONE) and the RIGHT slot (msg =
// WM_USER_RENDER_DONE_RIGHT). Refcount discipline is identical for both;
// only the message ID and the recorded slot change.
bool post_render_done_impl(HWND target, UINT msg, litepdf::ui::Slot slot,
                           fz_pixmap* pix, fz_context* worker_ctx,
                           std::uint64_t epoch, int page, std::uint64_t seq) {
    if (!pix) {
        // Nothing to escrow, but the handler needs to know whose failure this is
        // (#198). When the meta cannot be allocated the message still goes out
        // without one: it answers a pending wheel flip.
        auto* meta = new (std::nothrow) RenderMeta{};
        if (meta) {
            meta->epoch = epoch;
            meta->page  = page;
            meta->slot  = slot;
            meta->seq   = seq;
        }
        if (!PostMessageW(target, msg,
                          reinterpret_cast<WPARAM>(nullptr),
                          reinterpret_cast<LPARAM>(meta))) {
            delete meta;
            return false;
        }
        return true;
    }
    // The escrow keeps the Document's lock table AND the root context its family
    // was cloned from alive as well as cloning the context, so the UI thread can
    // drop this pixmap even if the tab closes before the message is handled: the
    // drop locks through that table, and MuPDF frees the family's colour profiles
    // through that root (#61).
    litepdf::core::EscrowContext escrow =
        litepdf::core::EscrowContext::clone_from(worker_ctx);
    if (!escrow.valid()) {
        fz_drop_pixmap(worker_ctx, pix);
        return false;
    }
    // Allocate BEFORE moving the escrow in, so the failure path still owns it.
    auto* meta = new (std::nothrow) RenderMeta{};
    if (!meta) {
        fz_drop_pixmap(escrow.get(), pix);
        return false;   // `escrow` drops its context, then the table
    }
    meta->escrow = std::move(escrow);
    meta->epoch  = epoch;
    meta->page   = page;
    meta->slot   = slot;
    meta->seq    = seq;
    if (!PostMessageW(target, msg,
                      reinterpret_cast<WPARAM>(pix),
                      reinterpret_cast<LPARAM>(meta))) {
        fz_drop_pixmap(meta->escrow.get(), pix);
        delete meta;
        return false;
    }
    // A post that SUCCEEDS but is never dispatched leaks `meta`, its pixmap and
    // the escrow's hold on the lock table and root context: once the window is
    // destroyed, what is still queued for it is never delivered. Accepted,
    // deliberately (#74). The canvas HWND is created once and survives every tab
    // CLOSE; it dies only at process exit, as a child in the main window's
    // DestroyWindow cascade, while every tab and its RenderEngine workers are
    // still alive. The OS reclaims what is left then -- the same stance
    // MainWindow states for its own queued WM_USER_OPEN_OK /
    // WM_USER_PASSWORD_PROMPT payloads. Draining the queue in WM_DESTROY would
    // not close it: those workers can post again after the drain, until tabs_
    // joins them in ~MainWindow. Those later posts fail against the dead HWND
    // and are freed by the branch above, which is why it is not dead code.
    return true;
}

// (#98) Heap payload of WM_USER_TEXT_READY. The handle owns its own MuPDF
// escrow, so unlike RenderMeta there is nothing else to carry. epoch is the
// same VIEW key RenderMeta has; the page lives inside the handle.
struct TextMeta {
    litepdf::core::Document::TextPage text;
    std::uint64_t                     epoch = 0;
};
}  // namespace

bool PdfCanvas::post_text_ready(HWND target,
                                litepdf::core::Document::TextPage text,
                                std::uint64_t epoch) {
    auto* meta = new (std::nothrow) TextMeta{std::move(text), epoch};
    if (!meta) return false;   // `text` is destroyed with the parameter
    if (!PostMessageW(target, WM_USER_TEXT_READY, 0,
                      reinterpret_cast<LPARAM>(meta))) {
        // Runs at process exit, after the canvas HWND has died. The delete
        // destroys the handle, which releases its own escrow.
        delete meta;
        return false;
    }
    // A post that succeeds but is never dispatched leaks `meta`: see the #74
    // paragraph in post_render_done_impl.
    return true;
}

bool PdfCanvas::post_render_done(HWND target,
                                 fz_pixmap* pix,
                                 fz_context* worker_ctx,
                                 std::uint64_t epoch,
                                 int page,
                                 std::uint64_t seq) {
    return post_render_done_impl(target, WM_USER_RENDER_DONE, Slot::Left,
                                 pix, worker_ctx, epoch, page, seq);
}

bool PdfCanvas::post_render_done_right(HWND target,
                                       fz_pixmap* pix,
                                       fz_context* worker_ctx,
                                       std::uint64_t epoch,
                                       int page,
                                       std::uint64_t seq) {
    return post_render_done_impl(target, WM_USER_RENDER_DONE_RIGHT, Slot::Right,
                                 pix, worker_ctx, epoch, page, seq);
}

void PdfCanvas::set_view(litepdf::core::DocumentView* view) {
    // #52: end any gesture FIRST, before `view` replaces impl_->view. On the tab
    // close path the outgoing view has already been destroyed by TabList::remove,
    // which is why cancel_gesture never touches it.
    cancel_gesture();
    // #55, spec 3.4: in the strip, the same view keeps everything -- no epoch
    // bump, no reset (a same-index tab switch). Another view cancels the strip's
    // requests (flag store) and forgets its pages and position; the incoming
    // tab's position comes with its TabSwitch kick (spec 7.4).
    if (layout() == LayoutKind::Strip) {
        if (view == impl_->view) return;
        impl_->strip_set.clear();
        impl_->strip_view.reset();
        // spec 4.5: a tab switch during a thumb drag counts as a re-layout.
        strip_end_thumb_drag();
    }
    // Per-render escrow (see PdfCanvas::post_render_done) is now the
    // lifetime mechanism for in-flight pixmaps — a canvas-level
    // orphan_ctx clone is no longer needed. The canvas just repoints
    // its view reference; the old view's pending pixmaps carry their
    // own escrow ctx and drop correctly regardless of this swap.
    // Choosing the tab already shown lands here too, and is no switch.
    if (view != impl_->view) impl_->held_page.reset();
    impl_->view = view;
    // (#276) The outgoing tab's page stays on screen until the incoming one lands.
    // In a spread whose direction differs it would jump to the other side first, so
    // it goes now. The outgoing view may be destroyed: its direction is the copy.
    const bool right_to_left = view && view->right_to_left();
    if (impl_->dual_page && right_to_left != impl_->view_right_to_left) {
        impl_->current_bitmap.Reset();
    }
    impl_->view_right_to_left = right_to_left;
    // Bump the render epoch on every view swap so any render still in
    // flight for the previous view is recognised as stale at completion
    // and dropped instead of painted over the new view (issue #35).
    ++impl_->view_epoch;
    // (#167) Texts and drops still queued for this view are now ignored, so its
    // pages must not stay pending. The incoming view only: the outgoing one may
    // be destroyed.
    if (view) view->forget_row_text_requests();
    // The RIGHT slot must be dropped on EVERY swap, not only the null one.
    // set_dual_page returns early when the flag already matches, so switching
    // between two tabs that are both in spread mode never cleared it and the
    // outgoing document's right page stayed on screen until a fresh right
    // completion landed.
    impl_->right_bitmap.Reset();
    // New view, new epoch: an anchor installed for the outgoing document
    // describes a page that is no longer on screen.
    impl_->anchor.clear();
    impl_->wheel_flip_seq = 0;
    if (!view) {
        // No active view — whatever bitmap is on screen is tied to a
        // ctx that will soon be gone. Discard so the next paint shows
        // the cleared background.
        impl_->current_bitmap.Reset();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // T7: tab-switch fire-point. The new tab's DocumentView already has
    // its own current_page_ (carried across switches) — broadcast it so
    // a per-tab listener (T8 will wire ThumbnailPane here) shows the
    // correct highlight immediately rather than waiting for the next
    // page-change event. The listener is responsible for no-op'ing if
    // the value matches what it already has.
    if (impl_->on_page_changed) {
        impl_->on_page_changed(view->current_page());
    }
}

std::uint64_t PdfCanvas::render_epoch() const noexcept {
    return impl_ ? impl_->view_epoch : 0;
}

std::uint64_t PdfCanvas::next_render_seq() {
    if (!impl_) return 0;
    ++impl_->next_seq;
    // Bind whatever intent is pending to THIS batch. A resubmit that installs
    // no anchor of its own re-stamps an older pending one, which is what
    // carries a navigation forward when a superseding render replaces the one
    // that was going to consume it -- and what makes a failed render recover,
    // since the retry re-issues the batch.
    impl_->anchor.stamp(impl_->next_seq);
    return impl_->next_seq;
}

void PdfCanvas::apply_viewport() {
    if (!impl_ || !impl_->view || !hwnd_) return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float dpi_f = static_cast<float>(GetDpiForWindow(hwnd_));
    const float cw_px = static_cast<float>(rc.right - rc.left);
    const float ch_px = static_cast<float>(rc.bottom - rc.top);

    // #167 spec 4.6: the two-column strip fits the half slot, and the fit reads
    // the current page's row partner. No snap and no bitmap reset: the strip's
    // current page may be a right page, and its slots are its own.
    if (impl_->strip && impl_->strip_columns == 2) {
        const int total = impl_->view->page_count();
        const int cur   = impl_->view->current_page();
        const int left  = dual_page_compute_left(cur, total);
        const int right = dual_page_compute_right(left, total);
        const int pair  = cur == left ? right : left;   // -1 for a row of one
        const float gutter_px = 8.0f * dpi_f / 96.0f;
        const float slot_px   = std::max(0.0f, (cw_px - gutter_px) * 0.5f);
        impl_->view->set_viewport(slot_px, ch_px, dpi_f, pair);
        return;
    }
    if (!impl_->dual_page) {
        impl_->view->set_viewport(cw_px, ch_px, dpi_f);
        return;
    }
    // Do NOT assume the caller already snapped current_page to the pair's LEFT
    // page. DocumentView derives the fit from current_page and treats pair_page
    // as the other half, so if current_page were the RIGHT page the left page's
    // size would never enter the fit and its slot could overflow. Re-snap here,
    // the same defensive move navigate_to_page's dual branch already makes.
    const int total = impl_->view->page_count();
    const int left  = dual_page_compute_left(impl_->view->current_page(), total);
    if (left != impl_->view->current_page()) {
        // Route through change_current_page so the observer fires for any
        // caller that reaches here without a canonical current_page. No
        // anchor -- this is a snap, and change_current_page leaves the
        // pending one untouched.
        change_current_page(left);
    }
    const int right = dual_page_compute_right(left, total);
    // A pair with no right page gets no right completion to replace this bitmap
    // (#191): it would stay on screen and in the extent the pan is clamped to.
    if (right < 0) impl_->right_bitmap.Reset();
    const float gutter_px = 8.0f * dpi_f / 96.0f;   // matches the 8 DIP gutter
    const float slot_px   = std::max(0.0f, (cw_px - gutter_px) * 0.5f);
    impl_->view->set_viewport(slot_px, ch_px, dpi_f, right);
}

void PdfCanvas::set_on_page_changed(PageChangedCb cb) {
    if (!impl_) return;
    impl_->on_page_changed = std::move(cb);
}

void PdfCanvas::set_on_zoom_changed(ZoomChangedCb cb) {
    if (!impl_) return;
    impl_->on_zoom_changed = std::move(cb);
}

void PdfCanvas::set_on_completion_arrived(CompletionArrivedCb cb) {
    if (!impl_) return;
    impl_->on_completion_arrived = std::move(cb);
}

bool PdfCanvas::change_current_page(int idx) {
    if (!impl_ || !impl_->view) return false;
    const bool changed = impl_->view->set_current_page(idx);
    if (changed) {
        // A selection is bound to one page (spec §1). A drag that outlived its
        // page would extend the old page's text with the new page's geometry.
        cancel_gesture();
        if (impl_->on_page_changed) {
            impl_->on_page_changed(impl_->view->current_page());
        }
    }
    return changed;
}

void PdfCanvas::set_pending_anchor(PageAnchor anchor) {
    if (!impl_) return;
    // Any anchor that names a place moves the reader from where the strip carried
    // them in (#217), even one that keeps the page held.
    if (anchor.kind != PageAnchor::Kind::None) impl_->held_place.reset();
    if (anchor.kind == PageAnchor::Kind::Hit && impl_->dual_page && !impl_->strip) {
        // A hit in a spread names its page, which the pan cannot: either page of
        // the pair reaches the same pan. The carry out then agrees with where the
        // reader was sent (#214). scroll_into_view has made the hit's pair current.
        impl_->held_page = static_cast<int>(anchor.target.page);
    } else if (anchor.kind != PageAnchor::Kind::None) {
        impl_->held_page.reset();
    }
    impl_->anchor.install(std::move(anchor));
}

void PdfCanvas::rotate(bool cw) {
    if (!impl_ || !impl_->view) return;
    if (cw) {
        impl_->view->rotate_cw();
    } else {
        impl_->view->rotate_ccw();
    }
    // A drag's placement belongs to the unturned page.
    cancel_gesture();
    if (impl_->strip) {
        // The Rotate kick that follows builds the layout from the turned sizes
        // and navigates to the current page. No held page to clear: its writers
        // are spread-only, and entering the strip resets it through
        // set_dual_page(false), so it is never set while the strip is shown.
        impl_->strip_view.reset();
    } else {
        // The Top anchor resets pan_y only and apply_anchor keeps a clamped
        // pan_x, so pan_x = 0 is what returns a horizontally panned reader to
        // the edge reading starts from: the left, or the right in a spread read
        // right to left (#276). The anchor clears held_place and held_page, and
        // re-places the page after a fit-mode re-render at the new scale.
        impl_->pan_x = 0.0f;
        impl_->pan_y = 0.0f;
        set_pending_anchor(PageAnchor::top());
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::set_right_to_left(bool on) {
    if (!impl_ || !impl_->view || impl_->view->right_to_left() == on) return;
    // A drag's placement belongs to the side its page was on.
    cancel_gesture();
    impl_->view->set_right_to_left(on);
    impl_->view_right_to_left = on;
    // Nothing is rendered again and no pan changes: both layouts measure it from
    // where reading starts, so the same pages stay on screen, mirrored.
    impl_->strip_view.set_right_to_left(on);
    strip_after_change();   // a no-op outside the strip
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool PdfCanvas::spread_mirrored() const noexcept {
    return impl_ && impl_->dual_page && impl_->view && impl_->view->right_to_left();
}

PdfCanvas::Pan PdfCanvas::pan() const {
    if (!impl_) return { 0.0f, 0.0f };
    return { impl_->pan_x, impl_->pan_y };
}

void PdfCanvas::set_pan(float x, float y) {
    if (!impl_) return;
    impl_->pan_x = x;
    impl_->pan_y = y;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::set_hits_source(HitsFn fn) {
    if (!impl_) return;
    impl_->hits_fn = std::move(fn);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::set_current_hit(std::optional<litepdf::core::SearchSession::Hit> h) {
    if (!impl_) return;
    impl_->current_hit = std::move(h);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::on_search_hits_changed() {
    if (!impl_ || !hwnd_) return;
    // No render target (not painted yet, discarded, or the last on_paint could
    // not create one): painted_hits says nothing about the screen. Invalidate
    // as before #135 -- each paint retries create_render_target.
    if (!impl_->rt) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    // Each repaint blocks the UI thread in EndDraw until the next vsync, and a
    // scan reports every page it finishes -- one repaint each kept the UI
    // thread in EndDraw most of the time and queued input behind it (#135).
    if (same_overlay(overlay_hits(), impl_->painted_hits)) return;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::set_invert_chrome(bool on) {
    if (!impl_ || impl_->invert_chrome == on) return;
    impl_->invert_chrome = on;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::set_dual_page(bool on) {
    if (!impl_ || impl_->dual_page == on) return;
    // #52: a live selection drag cannot survive a switch to the spread layout.
    // It would keep extending with single-page geometry while the canvas paints
    // the spread, and commit a selection nothing draws but Ctrl+C still copies
    // -- the state on_left_button_down refuses to create (spec §1). The page
    // snap that follows in MainWindow does not reliably cancel it: MainWindow
    // always calls change_current_page, but that function cancels only when
    // the page actually changes, and a page that is already a spread's left
    // page does not.
    cancel_gesture();
    impl_->dual_page = on;
    // Always discard the right bitmap on toggle: when going dual→single
    // there is no right slot, and when going single→dual the right slot
    // must be repopulated by the next WM_USER_RENDER_DONE_RIGHT — until
    // it lands, paint a blank placeholder. Drop pan too; the page-pair
    // origin computed by on_paint is different from the single-page
    // origin and a stale pan would push content off-canvas.
    impl_->right_bitmap.Reset();
    impl_->pan_x = 0.0f;
    impl_->pan_y = 0.0f;
    impl_->held_page.reset();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool PdfCanvas::dual_page() const noexcept {
    return impl_ && impl_->dual_page;
}

void PdfCanvas::scroll_into_view(const litepdf::core::SearchSession::Hit& h) {
    if (!impl_ || !impl_->view || !hwnd_) return;

    // #55, spec 6.3: the strip places the hit in document coordinates at once,
    // so there is nothing for a completion to correct and no PageAnchor. The
    // caller's Navigate kick only reschedules.
    if (layout() == LayoutKind::Strip) {
        // In the view frame (#53): the strip lays out the turned sizes.
        const auto& sizes = impl_->view->page_sizes();
        const litepdf::core::PageSize size =
            h.page < sizes.size() ? sizes[h.page] : litepdf::core::PageSize{0, 0};
        const litepdf::core::Rotation rot = view_rotation();
        const float q_min_y_pt = hit_top_pt(h, rot, size.width_pt, size.height_pt);
        const float q_max_y_pt = hit_bottom_pt(h, rot, size.width_pt, size.height_pt);
        impl_->strip_view.scroll_hit_into_view(
            static_cast<int>(h.page), static_cast<double>(q_min_y_pt),
            static_cast<double>(q_max_y_pt),
            static_cast<double>(hit_left_pt(h, rot, size.width_pt, size.height_pt)),
            static_cast<double>(hit_right_pt(h, rot, size.width_pt, size.height_pt)));
        strip_after_change();
        return;
    }

    // In a spread both pages are one position (#191): the current page stays the
    // pair's left page, so a hit on the right page moves nothing. Taking the right
    // page here would be snapped back by the kick that follows, which fired the
    // observer twice and made every find on that page look like a page move.
    const int  target_pg  = static_cast<int>(h.page);
    const int  total      = impl_->view->page_count();
    const int  view_pg    = canonical_page(target_pg, total, impl_->dual_page);
    const bool page_moved =
        view_pg != canonical_page(impl_->view->current_page(), total, impl_->dual_page);
    change_current_page(view_pg);

    // A bitmap from a previous view, or from a previous PAGE, is not evidence
    // about this one. Neither set_view (on a non-null swap) nor
    // navigate_to_page's single-page branch drops current_bitmap, so the canvas
    // can be holding the outgoing document's page after a cross-tab jump, or the
    // outgoing PAGE of this document between a page turn and its completion.
    // Measuring the wanted quad against either can report "already visible" for a
    // hit that is off screen -- and with the conditional install below, that
    // verdict is final: no anchor is left for the completion to correct.
    float page_h = 0.0f;
    if (page_moved || !impl_->rt || !shown_page_height(target_pg, page_h)) {
        // The hit is on a different page, we have nothing rendered, or what we
        // have belongs to another document. In every case the incoming pixmap is
        // the only thing that can place this hit -- a scroll computed from the
        // bitmap on screen would be exactly the stale estimate spec 3.4 is
        // about. Anchor it and let the completion do the work.
        set_pending_anchor(PageAnchor::hit(h));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    const D2D1_SIZE_F vp  = impl_->rt->GetSize();
    // The page as drawn, which a zoom's render may not have replaced yet (#195).
    const float       pct = shown_page_pct(target_pg);
    // drawn_zoom_pct returns zoom_pct() itself for a bitmap at the current scale.
    const bool        drawn_at_zoom = pct == impl_->view->zoom_pct();

    // The quad as drawn, turned with its page (#53). A page with no size most
    // likely failed to render; if it did render, its hit is misplaced at 180 and
    // 270 degrees only, which is accepted.
    const litepdf::core::PageSize size =
        impl_->view->known_page_size(target_pg).value_or(litepdf::core::PageSize{0, 0});
    const litepdf::core::Rotation rot = view_rotation();
    const float q_min_y_pt = hit_top_pt(h, rot, size.width_pt, size.height_pt);
    const float q_max_y_pt = hit_bottom_pt(h, rot, size.width_pt, size.height_pt);

    // Already visible? Measure against the SAME origin the paint path uses.
    const float origin_y  = page_origin_y(page_h, vp.height) + impl_->pan_y;
    const float q_top_dip = origin_y + pdf_point_to_dip(q_min_y_pt, pct);
    const float q_bot_dip = origin_y + pdf_point_to_dip(q_max_y_pt, pct);
    const bool visible = quad_fully_visible(q_top_dip, q_bot_dip, vp.height);
    if (visible && !drawn_at_zoom) {
        // Visible on a page still drawn at an older zoom (#195): the render at
        // the new zoom moves the hit, and a None anchor would keep the pan and
        // leave it wherever that puts it, off screen after a zoom in. Nothing
        // moves now; the completion places the hit.
        set_pending_anchor(PageAnchor::hit(h));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (visible) {
        // Visible on the page already showing: DO NOT anchor. The header
        // contract is "If already visible, no scroll -- only the invalidate",
        // and MainWindow kicks a render after every find, so an anchor here
        // would re-centre the view on each F3 through hits that are all on
        // screen together. An older find's Hit that has not landed yet goes too:
        // the kick would carry it forward and scroll this hit away.
        set_pending_anchor(PageAnchor::none());
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Same page, off screen: scroll now AND anchor. The scroll is computed from
    // the bitmap on screen; the anchor exists so a render that changes the page
    // under us -- a zoom's, at another scale (#195) -- still lands the hit
    // correctly.
    set_pending_anchor(PageAnchor::hit(h));
    impl_->pan_y = pan_y_for_hit(h);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool PdfCanvas::own_bitmap() const {
    return impl_ && impl_->view && impl_->current_bitmap && !bitmap_is_stale();
}

bool PdfCanvas::own_right_bitmap() const {
    if (!impl_ || !impl_->view || !impl_->right_bitmap) return false;
    const int total = impl_->view->page_count();
    const int left  = dual_page_compute_left(impl_->view->current_page(), total);
    const int right = dual_page_compute_right(left, total);
    return right >= 0 && impl_->right_bitmap_epoch == impl_->view_epoch
        && impl_->right_bitmap_page == right;
}

bool PdfCanvas::right_half_answered() const {
    if (!impl_ || !impl_->view) return false;
    const int total = impl_->view->page_count();
    const int left  = dual_page_compute_left(impl_->view->current_page(), total);
    return dual_page_compute_right(left, total) < 0
        || (own_right_bitmap() && impl_->right_bitmap_seq == impl_->next_seq)
        || impl_->right_failed_seq == impl_->next_seq;
}

bool PdfCanvas::spread_landed() const {
    if (!impl_ || !impl_->view) return false;
    const int total = impl_->view->page_count();
    const int left  = dual_page_compute_left(impl_->view->current_page(), total);
    return spread_pair_landed(own_bitmap(), dual_page_compute_right(left, total),
                              own_right_bitmap()
                                  || impl_->right_failed_seq == impl_->next_seq);
}

bool PdfCanvas::newest_batch_failed() const {
    if (!impl_ || !impl_->view) return false;
    // 0 is "none" for both, before the first batch.
    if (impl_->next_seq == 0 || impl_->left_failed_seq != impl_->next_seq) return false;
    if (!impl_->dual_page) return true;
    const int total = impl_->view->page_count();
    const int left  = dual_page_compute_left(impl_->view->current_page(), total);
    return dual_page_compute_right(left, total) < 0
        || impl_->right_failed_seq == impl_->next_seq;
}

ID2D1Bitmap* PdfCanvas::shown_bitmap(int page) const {
    if (!impl_ || !impl_->view) return nullptr;
    if (!impl_->dual_page) {
        return page == impl_->view->current_page() && own_bitmap()
            ? impl_->current_bitmap.Get() : nullptr;
    }
    const std::optional<Slot> slot = spread_slot_of(
        page, impl_->view->current_page(), impl_->view->page_count());
    if (slot == Slot::Left && own_bitmap()) return impl_->current_bitmap.Get();
    if (slot == Slot::Right && own_right_bitmap()) return impl_->right_bitmap.Get();
    return nullptr;
}

bool PdfCanvas::shown_page_height(int page, float& out) const {
    if (!hwnd_) return false;
    ID2D1Bitmap* const bm = shown_bitmap(page);
    if (!bm) return false;
    out = bitmap_px_to_dip(view_px(*bm, view_rotation()).height,
                           static_cast<float>(GetDpiForWindow(hwnd_)));
    return true;
}

float PdfCanvas::shown_page_pct(int page) const {
    if (!impl_ || !impl_->view) return 1.0f;
    const float pct = impl_->view->zoom_pct();
    // The strip places its pages from its own layout, whatever a paged slot
    // may still hold. (A strip press or drag maps at the layout's own zoom
    // instead, #168 D10.)
    if (layout() == LayoutKind::Strip) return pct;
    ID2D1Bitmap* const bm = hwnd_ ? shown_bitmap(page) : nullptr;
    if (!bm) return pct;
    // The fit's own cache, so a paint asks no more of MuPDF than content_extent.
    const auto size = impl_->view->known_page_size(page);
    if (!size) return pct;
    // Both in the view frame: known_page_size reports the turned size (#53).
    const D2D1_SIZE_F px = view_px(*bm, view_rotation());   // PIXELS
    return drawn_zoom_pct(px.width, px.height, size->width_pt, size->height_pt,
                          impl_->view->render_scale(), pct,
                          static_cast<float>(GetDpiForWindow(hwnd_)));
}

bool PdfCanvas::single_page_placement(Placement& out) const {
    if (!impl_ || !impl_->rt || !impl_->current_bitmap || !hwnd_) return false;
    const D2D1_SIZE_F src_px =
        view_px(*impl_->current_bitmap.Get(), view_rotation());   // PIXELS
    const D2D1_SIZE_F vp     = impl_->rt->GetSize();              // DIPs
    const float rt_dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    out = place_bitmap(bitmap_px_to_dip(src_px.width,  rt_dpi),
                       bitmap_px_to_dip(src_px.height, rt_dpi),
                       vp.width, vp.height, impl_->pan_x, impl_->pan_y);
    return true;
}

litepdf::core::Rotation PdfCanvas::view_rotation() const noexcept {
    return impl_ && impl_->view ? impl_->view->rotation() : litepdf::core::Rotation{0};
}

std::vector<litepdf::core::SearchSession::Hit> PdfCanvas::overlay_hits() const {
    // The strip (#55, spec 7.1): the hits of every visible page. They are placed
    // from the pages' rects, so they need no bitmap (only the brushes, which a
    // render target brings, and the hits source).
    if (layout() == LayoutKind::Strip) {
        if (!strip_active() || !impl_->hits_fn
            || !impl_->brush_hit_other_fill || !impl_->brush_hit_current_fill) {
            return {};
        }
        return strip_overlay_hits(impl_->strip_view.visible(), impl_->hits_fn);
    }
    if (!impl_ || !impl_->view || !impl_->rt || !impl_->hits_fn
        || !impl_->brush_hit_other_fill || !impl_->brush_hit_current_fill) {
        return {};
    }
    // Only over THIS view's bitmap of THIS page (spec §4.4). In a spread that
    // holds per slot (#191): each half lands on its own, and until then a slot can
    // be blank or still show the outgoing page.
    if (impl_->dual_page) {
        const int total = impl_->view->page_count();
        const int left  = dual_page_compute_left(impl_->view->current_page(), total);
        const int right = dual_page_compute_right(left, total);
        return strip_overlay_hits(
            spread_overlay_range(left, right, own_bitmap(), own_right_bitmap()),
            impl_->hits_fn);
    }
    if (!own_bitmap()) return {};
    return impl_->hits_fn(static_cast<std::size_t>(impl_->view->current_page()));
}

void PdfCanvas::paint_hit(const litepdf::core::SearchSession::Hit& hit,
                          float ox, float oy, float pct) {
    const auto& q = hit.geom;
    const D2D1_RECT_F r = quad_bounds_dip(q, ox, oy, pct);

    const bool is_current =
        impl_->current_hit.has_value()
        && impl_->current_hit->page == hit.page
        && impl_->current_hit->geom.ul_x == q.ul_x
        && impl_->current_hit->geom.ul_y == q.ul_y
        && impl_->current_hit->geom.lr_x == q.lr_x
        && impl_->current_hit->geom.lr_y == q.lr_y;

    if (is_current) {
        impl_->rt->FillRectangle(r, impl_->brush_hit_current_fill.Get());
        if (impl_->brush_hit_current_stroke) {
            impl_->rt->DrawRectangle(
                r, impl_->brush_hit_current_stroke.Get(), 1.0f);
        }
    } else {
        impl_->rt->FillRectangle(r, impl_->brush_hit_other_fill.Get());
    }
}

void PdfCanvas::paint_selection_quads(const litepdf::core::PageSpan& span,
                                      float ox, float oy, float pct) {
    if (!impl_->brush_selection_fill) return;
    for (const auto& q : span.quads) {
        impl_->rt->FillRectangle(quad_bounds_dip(q, ox, oy, pct),
                                 impl_->brush_selection_fill.Get());
    }
}

const litepdf::core::TextSelection* PdfCanvas::painted_selection() const noexcept {
    if (!impl_) return nullptr;
    if (impl_->live_selection) return &*impl_->live_selection;
    if (!impl_->view) return nullptr;
    const auto& committed = impl_->view->selection();
    return committed ? &*committed : nullptr;
}

bool PdfCanvas::can_select_all() const {
    // #258 D3: in the strip, Select All selects the whole document (built from
    // the derived or pinned current page), under the same gesture rule as below.
    // strip_active() also means laid out, so page_count() > 0 there.
    if (layout() == LayoutKind::Strip) {
        if (!strip_active()) return false;
    } else if (!impl_ || !impl_->view || impl_->dual_page) {
        return false;
    }
    // A drag owns the selection. A stale one does not -- select_all ends it
    // first, as the next press would. That matters because Edit's
    // WM_INITMENUPOPUP asks this too, and TranslateAcceleratorW sends that
    // message only while no capture is held: any gesture live there is stale,
    // so refusing it would gray Ctrl+A for nothing (#68).
    return impl_->gesture.gesture() == Gesture::None || GetCapture() != hwnd_;
}

void PdfCanvas::select_all() {
    if (!can_select_all()) return;
    cancel_stale_gesture();
    litepdf::core::DocumentView* const view = impl_->view;
    const bool strip = layout() == LayoutKind::Strip;
    const int  page  = view->current_page();

    // #258 D3: the strip selects the document, single page the current page.
    int lo = page;
    int hi = page;
    if (strip) {
        const int count = view->page_count();
        if (count <= 0) return;   // extent.page would be -1
        lo = 0;
        hi = count - 1;
    }
    // D4: a second Ctrl+A over the same range restarts nothing. Keyed on the
    // range, not the flag: single page uses `whole` too, and Ctrl+A on another
    // page must still reselect.
    if (const auto& committed = view->selection();
        committed && committed->whole && committed->lo_page() == lo &&
        committed->hi_page() == hi) {
        return;
    }

    // D6: the current page is built at once. Single page keeps its early return
    // for a page with no text; the strip does not (R8): other pages may hold
    // text, and this page gets an empty span.
    const auto text = view->text_for(page);
    if (!strip) {
        litepdf::core::SelPoint first, last;
        if (!text.full_range(first, last)) return;
    }

    // #168 D13, #258 D2: default points on both ends, which nothing reads; the
    // one span comes from the range builder.
    litepdf::core::TextSelection sel;
    sel.anchor = {lo, {}};
    sel.extent = {hi, {}};
    sel.mode   = litepdf::core::SelectMode::Chars;
    sel.whole  = true;
    std::vector<int> visible;
    try {
        sel.spans[page] = page_span(sel, page, text, true);
        // Before anything is committed, so running out here changes nothing.
        if (strip) visible = strip_visible_pages();
    } catch (const std::bad_alloc&) {
        return;
    }
    view->set_selection(std::move(sel));   // bumps the generation, cancels extraction

    if (strip) {
        try {
            view->start_extraction(page, visible);
        } catch (...) {
            // A throw before the extractor took the work (its discard, or a mutex's
            // std::system_error) would leave an incomplete whole selection nothing
            // extracts. Clearing bumps the generation and cancels what was queued.
            view->clear_selection();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
    // D6/D12: the completion step once, right after the build. A one-page
    // document has nothing to extract, so no "spans landed" message would ever
    // come to clear a text-less selection.
    drain_extraction(*view, nullptr, GetTickCount64());
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool PdfCanvas::on_selection_drained(const std::vector<int>& pages, bool cleared) {
    if (!impl_) return false;
    bool shown = cleared;   // R6: the old highlight must go, wherever its pages are
    if (!shown && impl_->view) {
        if (layout() == LayoutKind::Strip) {
            if (strip_active()) {
                const auto vis = impl_->strip_view.visible();
                shown = std::any_of(pages.begin(), pages.end(),
                                    [&vis](int p) { return vis.contains(p); });
            }
        } else {
            const int current = impl_->view->current_page();
            shown = std::find(pages.begin(), pages.end(), current) != pages.end();
        }
    }
    if (shown && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return shown;
}

std::vector<int> PdfCanvas::strip_visible_pages() const {
    std::vector<int> out;
    if (!strip_active()) return out;
    const auto vis = impl_->strip_view.visible();
    if (vis.empty()) return out;
    out.reserve(static_cast<std::size_t>(vis.last - vis.first + 1));
    for (int p = vis.first; p <= vis.last; ++p) out.push_back(p);
    return out;
}

std::string PdfCanvas::selection_copy_text() const {
    if (!impl_ || !impl_->view) return {};
    // Copy what is painted (#69). While a gesture is live, its extent exists
    // only in the live selection: a double- or triple-click drag committed its
    // press-time word or line, and has outgrown it since. Ctrl+C reaches here
    // with a live selection only for a STALE gesture -- while this window holds
    // the capture, TranslateAcceleratorW sends no WM_COMMAND even for an enabled
    // item (live-probed 2026-09-23).
    if (has_live_selection()) {
        // The live drag's end pages hold quads only (spec §3.4): materialise
        // them with text, from the cache, into a copy. Interior spans already
        // hold their text, so this builds nothing (R1).
        return litepdf::core::join_text(live_with_end_text());
    }
    if (const auto& sel = impl_->view->selection()) return litepdf::core::join_text(*sel);
    return {};
}

std::optional<std::string> PdfCanvas::live_copy_text() const {
    if (!impl_ || !impl_->view || !has_live_selection()) return std::nullopt;
    return litepdf::core::join_text(live_with_end_text());
}

bool PdfCanvas::has_live_selection() const noexcept {
    return impl_ && impl_->live_selection &&
           drag_handle(impl_->live_selection->anchor.page).valid();
}

litepdf::core::SelPoint PdfCanvas::page_point_at(int x_px, int y_px,
                                                 const Placement& page) const {
    const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    return page_point_at_dip(client_px_to_dip(static_cast<float>(x_px), dpi),
                             client_px_to_dip(static_cast<float>(y_px), dpi), page);
}

litepdf::core::SelPoint PdfCanvas::page_point_at_dip(float x_dip, float y_dip,
                                                     const Placement& page) const {
    using litepdf::core::ViewPoint;
    using litepdf::core::ViewRect;
    // (#53, spec 3.5) Back through the page's turn into its local frame, where
    // the page's top-left is (0, 0) and the clamp runs on the unturned extent.
    const litepdf::core::Rotation rot = view_rotation();
    const ViewPoint local = litepdf::core::view_to_local(
        ViewPoint{x_dip, y_dip}, rot, ViewRect{page.x, page.y, page.w, page.h});
    const litepdf::core::ViewSize u = litepdf::core::view_size(page.w, page.h, rot);
    // #168 D10: in the strip, the zoom its layout -- and so strip_drawn_rect --
    // was built at, never a view zoom whose relayout has not run yet.
    float pct = 1.0f;
    if (layout() == LayoutKind::Strip && impl_->strip_view.has_layout()) {
        pct = static_cast<float>(impl_->strip_view.layout().zoom_pct());
    } else if (impl_->view) {
        pct = shown_page_pct(impl_->view->current_page());
    }
    return canvas_dip_to_page_point(local.x, local.y, Placement{0.0f, 0.0f, u.w, u.h}, pct);
}

void PdfCanvas::cancel_gesture() {
    if (!impl_) return;
    // First, before the early return: a step's guards may already have ended
    // the gesture, and the timer must still die.
    stop_auto_scroll();
    // End the gesture BEFORE releasing: ReleaseCapture re-enters this function
    // through WM_CAPTURECHANGED, which must find nothing left to cancel.
    if (impl_->gesture.abort() == Gesture::None) return;
    impl_->live_selection.reset();
    impl_->drag = Impl::DragText{};
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool PdfCanvas::cancel_stale_gesture() {
    // A gesture that is live while this window does NOT hold the capture is
    // stale: SetCapture did not take (the capture belongs to the foreground
    // thread), so the matching button-up went elsewhere and no
    // WM_CAPTURECHANGED will ever arrive to end it. Refusing the next press
    // would leave the canvas ignoring every press for the rest of the session.
    if (impl_->gesture.gesture() != Gesture::None && GetCapture() != hwnd_) {
        cancel_gesture();
        return true;
    }
    return false;
}

void PdfCanvas::refresh_live_selection() {
    if (!has_live_selection()) return;
    auto& sel = *impl_->live_selection;
    // Quads only: a move needs nothing more (spec §3.4 step 3). Interior spans
    // were materialised with text as they entered and do not change.
    const int a = sel.anchor.page, e = sel.extent.page;
    sel.spans[a] = page_span(sel, a, drag_handle(a), false);
    if (e != a) sel.spans[e] = page_span(sel, e, drag_handle(e), false);
}

litepdf::core::TextSelection PdfCanvas::live_with_end_text() const {
    litepdf::core::TextSelection sel = *impl_->live_selection;
    const int a = sel.anchor.page, e = sel.extent.page;
    sel.spans[a] = page_span(sel, a, drag_handle(a), true);
    if (e != a) sel.spans[e] = page_span(sel, e, drag_handle(e), true);
    return sel;
}

litepdf::core::Document::TextPage PdfCanvas::acquire_text(int page) {
    const auto it = impl_->drag.handles.find(page);
    if (it != impl_->drag.handles.end()) return it->second.share();
    // A page that failed to build in this drag is not tried again until the
    // next one (spec D8): the gesture keeps going over it with an empty span.
    if (impl_->drag.failed.count(page) != 0) return {};
    auto t = impl_->view->text_for(page);
    if (!t.valid()) impl_->drag.failed.insert(page);
    return t;
}

const litepdf::core::Document::TextPage& PdfCanvas::drag_handle(int page) const noexcept {
    static const litepdf::core::Document::TextPage empty;
    const auto it = impl_->drag.handles.find(page);
    return it != impl_->drag.handles.end() ? it->second : empty;
}

void PdfCanvas::extend_live_selection(int page, litepdf::core::SelPoint pt) {
    auto& sel = *impl_->live_selection;
    auto& d   = impl_->drag;
    const int a = sel.anchor.page, old_e = sel.extent.page;
    sel.extent.pt = pt;                                // RAW (D1)
    if (page == old_e) return;
    const int old_lo = sel.lo_page(), old_hi = sel.hi_page();
    sel.extent.page = page;
    const int lo = sel.lo_page(), hi = sel.hi_page();
    // Pages that left [lo, hi] lose their entry.
    for (int p = old_lo; p <= old_hi; ++p) {
        if (p < lo || p > hi) sel.spans.erase(p);
    }
    // Trim to anchor, extent and previous extent (old_e, D8) BEFORE acquiring, so the
    // cache never holds a fourth handle, even for a moment.
    for (auto it = d.handles.begin(); it != d.handles.end();) {
        const int k = it->first;
        it = (k == a || k == page || k == old_e) ? std::next(it) : d.handles.erase(it);
    }
    // The new extent keeps a handle: cached, or built now (a shrink rebuilds a
    // dropped one, R8).
    if (d.handles.find(page) == d.handles.end()) {
        if (auto t = acquire_text(page); t.valid()) d.handles.emplace(page, std::move(t));
    }
    // The old extent, now interior: a full span with text from its handle.
    if (old_e > lo && old_e < hi) {
        sel.spans[old_e] = page_span(sel, old_e, drag_handle(old_e), true);
    }
    // Pages entering as interior: built, materialised with text, the handle
    // dropped at once.
    for (int p = lo + 1; p < hi; ++p) {
        if (p >= old_lo && p <= old_hi) continue;      // already in range
        const auto t = acquire_text(p);
        sel.spans[p] = page_span(sel, p, t, true);
    }
}

void PdfCanvas::strip_extend_to(int x_px, int y_px) {
    if (!strip_active() || !impl_->live_selection) return;
    const float dpi   = static_cast<float>(GetDpiForWindow(hwnd_));
    const float x_dip = client_px_to_dip(static_cast<float>(x_px), dpi);
    const float y_dip = client_px_to_dip(static_cast<float>(y_px), dpi);
    // D9: the nearest page on screen to the pointer clamped to the viewport (in
    // one column by y alone), so a gap never freezes the extent and a pointer
    // past the canvas edge selects to the edge of what is on screen.
    const std::optional<int> page = impl_->strip_view.extent_page_at(x_dip, y_dip);
    if (!page) return;
    const float y_clamped =
        std::clamp(y_dip, 0.0f, static_cast<float>(impl_->strip_view.viewport_h()));
    // (#53) Through that page's drawn rect, as the press was; RAW (spec §2).
    const litepdf::core::SelPoint pt =
        page_point_at_dip(x_dip, y_clamped, strip_drawn_rect(*page));
    extend_live_selection(*page, pt);
    refresh_live_selection();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::commit_live_selection() {
    if (!impl_->view || !has_live_selection()) return;
    litepdf::core::TextSelection sel = live_with_end_text();
    if (litepdf::core::join_text(sel).empty()) {
        // Nothing under the gesture. Keeping an empty selection would enable
        // Copy for nothing.
        impl_->view->clear_selection();
        return;
    }
    impl_->view->set_selection(std::move(sel));
}

void PdfCanvas::on_left_button_down(bool is_double_click_message, int x_px, int y_px) {
    // Count every press, refused or not, so a triple click is measured against
    // the double click that really preceded it.
    const litepdf::core::SelectMode mode = impl_->clicks.press(
        is_double_click_message, static_cast<std::uint32_t>(GetMessageTime()),
        x_px, y_px, pointer_metrics(hwnd_));

    cancel_stale_gesture();
    if (impl_->gesture.gesture() != Gesture::None) {
        // Refused: a middle-button pan owns the mouse (no other gesture can be
        // live while the left button goes down). This press is not a click, so
        // it must not pair with the next one into a double or triple click.
        impl_->clicks.forget();
        return;
    }
    // #58: space held makes this press a pan. Read at the press with
    // GetKeyState, never latched across WM_KEYDOWN / WM_KEYUP (spec §5): hold
    // space, Alt+Tab away, release it there, and a latch never sees the key-up.
    // Checked BEFORE the refusals below, which guard SELECTION -- a pan is as
    // valid in spread mode, or before this page's bitmap lands, as anywhere.
    // (The gesture starts either way; pan_by drops its steps until then, #120.)
    if ((GetKeyState(VK_SPACE) & 0x8000) != 0) {
        // Not a click: the press counted above must not pair with the next one
        // into a double or triple click.
        impl_->clicks.forget();
        begin_pan_gesture(MouseButton::Left, x_px, y_px);
        return;
    }
    // #55, spec 7.1: in the strip the press selects on the page under the
    // cursor, placed from that page's rect, so it does not wait for the page's
    // bitmap. A press in a gap, or beside a narrow page, starts no gesture and
    // takes no capture; in Chars mode it clears the selection, as a click
    // without a drag does. (A double or triple click there does nothing.)
    if (layout() == LayoutKind::Strip) {
        if (!strip_active()) return;
        const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
        const std::optional<int> page = impl_->strip_view.page_at(
            client_px_to_dip(static_cast<float>(x_px), dpi),
            client_px_to_dip(static_cast<float>(y_px), dpi));
        if (!page) {
            if (mode == litepdf::core::SelectMode::Chars) {
                impl_->view->clear_selection();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
        // The #98 slot when the page is in the current row (#167) and its
        // text is ready, else a synchronous build (text_for's contract).
        litepdf::core::Document::TextPage text = impl_->view->text_for(*page);
        if (!text.valid()) return;
        // (#53, spec 3.5) Mapped through the page's drawn rect, the one
        // strip_paint turns the page onto; page_at above still decides the page
        // from the layout rect.
        begin_selection(*page, strip_drawn_rect(*page), mode, x_px, y_px, std::move(text));
        return;
    }
    // Refuse spread mode HERE, not only in paint: current_bitmap holds the LEFT
    // slot in that mode, so a drag would compute points with single-page
    // geometry and build an invisible selection Ctrl+C would still copy (spec §1).
    if (!impl_->view || impl_->dual_page || !own_bitmap()) return;
    Placement pl;
    if (!single_page_placement(pl)) return;

    const int page = impl_->view->current_page();
    litepdf::core::Document::TextPage text = impl_->view->text_for(page);
    if (!text.valid()) return;

    begin_selection(page, pl, mode, x_px, y_px, std::move(text));
}

void PdfCanvas::begin_selection(int page, const Placement& pl,
                                litepdf::core::SelectMode mode, int x_px, int y_px,
                                litepdf::core::Document::TextPage text) {
    const litepdf::core::SelPoint pt = page_point_at(x_px, y_px, pl);
    impl_->view->clear_selection();
    impl_->gesture.begin_select(mode, x_px, y_px);
    impl_->drag.handles[page] = std::move(text);
    impl_->drag.last_x_px = x_px;
    impl_->drag.last_y_px = y_px;
    // #168 spec D12: a defence, no timer can be running at a press; then the bands the
    // press lands in are dead until the pointer has been between them.
    stop_auto_scroll();
    {
        const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        impl_->auto_scroll.begin(client_px_to_dip(static_cast<float>(y_px), dpi),
                                 client_px_to_dip(static_cast<float>(rc.bottom - rc.top), dpi));
    }

    litepdf::core::TextSelection live;
    live.anchor = {page, pt};
    live.extent = {page, pt};
    live.mode   = mode;
    impl_->live_selection = std::move(live);
    // The anchor page has its span from the press, in every mode (spec §3.4
    // Press): a Chars press's is the degenerate (pt, pt) range, with no quads,
    // and a text-less page's is empty.
    refresh_live_selection();
    SetCapture(hwnd_);
    // No WM_SETCURSOR arrives while this window holds the capture, so a drag
    // started in the margin would otherwise keep the arrow throughout.
    update_cursor();

    if (mode != litepdf::core::SelectMode::Chars) {
        // A double or triple click selects at PRESS time. A stationary click
        // never crosses the drag threshold, so waiting for the release would
        // leave nothing to tell "select this word" from "click to clear"
        // (spec §4.2). A following drag extends it in the same mode.
        commit_live_selection();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::on_mouse_move(int x_px, int y_px) {
    // A gesture whose capture is gone is stale and its button is up: panning
    // or extending a selection here would follow a pointer that is merely
    // passing over the canvas (#58 for a pan, #77 for a selection).
    if (cancel_stale_gesture()) return;
    if (impl_->gesture.gesture() == Gesture::Panning) {
        // Grab-and-drag: the content follows the pointer, so moving right moves
        // the content right -- pan_by's positive direction, the one VK_LEFT
        // uses to reveal the page's left side. Steps arrive in client pixels;
        // pan_by takes DIPs.
        const PanStep s = impl_->gesture.pan_step(x_px, y_px);
        if (s.dx_px != 0 || s.dy_px != 0) {
            const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
            pan_by(client_px_to_dip(static_cast<float>(s.dx_px), dpi),
                   client_px_to_dip(static_cast<float>(s.dy_px), dpi));
        }
        return;
    }
    if (impl_->gesture.gesture() != Gesture::Selecting || !impl_->live_selection) return;
    impl_->gesture.move(x_px, y_px, pointer_metrics(hwnd_));
    impl_->drag.last_x_px = x_px;
    impl_->drag.last_y_px = y_px;
    if (layout() == LayoutKind::Strip) {
        // #168: the extent goes to the nearest page on screen (D9), placed from
        // where that page is now, so after a scroll or zoom mid-drag the pointer
        // maps into the page as it is drawn.
        strip_extend_to(x_px, y_px);
        auto_scroll_on_move();
        return;
    }
    // Paged single page: the anchor page, the only one shown.
    Placement pl;
    if (!own_bitmap() || !single_page_placement(pl)) return;
    // RAW: the pointer position, never a snapped one (spec §2).
    impl_->live_selection->extent.pt = page_point_at(x_px, y_px, pl);
    refresh_live_selection();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::on_left_button_up(int x_px, int y_px) {
    // WM_LBUTTONUP carries the pointer position at the moment of release, and
    // it is not always preceded by a WM_MOUSEMOVE for that same position --
    // injected input delivers a press and a release with nothing in between.
    // Feeding it through the state machine first means the release is decided
    // against where the pointer actually ended, so a drag cannot be mistaken
    // for a click that clears the selection.
    on_mouse_move(x_px, y_px);

    // Decide and commit FIRST, release SECOND. ReleaseCapture delivers
    // WM_CAPTURECHANGED synchronously; had it run first, that arm would cancel
    // the drag before this one read it, and the selection highlighted under the
    // held button would vanish on release (spec §4.2).
    switch (impl_->gesture.release(MouseButton::Left)) {
        case ReleaseAction::None:
            // No live gesture belongs to the left button -- including a
            // middle-button pan, whose capture this release must not touch.
            return;
        case ReleaseAction::ClearSelection:
            if (impl_->view) impl_->view->clear_selection();
            break;
        case ReleaseAction::CommitSelection:
            commit_live_selection();
            break;
        case ReleaseAction::EndPan:
            break;   // a space pan: applied as the pointer moved, nothing to commit
    }
    impl_->live_selection.reset();
    impl_->drag = Impl::DragText{};
    stop_auto_scroll();
    if (GetCapture() == hwnd_) ReleaseCapture();
    InvalidateRect(hwnd_, nullptr, FALSE);
    refresh_cursor();   // do not wait for a WM_SETCURSOR that may only come with the next pointer move
}

void PdfCanvas::begin_pan_gesture(MouseButton button, int x_px, int y_px) {
    // No bitmap, page or text handle is needed -- a pan only moves what is
    // painted, and pan_by is a no-op until something is (or while what is
    // painted belongs to another page or tab, #120). So none of
    // on_left_button_down's selection refusals apply, spread mode included.
    if (!impl_->view) return;
    if (!impl_->gesture.begin_pan(button, x_px, y_px)) return;
    SetCapture(hwnd_);
    update_cursor();   // no WM_SETCURSOR arrives while this window holds the capture
}

void PdfCanvas::on_middle_button_down(int x_px, int y_px) {
    // One gesture owns the capture at a time. A middle press during a
    // selection drag cancels the drag -- keeping anything already committed --
    // and starts nothing of its own (spec §4.2). A live space pan makes
    // begin_pan refuse this press (spec §5).
    //
    // No SetFocus, unlike the left press: a pan changes only the view, so a
    // query half-typed into the find box keeps the keyboard.
    //
    // Windows does not pair a double click across another button, so neither
    // may the click counter (#77).
    impl_->clicks.forget();
    // Stale first: a gesture whose capture is gone is no gesture at all, and
    // must not swallow this press as a live selection drag would (#77).
    cancel_stale_gesture();
    if (impl_->gesture.gesture() == Gesture::Selecting) {
        cancel_gesture();
        return;
    }
    begin_pan_gesture(MouseButton::Middle, x_px, y_px);
}

void PdfCanvas::on_middle_button_up(int x_px, int y_px) {
    // The release position counts, exactly as in on_left_button_up: injected
    // input can deliver a press and a release with no move in between.
    on_mouse_move(x_px, y_px);
    // Decide FIRST, release SECOND: ReleaseCapture's synchronous
    // WM_CAPTURECHANGED must find the pan already over (spec §4.2). None means
    // no live gesture belongs to the middle button -- a space pan owns the
    // capture, and this release must leave it alone.
    if (impl_->gesture.release(MouseButton::Middle) == ReleaseAction::None) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    refresh_cursor();   // do not wait for a WM_SETCURSOR that may only come with the next pointer move
}

bool PdfCanvas::can_pan() const {
    // #55, spec 6.1: the strip is taller or wider than the viewport.
    if (layout() == LayoutKind::Strip) {
        return strip_active() && impl_->strip_view.can_pan();
    }
    ContentBox box{};
    if (!content_extent(box)) return false;   // nothing painted yet
    const D2D1_SIZE_F vp = impl_->rt->GetSize();
    return content_overflows(box.w, box.h, vp.width, vp.height);
}

void PdfCanvas::update_cursor() {
    bool over_page = false;
    Placement pl;
    if (layout() == LayoutKind::Strip) {
        // #55, spec 7.1: an I-beam over any page rect, an arrow over the gaps.
        POINT pt;
        if (strip_active() && GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
            const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
            over_page = impl_->strip_view
                            .page_at(client_px_to_dip(static_cast<float>(pt.x), dpi),
                                     client_px_to_dip(static_cast<float>(pt.y), dpi))
                            .has_value();
        }
    } else if (!impl_->dual_page && own_bitmap() && single_page_placement(pl)) {
        POINT pt;
        if (GetCursorPos(&pt) && ScreenToClient(hwnd_, &pt)) {
            const float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
            const float x = client_px_to_dip(static_cast<float>(pt.x), dpi);
            const float y = client_px_to_dip(static_cast<float>(pt.y), dpi);
            over_page = x >= pl.x && x < pl.x + pl.w && y >= pl.y && y < pl.y + pl.h;
        }
    }
    // Read, never latched (spec §5): a latch set by WM_KEYDOWN would stick
    // whenever space is released in another window.
    const bool space_held = (GetKeyState(VK_SPACE) & 0x8000) != 0;
    LPCWSTR shape = IDC_ARROW;
    switch (canvas_cursor(impl_->gesture.gesture(), space_held, can_pan(), over_page)) {
        case CanvasCursor::Move:  shape = IDC_SIZEALL; break;
        case CanvasCursor::IBeam: shape = IDC_IBEAM;   break;
        case CanvasCursor::Arrow: break;
    }
    SetCursor(LoadCursorW(nullptr, shape));
}

void PdfCanvas::refresh_cursor() {
    if (!hwnd_) return;
    // SetCursor changes the shape wherever the pointer is. Over a sibling --
    // the find bar sits on top of the canvas -- or another window that would
    // be wrong until the pointer next moved, so act only when the pointer is
    // over this window or this window holds the capture.
    if (GetCapture() != hwnd_) {
        POINT pt;
        if (!GetCursorPos(&pt) || WindowFromPoint(pt) != hwnd_) return;
    }
    update_cursor();
}

void PdfCanvas::register_class_once(HINSTANCE hInstance) {
    std::call_once(g_class_registered, [&]() {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        // CS_DBLCLKS: without it WM_LBUTTONDBLCLK is never delivered and a double
        // click cannot select a word (#52).
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = PdfCanvas::WndProc;
        wc.hInstance     = hInstance;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;  // we paint ourselves (WM_ERASEBKGND returns 1)
        wc.lpszClassName = kCanvasClassName;
        if (!RegisterClassExW(&wc))
            throw std::runtime_error("Failed to register PdfCanvas window class");
    });
}

PdfCanvas::PdfCanvas(HINSTANCE hInstance, HWND parent)
    : impl_(std::make_unique<Impl>()) {
    register_class_once(hInstance);

    RECT rc;
    GetClientRect(parent, &rc);

    // WS_CLIPSIBLINGS is critical: without it, Direct2D's bitmap blit
    // in on_paint() overwrites the screen pixels of overlapping sibling
    // HWNDs (e.g., the Phase 6 FindBar anchored to canvas top-right).
    // Those siblings are NOT reinvalidated on canvas paint, so they
    // effectively disappear — only system-rendered chrome (e.g., Edit
    // caret blink) remains visible. WS_CLIPSIBLINGS tells GDI/D2D to
    // exclude sibling areas from this window's update region.
    hwnd_ = CreateWindowExW(
        0, kCanvasClassName, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, rc.right - rc.left, rc.bottom - rc.top,
        parent, nullptr, hInstance, this);
    if (!hwnd_)
        throw std::runtime_error("Failed to create PdfCanvas HWND");

    // D2D factory — single-threaded (we only draw on UI thread).
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   __uuidof(ID2D1Factory),
                                   reinterpret_cast<void**>(impl_->factory.GetAddressOf()));
    if (FAILED(hr))
        throw std::runtime_error("D2D1CreateFactory failed");

    litepdf::ui::ColdStartTimer::mark_sub(
        litepdf::ui::ColdStartTimer::Sub::D2DFactory);
}

PdfCanvas::~PdfCanvas() = default;

LRESULT CALLBACK PdfCanvas::WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    PdfCanvas* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = reinterpret_cast<PdfCanvas*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PdfCanvas*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self)
        return self->handle_message(hwnd, msg, w, l);
    return DefWindowProcW(hwnd, msg, w, l);
}

LRESULT PdfCanvas::handle_message(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_SIZE:
            on_size(LOWORD(l), HIWORD(l));
            return 0;
        case WM_ERASEBKGND:
            return 1;  // prevent flicker; we paint the background in on_paint
        case WM_PAINT:
            on_paint();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            // Click-to-focus: ensures keystrokes (PgUp/PgDn/Home/End) reach us.
            SetFocus(hwnd_);
            on_left_button_down(msg == WM_LBUTTONDBLCLK, GET_X_LPARAM(l), GET_Y_LPARAM(l));
            return 0;
        case WM_MOUSEMOVE:
            on_mouse_move(GET_X_LPARAM(l), GET_Y_LPARAM(l));
            return 0;
        case WM_LBUTTONUP:
            on_left_button_up(GET_X_LPARAM(l), GET_Y_LPARAM(l));
            return 0;
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
            // CS_DBLCLKS covers every button: the second of two quick middle
            // presses arrives as WM_MBUTTONDBLCLK and must start a pan too.
            on_middle_button_down(GET_X_LPARAM(l), GET_Y_LPARAM(l));
            return 0;
        case WM_MBUTTONUP:
            on_middle_button_up(GET_X_LPARAM(l), GET_Y_LPARAM(l));
            return 0;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
            // A right press during a selection drag cancels it, keeping anything
            // already committed, and starts nothing of its own (spec §4.2). A
            // pan ignores it: it has nothing a stray press could corrupt. Either
            // way it breaks a left click sequence, as it does Windows' own
            // double-click pairing (#77).
            impl_->clicks.forget();
            if (impl_->gesture.gesture() == Gesture::Selecting) cancel_gesture();
            break;   // DefWindowProc: right-button WM_CONTEXTMENU generation unchanged
        case WM_TIMER:
            if (w == kAutoScrollTimerId) {
                auto_scroll_step();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            // Another window took the capture. After an ordinary button-up the
            // gesture is already over and this finds nothing to do.
            cancel_gesture();
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT) {
                update_cursor();
                return TRUE;   // or DefWindowProc resets it to the class cursor
            }
            break;
        case WM_KEYDOWN: {
            if (w == VK_SPACE) {
                // The hand-tool cursor follows space at once, not at the next
                // pointer move. Nothing is stored: the key is still read on
                // demand, by the press and by update_cursor.
                refresh_cursor();
                return 0;
            }
            // Defense-in-depth for tab-navigation shortcuts. Ctrl+Tab /
            // Ctrl+Shift+Tab / Ctrl+W are registered in the main window's
            // accelerator table (see MainWindow::run) and TranslateAccel
            // usually converts them to WM_COMMAND before DispatchMessage
            // ever reaches us. But that conversion depends on the async
            // GetKeyState snapshot at message-retrieval time, which has
            // been observed to briefly desync under heavy repeat input
            // (user report: holding PgDn while hitting Ctrl+Tab with two
            // tabs open swallowed the Ctrl+Tab). Canvas owns keyboard
            // focus in that scenario, so if the accelerator misses, the
            // WM_KEYDOWN lands here -- forward it to the parent as
            // WM_COMMAND so the existing IDM_TAB_* dispatch still fires.
            // Posted rather than Sent so tab-close teardown (which swaps
            // canvas->view) cannot run inside our own WndProc frame.
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && w == VK_TAB) {
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const WORD id = shift ? IDM_TAB_PREV : IDM_TAB_NEXT;
                // HIWORD=1 marks the WM_COMMAND as accelerator-sourced,
                // matching what TranslateAcceleratorW would have posted.
                PostMessageW(GetParent(hwnd), WM_COMMAND,
                             MAKEWPARAM(id, 1), 0);
                return 0;
            }
            if (ctrl && w == 'W') {
                PostMessageW(GetParent(hwnd), WM_COMMAND,
                             MAKEWPARAM(IDM_TAB_CLOSE, 1), 0);
                return 0;
            }
            return on_key_down(w);
        }
        case WM_KEYUP:
            if (w == VK_SPACE) refresh_cursor();
            break;
        case WM_MOUSEWHEEL: {
            if (!impl_->view) return 0;
            WORD modifiers = GET_KEYSTATE_WPARAM(w);
            if (modifiers & MK_CONTROL) {
                int delta = GET_WHEEL_DELTA_WPARAM(w);
                bool changed = (delta > 0) ? impl_->view->zoom_in()
                                           : impl_->view->zoom_out();
                if (changed) {
                    // Route through resubmit_current_page rather than submitting a
                    // single render here: in spread mode this handler refreshed only
                    // the left slot, which was invisible while zoom could not change
                    // displayed size -- and becomes a spread at two different
                    // magnifications the moment Task 4 lands.
                    resubmit_current_page();
                    // Persist the wheel zoom (menu zoom persists via MainWindow).
                    if (impl_->on_zoom_changed) impl_->on_zoom_changed();
                }
                return 0;
            }
            // #56: Shift turns the plain wheel sideways. Tested AFTER Ctrl, so
            // Ctrl+Shift+wheel still zooms.
            if (modifiers & MK_SHIFT) {
                return on_hwheel_scroll(GET_WHEEL_DELTA_WPARAM(w),
                                        HWheelSource::Shift);
            }
            return on_wheel_scroll(GET_WHEEL_DELTA_WPARAM(w));
        }
        case WM_MOUSEHWHEEL:
            // #56: a tilt wheel, or a sideways touchpad swipe. Modifiers are
            // ignored: there is no horizontal zoom.
            on_hwheel_scroll(GET_WHEEL_DELTA_WPARAM(w), HWheelSource::Tilt);
            // TRUE, not the 0 the current reference asks for. Real wheel input
            // is posted, and no message loop reads this value; the only readers
            // are senders -- drivers that EMULATE the message, for which
            // Microsoft's device guidance says TRUE marks it handled and
            // without it "the horizontal scroll action may be repeated".
            // Returned with no document open too, for the same reason.
            return TRUE;
        case WM_VSCROLL:
            // #55, spec 6.2: the canvas has a scroll bar only while it shows the
            // strip (PdfCanvasStrip.cpp).
            if (layout() == LayoutKind::Strip) return strip_on_vscroll(w);
            break;
        case WM_DPICHANGED_BEFOREPARENT:
            // DPI is changing. Discard render target; next paint rebuilds at new DPI.
            // Both slot bitmaps are sized for the OLD DPI and are bound to the
            // outgoing target — discard_render_target() drops both.
            discard_render_target();
            return 0;
        case WM_DPICHANGED_AFTERPARENT:
            // Parent just repositioned us. Invalidate so on_paint rebuilds the rt.
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_USER_STRIP_DONE:
            strip_on_done(w, l);   // #55, spec 5.3 (PdfCanvasStrip.cpp)
            return 0;
        case WM_USER_TEXT_READY: {
            // Adopt first: every return below frees the meta, and a handle that
            // is not offered is destroyed with it.
            std::unique_ptr<TextMeta> meta(reinterpret_cast<TextMeta*>(l));
            // The view may belong to a tab that has since closed: an epoch
            // mismatch means it must not be touched. Nothing painted changes
            // when a text lands, so there is no invalidate.
            if (!impl_->view || meta->epoch != impl_->view_epoch) return 0;
            impl_->view->offer_text(std::move(meta->text));
            return 0;
        }
        case WM_USER_TEXT_DROPPED: {
            // (#167) A skipped text build: ask again at once. strip_active()
            // implies a view.
            if (static_cast<std::uint64_t>(l) != impl_->view_epoch || !strip_active()) return 0;
            if (const auto page = impl_->view->text_dropped(static_cast<std::uint64_t>(w))) {
                strip_request_text(*page);
            }
            return 0;
        }
        case WM_USER_RENDER_DONE:
        case WM_USER_RENDER_DONE_RIGHT: {
            // #57: BEFORE the null check and before accept_completion, on
            // purpose. The owner refreshes the zoom readout from the view's
            // live percentage, not from this pixmap, so a failed or stale
            // completion is as good a moment as an accepted one -- and a
            // fit-mode page turn has already changed the percentage by the
            // time its render fails. Moving this below either early return
            // would leave the readout disagreeing with the page box.
            if (impl_->on_completion_arrived) impl_->on_completion_arrived();

            const bool is_right = (msg == WM_USER_RENDER_DONE_RIGHT);
            auto* pix  = reinterpret_cast<fz_pixmap*>(w);
            auto* meta = reinterpret_cast<RenderMeta*>(l);
            const int cur_page = impl_->view ? impl_->view->current_page() : 0;
            const int total    = impl_->view ? impl_->view->page_count()   : 0;

            if (!pix) {
                // The render failed: these are P0 requests, which nothing
                // cancels. meta has no escrow here, so there is nothing to drop,
                // and it is null if the worker could not allocate one.
                // This answers a pending wheel flip: no pixmap is coming for it.
                impl_->wheel_flip_seq = 0;
                if (meta) {
                    if (accept_completion(meta->epoch, impl_->view_epoch,
                                          meta->seq, impl_->next_seq,
                                          meta->page, meta->slot,
                                          cur_page, impl_->dual_page, total)) {
                        if (is_right) {
                            right_half_failed(meta->seq);
                        } else {
                            left_half_failed(meta->seq);
                        }
                    }
                    delete meta;
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (!meta) {
                // Defensive: pixmap without meta indicates a bypassed
                // post_render_done helper. Don't drop on a guessed ctx.
                return 0;
            }
            // Adopt the escrow before freeing the meta. It must outlive every
            // fz_drop_pixmap below; it is destroyed when this block exits, which
            // drops its context and only then the lock table and the root
            // context the family was cloned from (#61).
            litepdf::core::EscrowContext escrow = std::move(meta->escrow);
            const std::uint64_t epoch = meta->epoch;
            const int           page  = meta->page;
            const Slot          slot  = meta->slot;
            const std::uint64_t seq   = meta->seq;
            delete meta;
            if (!escrow.valid()) {
                // Defensive: meta without escrow — nothing safe to drop.
                return 0;
            }
            fz_context* const ectx = escrow.get();

            // Is this pixmap still wanted? Four ways it may not be: the view
            // was swapped (issue #35 — a render for the previous tab landing
            // after the switch would otherwise paint over the now-active one),
            // a NEWER submission has been issued since this one went out (the
            // duplicate-P0 case: a zoom / resize / DPI change can leave two P0s
            // for the same page in flight, and the loser must not repaint), the
            // user paged away, or a RIGHT-slot pixmap arrived while the layout
            // is single-page. accept_completion answers all four; see
            // ui/detail/CompletionMath.hpp for why the slot is load-bearing.
            // Drop the pixmap + escrow and bail — do NOT adopt. This path also
            // leaves the pending page anchor alone: it belongs to the CURRENT
            // view, and a stale completion can never consume it anyway (the
            // seq would have to match).
            //
            // next_seq is the newest submission ISSUED, which is what the seq
            // test needs -- see ui/detail/CompletionMath.hpp. Comparing against
            // the newest ACCEPTED seq instead would let the older of two racing
            // P0s through whenever it happened to arrive first, and leave its
            // superseded pixmap on screen if the newer render then failed.
            if (!accept_completion(epoch, impl_->view_epoch,
                                   seq, impl_->next_seq,
                                   page, slot,
                                   cur_page, impl_->dual_page, total)) {
                fz_drop_pixmap(ectx, pix);
                return 0;
            }

            const int w_px   = fz_pixmap_width(ectx, pix);
            const int h_px   = fz_pixmap_height(ectx, pix);
            const int stride = fz_pixmap_stride(ectx, pix);
            unsigned char* samples = fz_pixmap_samples(ectx, pix);

            create_render_target();
            if (!impl_->rt) {
                fz_drop_pixmap(ectx, pix);
                return 0;
            }

            D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                  D2D1_ALPHA_MODE_IGNORE));
            ComPtr<ID2D1Bitmap> bmp;
            HRESULT hr = impl_->rt->CreateBitmap(
                D2D1::SizeU(static_cast<UINT32>(w_px),
                            static_cast<UINT32>(h_px)),
                samples, static_cast<UINT32>(stride), &props, &bmp);

            fz_drop_pixmap(ectx, pix);

            if (hr == D2DERR_RECREATE_TARGET) {
                discard_render_target();
                resubmit_current_page();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (FAILED(hr)) {
                // A page taller than the target's limit, or a GPU out of memory.
                // This answers a pending wheel flip, as a null completion does.
                impl_->wheel_flip_seq = 0;
                if (is_right) {
                    right_half_failed(seq);
                } else {
                    left_half_failed(seq);
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }

            if (is_right) {
                impl_->right_bitmap       = std::move(bmp);
                impl_->right_bitmap_epoch = epoch;
                impl_->right_bitmap_page  = page;
                impl_->right_bitmap_seq   = seq;
            } else {
                impl_->current_bitmap = std::move(bmp);
                impl_->bitmap_epoch   = epoch;
                impl_->bitmap_page    = page;
                impl_->bitmap_seq     = seq;
                ColdStartTimer::mark(3);  // first pixmap -> D2D bitmap
            }
            // Place the page. BOTH slots run this: the pan is clamped against
            // the UNION of the two, so a right-slot delivery changes the height
            // a Bottom anchor measures against, and either half can land first
            // (two workers in every format but FB2, and an L1 cache hit returns
            // before any MuPDF work).
            // take() therefore does not retire the anchor -- see
            // ui/detail/PageAnchor.hpp -- and mark_applied() is called ONLY when
            // the placement actually happened. A right half arriving while
            // navigate_to_page has both bitmaps reset cannot measure anything,
            // and must not retire an intent the left half has yet to use; nor
            // can a left half place a hit on the right page.
            place_anchor(seq);
            // This batch delivered; release the wheel.
            impl_->wheel_flip_seq = 0;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

void PdfCanvas::create_render_target() {
    if (impl_->rt) return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        static_cast<UINT32>(rc.right - rc.left),
        static_cast<UINT32>(rc.bottom - rc.top));
    if (sz.width == 0) sz.width = 1;
    if (sz.height == 0) sz.height = 1;

    // Pin the render target to THIS WINDOW's dpi, not the desktop's. The helper
    // defaults dpiX/dpiY to 0.0, which means "desktop dpi" -- wrong on a
    // secondary monitor with a different scale factor, and the reason the
    // WM_DPICHANGED teardown below could not actually rebuild at the new dpi.
    // Bitmaps stay at the D2D default of 96 (so their GetSize() is in pixels);
    // ViewportMath::bitmap_px_to_dip is the single conversion point.
    const float rt_dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    HRESULT hr = impl_->factory->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(),
            rt_dpi, rt_dpi),
        D2D1::HwndRenderTargetProperties(hwnd_, sz),
        &impl_->rt);
    if (FAILED(hr)) {
        // Leave rt null; next paint tries again.
        impl_->rt.Reset();
        return;
    }
    impl_->last_size = sz;

    // Hit-overlay brushes. Yellow fill for non-current hits; orange fill
    // + darker orange stroke for the current hit. All three are device-
    // bound and must be recreated on device loss (released in
    // discard_render_target). Failures just leave the ComPtr null — the
    // paint loop null-checks before use.
    impl_->rt->CreateSolidColorBrush(
        D2D1::ColorF(1.0f, 1.0f, 0.0f, 0.40f),
        &impl_->brush_hit_other_fill);
    impl_->rt->CreateSolidColorBrush(
        D2D1::ColorF(1.0f, 0.647f, 0.0f, 0.50f),
        &impl_->brush_hit_current_fill);
    impl_->rt->CreateSolidColorBrush(
        D2D1::ColorF(0.8f, 0.467f, 0.0f, 1.0f),
        &impl_->brush_hit_current_stroke);

    // #52: the Windows selection blue, far enough in hue from the yellow and
    // orange hit fills that the two channels never read as one. Polarity does
    // not follow Invert Colors, matching the hit brushes.
    impl_->rt->CreateSolidColorBrush(
        D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.35f),
        &impl_->brush_selection_fill);
}

void PdfCanvas::discard_render_target() {
    // #55, spec 3.4: the strip's bitmaps belong to this target too. Ready pages
    // go to None, a Pending page loses its stale bitmap and stays Pending; the
    // caller's resubmit_current_page (or the DPI Layout kick) reschedules.
    if (layout() == LayoutKind::Strip) {
        impl_->strip_set.state.drop_bitmaps();
        impl_->strip_set.bitmaps.clear();
    }
    // Brushes first — they're device-bound to the rt.
    impl_->brush_hit_other_fill.Reset();
    impl_->brush_hit_current_fill.Reset();
    impl_->brush_hit_current_stroke.Reset();
    impl_->brush_selection_fill.Reset();
    // BOTH slot bitmaps: an ID2D1Bitmap belongs to the target that made it, so
    // neither may outlive this call. right_bitmap was missing here, while the
    // WM_DPICHANGED_BEFOREPARENT comment claimed it was already handled.
    impl_->current_bitmap.Reset();
    impl_->right_bitmap.Reset();
    impl_->rt.Reset();
}

void PdfCanvas::resubmit_current_page() {
    // #55, spec 3.4: the strip re-lays out at the view's zoom (spec 4.5) and
    // reschedules; it has no current-page render of its own.
    if (layout() == LayoutKind::Strip) {
        if (!impl_->view) return;
        if (impl_->strip_view.has_layout()) {
            impl_->strip_view.relayout(impl_->view->zoom_pct());
        }
        strip_after_change();
        strip_end_thumb_drag();   // spec 4.5: after the SetScrollInfo above
        return;
    }
    if (!impl_->view) return;
    HWND target = hwnd_;
    const std::uint64_t epoch = impl_->view_epoch;
    const std::uint64_t seq   = next_render_seq();
    if (impl_->dual_page) {
        // (Phase 8 D10) Spread mode: D2DERR_RECREATE_TARGET recovery
        // also has to cover the right slot or the right page stays
        // blank until the user pages forward. Same submission shape as
        // navigate_to_page's dual branch, and one seq for both halves.
        const int cur   = impl_->view->current_page();
        const int total = impl_->view->page_count();
        const int left  = dual_page_compute_left(cur, total);
        const int right = dual_page_compute_right(left, total);
        impl_->view->cancel_stale_renders(0);
        apply_viewport();
        impl_->view->request_render(left,
            [target, epoch, left, seq](fz_pixmap* p, fz_context* worker_ctx) {
                PdfCanvas::post_render_done(target, p, worker_ctx, epoch, left, seq);
            });
        if (right >= 0) {
            impl_->view->request_render(right,
                [target, epoch, right, seq](fz_pixmap* p, fz_context* worker_ctx) {
                    PdfCanvas::post_render_done_right(target, p, worker_ctx,
                                                      epoch, right, seq);
                });
        }
        return;
    }
    const int page = impl_->view->current_page();
    impl_->view->request_render_with_prefetch(page,
        [target, epoch, page, seq](fz_pixmap* p, fz_context* worker_ctx) {
            PdfCanvas::post_render_done(target, p, worker_ctx, epoch, page, seq);
        },
        [target, epoch](litepdf::core::Document::TextPage t) {
            PdfCanvas::post_text_ready(target, std::move(t), epoch);
        });
}

// Painted content box in canvas DIPs -- what clamp_pan must measure against.
// Single page: the bitmap's DIP size at the origin. Spread: the UNION of the
// two slot placements, INCLUDING its left/top edge, because in an unequal
// spread that edge is not zero and the paint path has to subtract it.
//
// Measuring a spread against one bitmap would be wrong in the direction that
// hides the bug: each page fits inside its own half-width slot, so clamp_pan's
// "content fits -> pin to 0" branch would fire on every arrow key and
// horizontal panning would silently do nothing.
//
// A pair whose left page failed measures its right page alone (#201). A right
// half that merely landed first does not: the left one is still coming, and
// until then there is nothing rendered yet.
//
// A half still due is measured from its page's size (#194) once this pair's own
// left bitmap is in: the right half beside a left page, or the left half beside
// this batch's right page. What the slot holds meanwhile is not what lands: the
// outgoing pair's right page, nothing, or this page at the zoom before a re-render.
// Measuring that would let an arrow key, the hand tool or the wheel cut a pan set
// for the whole pair, which nothing restores once the page lands, and a notch
// would turn a pair whose left page fits instead of scrolling it. The outgoing
// pair's right page is left out. apply_anchor still waits for the real bitmaps
// before it calls a landing final.
//
// Returns false when there is nothing to measure: nothing rendered yet, or a page
// that failed (newest_batch_failed tells them apart).
bool PdfCanvas::content_extent(ContentBox& out) const {
    if (!impl_ || !impl_->rt) return false;
    const bool right_alone = !impl_->current_bitmap && impl_->dual_page
        && impl_->left_failed_seq == impl_->next_seq && own_right_bitmap();
    if (!impl_->current_bitmap && !right_alone) return false;
    const float rt_dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    const D2D1_SIZE_F vp = impl_->rt->GetSize();

    auto dip_size = [&](ID2D1Bitmap* bm, float& w, float& h) {
        const D2D1_SIZE_F px = view_px(*bm, view_rotation());
        w = bitmap_px_to_dip(px.width,  rt_dpi);
        h = bitmap_px_to_dip(px.height, rt_dpi);
    };

    if (!impl_->dual_page) {
        float w = 0.0f, h = 0.0f;
        dip_size(impl_->current_bitmap.Get(), w, h);
        out = ContentBox{0.0f, 0.0f, w, h};
        return true;
    }

    // Same band geometry as on_paint's dual branch.
    const float gutter   = 8.0f;
    const float slot_w   = std::max(0.0f, (vp.width - gutter) * 0.5f);
    const float slot_h   = vp.height;
    const float left_x0  = 0.0f;
    const float right_x0 = slot_w + gutter;

    if (right_alone) {
        float rw = 0.0f, rh = 0.0f;
        dip_size(impl_->right_bitmap.Get(), rw, rh);
        const Placement re = place_bitmap(rw, rh, slot_w, slot_h, 0.0f, 0.0f);
        // From the canvas edge, not the page's: the empty slot keeps its place.
        // A box starting at the page would slide an overflowing page under the
        // clip of its own band, out of reach of the pan.
        out = ContentBox{left_x0, re.y, right_x0 + re.x + re.w, re.h};
        return true;
    }

    // This batch's halves (#194). A half is in once its slot holds this batch's
    // render, and due until then unless it failed.
    const int  total      = impl_->view ? impl_->view->page_count() : 0;
    const int  left_page  = impl_->view
        ? dual_page_compute_left(impl_->view->current_page(), total) : 0;
    const int  right_page = dual_page_compute_right(left_page, total);
    const bool own_left   = own_bitmap();
    const bool own_right  = own_right_bitmap();
    const bool left_in    = own_left && impl_->bitmap_seq == impl_->next_seq;
    const bool right_in   = own_right && impl_->right_bitmap_seq == impl_->next_seq;
    const bool left_due   = !left_in && impl_->left_failed_seq != impl_->next_seq;
    const bool right_due  = !right_in && impl_->right_failed_seq != impl_->next_seq;

    float lw = 0.0f, lh = 0.0f;
    if (!(own_left && left_due && right_in
          && pending_page_size(left_page, rt_dpi, lw, lh))) {
        dip_size(impl_->current_bitmap.Get(), lw, lh);
    }
    const Placement le = place_bitmap(lw, lh, slot_w, slot_h, 0.0f, 0.0f);
    float l = left_x0 + le.x;
    float r = left_x0 + le.x + le.w;
    float t = le.y;
    float b = le.y + le.h;

    // Beside a left bitmap of an older batch the right slot's own older render
    // still counts: neither half of this batch is in, and both slots are measured
    // as drawn.
    float rw = 0.0f, rh = 0.0f;
    bool  has_right = own_left && right_due && (left_in || !own_right)
        && pending_page_size(right_page, rt_dpi, rw, rh);
    if (!has_right && impl_->right_bitmap && (!own_left || own_right)) {
        dip_size(impl_->right_bitmap.Get(), rw, rh);
        has_right = true;
    }
    if (has_right) {
        const Placement re = place_bitmap(rw, rh, slot_w, slot_h, 0.0f, 0.0f);
        l = std::min(l, right_x0 + re.x);
        r = std::max(r, right_x0 + re.x + re.w);
        t = std::min(t, re.y);
        b = std::max(b, re.y + re.h);
    }
    out = ContentBox{l, t, std::max(0.0f, r - l), std::max(0.0f, b - t)};
    return true;
}

bool PdfCanvas::pending_page_size(int page, float rt_dpi, float& w, float& h) const {
    if (!impl_ || !impl_->view || page < 0) return false;
    // A fit zoom has already sized the pair; a custom zoom sizes this one page now.
    // A page with no size most likely fails to render too, and is left out.
    const auto size = impl_->view->known_page_size(page);
    if (!size) return false;
    const float scale = impl_->view->render_scale();
    w = bitmap_px_to_dip(rendered_px(size->width_pt,  scale), rt_dpi);
    h = bitmap_px_to_dip(rendered_px(size->height_pt, scale), rt_dpi);
    return true;
}

bool PdfCanvas::right_slot_free() const {
    if (!impl_ || !impl_->view || !impl_->current_bitmap || impl_->right_bitmap) return false;
    // Asked of the page SHOWN, not of the view's page: after a page turn or a zoom
    // the old render stays on screen until the next one lands, and keeps its shape
    // meanwhile. Another tab's page says nothing about this document.
    if (impl_->bitmap_epoch != impl_->view_epoch) return false;
    if (dual_page_compute_right(impl_->bitmap_page, impl_->view->page_count()) < 0) return true;
    // The right page failed in the batch that brought this bitmap, or in a newer one
    // whose left half is still due or failed too.
    return impl_->right_failed_seq >= impl_->bitmap_seq;
}

LRESULT PdfCanvas::pan_by(float dx, float dy) {
    // #55, spec 6.1: a drag scrolls the strip; bitmap_is_stale() describes the
    // paged bitmap and is not consulted there.
    if (layout() == LayoutKind::Strip) return strip_pan_by(dx, dy);
    // The bitmap on screen may still be the OUTGOING tab's or page's (#120).
    // Right after a tab switch, clamping here would measure the incoming tab's
    // restored pan against the outgoing page -- to 0 on both axes if that one
    // fit -- and apply_anchor only re-clamps, so the reader's place is lost.
    // Drop the step and keep the pan, as both wheels do. This covers both
    // callers: the arrow keys and a hand-tool drag step.
    if (bitmap_is_stale()) return 0;
    ContentBox box{};
    if (!content_extent(box)) return 0;
    const D2D1_SIZE_F vp = impl_->rt->GetSize();
    // dx is measured on screen, the pan from where reading starts (#276).
    const float pan_dx = spread_mirrored() ? -dx : dx;
    impl_->pan_x = clamp_pan(impl_->pan_x + pan_dx, box.w, vp.width);
    reader_pan_y(clamp_pan(impl_->pan_y + dy, box.h, vp.height));
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

bool PdfCanvas::bitmap_is_stale() const {
    if (!impl_ || !impl_->view || !impl_->current_bitmap) return false;
    // Compare against the CANONICAL left, exactly as accept_completion does:
    // bitmap_page is written only by the LEFT slot, so in spread mode it holds
    // the pair's left page. Deriving that here rather than trusting
    // current_page to be left-aligned keeps the guard independent of an
    // invariant maintained four call sites away.
    const int total = impl_->view->page_count();
    const int canon =
        impl_->dual_page
            ? dual_page_compute_left(impl_->view->current_page(), total)
            : impl_->view->current_page();
    return impl_->bitmap_epoch != impl_->view_epoch
        || impl_->bitmap_page  != canon;
}

LRESULT PdfCanvas::on_wheel_scroll(int delta) {
    // #55, spec 6.1: the strip scrolls and never flips, so neither guard below
    // applies to it.
    if (layout() == LayoutKind::Strip) return strip_on_wheel(delta);
    if (!impl_ || !impl_->view) return 0;

    // A flip is already on its way. Until its pixmap lands, pan_y and the
    // bitmaps still describe the OUTGOING page, so apply_wheel would keep
    // saying "at the edge" and every further notch would flip again -- a brisk
    // scroll would skip several pages without showing any of them. Drop the
    // notch AND the residual, so a fast spin does not fire the moment the new
    // page arrives.
    //
    // The block holds only while the flip's batch is STILL the newest submitted.
    // Anything else that submits a render -- a keystroke, a zoom, a resize --
    // moves next_seq past it and releases the wheel, which is what keeps a flip
    // whose completion was never posted at all from disabling the wheel for the
    // rest of the session.
    if (impl_->wheel_flip_seq != 0 && impl_->wheel_flip_seq == impl_->next_seq) {
        impl_->wheel_residual = 0;
        return 0;
    }

    // The same reasoning, for a page change the wheel did NOT drive. PgDn,
    // PgUp, Home, End, an outline click, a thumbnail click and a tab switch all
    // move current_page (or the epoch) and submit WITHOUT setting
    // wheel_flip_seq, and NEITHER navigate_to_page's single-page branch NOR
    // MainWindow::kick_render's spread branch drops current_bitmap (the latter
    // is residual 9) -- so the bitmap and pan_y still describe the OUTGOING
    // page or spread. A notch arriving in that window would measure the old
    // geometry, find itself at the edge -- which is exactly where the reader
    // was standing when they pressed PgDn -- and flip again, skipping the page
    // they just asked for.
    //
    // bitmap_epoch/bitmap_page are what make that detectable; scroll_into_view
    // runs the same test for the same reason (Task 6). bitmap_is_stale() holds
    // the predicate, which the horizontal wheel shares (#56).
    if (bitmap_is_stale()) {
        impl_->wheel_residual = 0;
        return 0;
    }

    const int notches = consume_notches(delta, impl_->wheel_residual);
    if (notches == 0) return 0;   // a fractional notch is never a page flip

    // Nothing to measure means nothing rendered yet, and the notch is dropped: the
    // page is on its way, and turning now would skip it. A page that failed is the
    // other case. No pixmap is coming and the wheel must not stop here, so the box
    // stays empty and apply_wheel treats it as a page that fits: one notch, one page.
    ContentBox box{};
    if (!content_extent(box) && !newest_batch_failed()) return 0;
    // A failure paints nothing and makes no target of its own.
    create_render_target();
    if (!impl_->rt) return 0;
    const D2D1_SIZE_F vp = impl_->rt->GetSize();

    UINT lines = 3;   // the Windows default, and the value if the query fails
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    const float step = wheel_step_dip(notches, lines, vp.height);

    const WheelResult r = apply_wheel(impl_->pan_y, box.h, vp.height, step);
    if (r.flip == Flip::None) {
        reader_pan_y(r.pan_y);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    // At the edge: turn the page. Forward lands at the new page's top;
    // backward lands at the previous page's BOTTOM, so scrolling back shows
    // the content the reader just scrolled past instead of skipping it.
    const int cur     = impl_->view->current_page();
    const int total   = impl_->view->page_count();
    const int max_idx = total - 1;
    int target;
    if (impl_->dual_page) {
        const int cur_left = dual_page_compute_left(cur, total);
        target = (r.flip == Flip::Next)
                     ? dual_page_step_next_left(cur_left, total)
                     : dual_page_step_prev_left(cur_left, total);
        // CANONICALISE before comparing. dual_page_step_next_left clamps an
        // overshoot to the LAST page, which in an odd-page document is a RIGHT
        // page whose pair is the spread we are already on: in a 3-page file
        // step_next_left(1, 3) == 2 while compute_left(2, 3) == 1. Comparing
        // the raw value would pass the guard below, re-render the same spread,
        // and throw the reader back to its top.
        target = dual_page_compute_left(target, total);
    } else {
        target = (r.flip == Flip::Next) ? std::min(cur + 1, max_idx)
                                        : std::max(cur - 1, 0);
    }
    // At the first or last page the step clamps to where we already are. Bail:
    // the document has no more pages and the pan is already at the edge.
    // Compare canonical to canonical -- every kick and navigate snaps
    // current_page to the pair's left, so `cur` should already be left-aligned
    // in spread mode, but relying on that couples this guard to an invariant
    // maintained four call sites away for no benefit.
    const int cur_canon = impl_->dual_page ? dual_page_compute_left(cur, total)
                                           : cur;
    if (target == cur_canon) return 0;

    navigate_to_page(target, (r.flip == Flip::Next) ? PageAnchor::top()
                                                    : PageAnchor::bottom());
    // navigate_to_page opened a submission batch, so next_seq now names it.
    impl_->wheel_flip_seq = impl_->next_seq;
    return 0;
}

LRESULT PdfCanvas::on_hwheel_scroll(int raw_delta, HWheelSource src) {
    if (layout() == LayoutKind::Strip) return strip_on_hwheel(raw_delta, src);   // #55
    if (!impl_ || !impl_->view) return 0;

    // The bitmap on screen may still be the OUTGOING tab's or page's: a tab
    // switch or a page change whose render has not landed. Its extent is the
    // wrong one to clamp against. After a tab switch a notch here would clamp
    // the pan that set_pan just restored for the incoming tab to the outgoing
    // document's width -- to 0 if that one fit -- and apply_anchor only
    // re-clamps, so the reader's column would be lost. Drop the notch and the
    // residual, as on_wheel_scroll does. The wheel_flip_seq latch is
    // deliberately NOT consulted: it stops a notch from turning the page
    // twice, and this path never turns the page.
    if (bitmap_is_stale()) {
        impl_->hwheel_residual = 0;
        return 0;
    }

    const int notches =
        consume_notches(rightward_delta(raw_delta, src), impl_->hwheel_residual);
    if (notches == 0) return 0;   // a fraction of a notch: keep accumulating

    ContentBox box{};
    if (!content_extent(box)) return 0;   // nothing rendered yet
    const D2D1_SIZE_F vp = impl_->rt->GetSize();

    // Each input reads the setting for the control that moved. A tilt wheel has
    // its own "characters" setting; Shift + the wheel is the vertical wheel, so
    // it honours the lines setting. Both default to 3.
    UINT units = 3;   // the Windows default, and the value if the query fails
    SystemParametersInfoW(src == HWheelSource::Tilt ? SPI_GETWHEELSCROLLCHARS
                                                    : SPI_GETWHEELSCROLLLINES,
                          0, &units, 0);
    const float step = wheel_step_dip(notches, units, vp.width);

    // pan_x ONLY. pan_by would re-clamp pan_y as well, against whatever bitmap
    // and viewport are current -- right after a resize, before the replacement
    // render lands, that moves the reader vertically. The vertical wheel
    // likewise writes pan_y only. A rightward step reveals the content's right
    // side, so pan_x decreases: the direction VK_RIGHT pans. In a mirrored spread
    // (#276) the right side is where the pan is 0, so it increases.
    const float pan_dx = spread_mirrored() ? step : -step;
    impl_->pan_x = clamp_pan(impl_->pan_x + pan_dx, box.w, vp.width);
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

float PdfCanvas::page_origin_y(float src_h, float vp_h) const {
    // place_bitmap with pan 0 gives exactly what on_paint uses as the page's
    // unpanned top: the centred position when the page fits, and 0 when it
    // overflows. Width does not affect the vertical result, so any positive
    // width will do here.
    return place_bitmap(src_h, src_h, src_h, vp_h, 0.0f, 0.0f).y;
}

float PdfCanvas::pan_y_for_hit(const litepdf::core::SearchSession::Hit& h) const {
    if (!impl_ || !impl_->rt || !impl_->view) {
        return impl_ ? impl_->pan_y : 0.0f;
    }
    ContentBox box{};
    if (!content_extent(box)) return impl_->pan_y;
    // The page's own height, so a hit on a spread's right page is measured from
    // where that page sits: an unequal pair centres the shorter one (#191).
    float src_h = 0.0f;
    if (!shown_page_height(static_cast<int>(h.page), src_h)) return impl_->pan_y;

    const D2D1_SIZE_F vp  = impl_->rt->GetSize();
    const float       pct = shown_page_pct(static_cast<int>(h.page));   // #195

    // Quad centre in PDF points -> DIPs, measured from the top of the page as
    // drawn (#53: turned with it, so 90 and 270 degrees read the quad's x extent).
    const litepdf::core::PageSize size =
        impl_->view->known_page_size(static_cast<int>(h.page))
            .value_or(litepdf::core::PageSize{0, 0});
    const litepdf::core::Rotation rot = view_rotation();
    const float q_min_y_pt = hit_top_pt(h, rot, size.width_pt, size.height_pt);
    const float q_max_y_pt = hit_bottom_pt(h, rot, size.width_pt, size.height_pt);
    const float q_center = pdf_point_to_dip((q_min_y_pt + q_max_y_pt) * 0.5f, pct);

    // Centre the quad in the viewport. page_origin_y is the page's unpanned
    // top, so the pan needed to put the quad at vp/2 is the difference.
    //
    // The clamp measures against box.h, the PAINTED union, not against src_h.
    // on_paint clamps the same way; using the left bitmap's own height here
    // disagreed with the paint path in a spread whose right page is taller
    // (PR-A1 escalated item E2), landing the hit off-centre. In single-page
    // mode box.h IS src_h, so this is the same number the old code produced.
    return pan_y_centring_quad(q_center, page_origin_y(src_h, vp.height), box.h, vp.height);
}

void PdfCanvas::place_anchor(std::uint64_t seq) {
    const PageAnchor anchor = impl_->anchor.take(seq);
    if (apply_anchor(anchor) && anchor.kind != PageAnchor::Kind::None) {
        impl_->anchor.mark_applied();
    }
}

void PdfCanvas::right_half_failed(std::uint64_t seq) {
    impl_->right_failed_seq = seq;
    // The outgoing pair's page would otherwise stay on screen and in the extent:
    // no render will replace it.
    if (!own_right_bitmap()) impl_->right_bitmap.Reset();
    // A left half still to come places the anchor itself. The slots until then
    // can hold an earlier render of this pair, at the old zoom or viewport.
    if (impl_->bitmap_seq == seq) place_anchor(seq);
}

void PdfCanvas::left_half_failed(std::uint64_t seq) {
    impl_->left_failed_seq = seq;
    // The page before this one would otherwise stay on screen under this page's
    // number, and in the extent: no render will replace it. This page's own older
    // render stays, as right_half_failed keeps the right one's.
    if (!own_bitmap()) impl_->current_bitmap.Reset();
    // A right half that came first could not measure anything: left_failed_seq
    // is what lets this pair be measured. Run its landing now, so the order the
    // two halves arrive in changes nothing.
    if (own_right_bitmap()) place_anchor(seq);
}

void PdfCanvas::reader_pan_y(float y) {
    // A step inside the pair keeps held_page (#211): the page the strip carried
    // in on, or a search hit sent the reader to (#214), is still the reader's, and
    // the carry out measures the pan against it. The place the strip carried in
    // at is not (#217): the reader has moved, and the pan says where to.
    //
    // A move ends the pending anchor: the reader has gone somewhere else. The pair
    // can be scrolled before its right half lands (#194), and that half would
    // place the anchor again, throwing the reader back. It placed nothing the left
    // half had not: the pan was set against the right page sized from the
    // document. A Hit whose page has not landed is kept, since nothing has
    // centred it yet, unless the left half failed (#201): the hit may then never
    // land, and the reader would be thrown to it later.
    if (y != impl_->pan_y) impl_->held_place.reset();
    if (y != impl_->pan_y && impl_->anchor.pending()) {
        float unused = 0.0f;
        const bool hit_unplaced = impl_->anchor.kind() == PageAnchor::Kind::Hit
            && !shown_page_height(static_cast<int>(impl_->anchor.hit_page()), unused);
        if (impl_->left_failed_seq == impl_->next_seq || !hit_unplaced) {
            set_pending_anchor(PageAnchor::none());
        }
    }
    impl_->pan_y = y;
}

bool PdfCanvas::apply_anchor(const PageAnchor& anchor) {
    ContentBox box{};
    if (!content_extent(box)) return false;
    const D2D1_SIZE_F vp = impl_->rt->GetSize();

    // Bottom and Hit are clamped to the pair: not final until both halves are in
    // or the right one has failed, so a batch opened before then carries the
    // intent forward rather than retiring it on a partial extent. Top depends on
    // no extent. A left bitmap of this pair from an older batch does not count:
    // this batch's left half is still due, or has failed, and the pair would be
    // final at the old zoom or viewport.
    // Nor does an older render of the right page (#194): a re-render of the pair
    // keeps it in the slot until this batch's right half lands or fails.
    const bool extent_final = !impl_->dual_page
        || (spread_landed() && impl_->bitmap_seq == impl_->next_seq
            && right_half_answered());
    bool placed = true;
    switch (anchor.kind) {
        case PageAnchor::Kind::Top:
            impl_->pan_y = 0.0f;
            break;
        case PageAnchor::Kind::Bottom:
            // The far end of the pan range. clamp_pan below turns this into 0
            // when the content fits, which is the right answer -- a page that
            // fits has no distinct bottom to land on.
            impl_->pan_y = vp.height - box.h;
            placed = extent_final;
            break;
        case PageAnchor::Kind::Hit: {
            // Not placed yet: the hit's slot has not landed, so its page's
            // position is unknown. The other half's completion places it.
            float page_h = 0.0f;
            if (!shown_page_height(static_cast<int>(anchor.target.page), page_h)) {
                return false;
            }
            impl_->pan_y = pan_y_for_hit(anchor.target);
            placed = extent_final;
            break;
        }
        case PageAnchor::Kind::None:
            // Same-page re-render: keep the pan exactly where the user left
            // it. Only the clamp below applies, because the content may have
            // changed size (zoom, DPI, pane toggle, window resize).
            //
            // #171: not while half a spread is missing. The box above then
            // measures one page, and a clamp against it would cut a pan set for
            // the whole pair: a layout carry, or a tab switch restoring the
            // reader's place. The missing half's completion comes back here,
            // and on_paint clamps what it draws until then. A left half that
            // failed does not come back: its pair stays on on_paint's clamp.
            if (!extent_final) return false;
            break;
    }
    impl_->pan_x = clamp_pan(impl_->pan_x, box.w, vp.width);
    impl_->pan_y = clamp_pan(impl_->pan_y, box.h, vp.height);
    return placed;
}

LRESULT PdfCanvas::scroll_to_top() {
    ContentBox box{};
    if (!content_extent(box)) return 0;
    const D2D1_SIZE_F vp = impl_->rt->GetSize();
    reader_pan_y(clamp_pan(0.0f, box.h, vp.height));
    InvalidateRect(hwnd_, nullptr, FALSE);
    return 0;
}

void PdfCanvas::navigate_to_page(int target, PageAnchor anchor) {
    if (!impl_ || !impl_->view) return;
    if (target == impl_->view->current_page()) return;

    // Install BEFORE the page change so an observer that re-enters cannot see a
    // moved page with a stale anchor, and before next_render_seq() below, which
    // is what binds it to this batch.
    // A target in the pair on screen leaves the pair where it is: End or PgDn in
    // an odd document's last pair names its right page. The anchor still takes
    // the reader to the pair's top, replacing one still landing, but the held
    // page stays the reader's (#211).
    const int  pages     = impl_->view->page_count();
    const bool same_pair = impl_->dual_page &&
                           dual_page_compute_left(target, pages) ==
                               dual_page_compute_left(impl_->view->current_page(), pages);
    const std::optional<int> held = impl_->held_page;
    set_pending_anchor(std::move(anchor));
    if (same_pair) impl_->held_page = held;
    change_current_page(target);

    HWND target_hwnd = hwnd_;
    const std::uint64_t epoch = impl_->view_epoch;
    const std::uint64_t seq   = next_render_seq();
    if (impl_->dual_page) {
        // (Phase 8 D10) Spread mode: the pair changed, so both bitmaps are
        // stale. Clear them so on_paint shows the chrome background (and the
        // empty-right placeholder when the new pair has no right page) until
        // the new renders land.
        impl_->current_bitmap.Reset();
        impl_->right_bitmap.Reset();
        impl_->view->cancel_stale_renders(0);
        // Defensive re-snap: any entry point that leaves current_page on a
        // non-LEFT-aligned page must not silently mis-pair the spread. Snap
        // the LEFT here (and write it back so observers see the canonical
        // state) instead of trusting current_page raw.
        const int total = impl_->view->page_count();
        const int left  = dual_page_compute_left(impl_->view->current_page(),
                                                 total);
        if (left != impl_->view->current_page()) {
            // A snap, not a navigation: change_current_page never touches the
            // anchor, so the one installed above survives it untouched.
            change_current_page(left);
        }
        apply_viewport();
        const int right = dual_page_compute_right(left, total);
        impl_->view->request_render(left,
            [target_hwnd, epoch, left, seq](fz_pixmap* p, fz_context* worker_ctx) {
                PdfCanvas::post_render_done(target_hwnd, p, worker_ctx, epoch,
                                            left, seq);
            });
        if (right >= 0) {
            impl_->view->request_render(right,
                [target_hwnd, epoch, right, seq](fz_pixmap* p, fz_context* worker_ctx) {
                    PdfCanvas::post_render_done_right(target_hwnd, p, worker_ctx,
                                                      epoch, right, seq);
                });
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    // Cancel stale renders from rapid paging, submit P0 for the current page,
    // and prefetch prev/next at P1 so the next PgUp/PgDn is instant.
    const int page = impl_->view->current_page();
    impl_->view->request_render_with_prefetch(page,
        [target_hwnd, epoch, page, seq](fz_pixmap* p, fz_context* worker_ctx) {
            PdfCanvas::post_render_done(target_hwnd, p, worker_ctx, epoch,
                                        page, seq);
        },
        [target_hwnd, epoch](litepdf::core::Document::TextPage t) {
            PdfCanvas::post_text_ready(target_hwnd, std::move(t), epoch);
        });
}

LRESULT PdfCanvas::on_key_down(WPARAM key) {
    if (layout() == LayoutKind::Strip) return strip_on_key(key);   // #55, spec 6.1
    if (!impl_->view) return 0;

    const int cur     = impl_->view->current_page();
    const int max_idx = impl_->view->page_count() - 1;

    switch (key) {
        case VK_NEXT: {  // PgDn
            int next;
            if (impl_->dual_page) {
                // (Phase 8 T4) Snap from the current spread's LEFT page,
                // letting dual_page_step_next_left handle the cover->1
                // bootstrap explicitly — a plain `cur_left + 2` stride
                // overshoots from cover (0+2=2) and skips spread (1,2).
                const int total    = impl_->view->page_count();
                const int cur_left = dual_page_compute_left(cur, total);
                next = dual_page_step_next_left(cur_left, total);
            } else {
                next = std::min(cur + 1, max_idx);
            }
            navigate_to_page(next, PageAnchor::top());
            return 0;
        }
        case VK_PRIOR: {  // PgUp
            int prev;
            if (impl_->dual_page) {
                // Symmetric step-back via the helper. `cur_left == 1`
                // (first spread) snaps to 0 (cover); `cur_left >= 3`
                // walks back by 2.
                const int total    = impl_->view->page_count();
                const int cur_left = dual_page_compute_left(cur, total);
                prev = dual_page_step_prev_left(cur_left, total);
            } else {
                prev = std::max(cur - 1, 0);
            }
            // PgUp lands at the TOP of the previous page, unlike the wheel's
            // backward flip which lands at its bottom: a key press is a
            // discrete jump, while wheel scrolling is continuous motion whose
            // content must not skip.
            navigate_to_page(prev, PageAnchor::top());
            return 0;
        }
        // Home / End name a position, not just a page. navigate_to_page returns
        // early when the target is the page already showing, so on the first or
        // last page these would otherwise do nothing at all to a reader who has
        // scrolled down -- and "go to the top" is exactly what they mean.
        case VK_HOME:
            if (cur == 0) return scroll_to_top();
            navigate_to_page(0, PageAnchor::top());
            return 0;
        case VK_END:
            if (cur == max_idx) return scroll_to_top();
            navigate_to_page(max_idx, PageAnchor::top());
            return 0;
        // Arrow keys pan by 100 DIP, clamped to the content.
        case VK_LEFT:  return pan_by( 100.0f,    0.0f);
        case VK_RIGHT: return pan_by(-100.0f,    0.0f);
        case VK_UP:    return pan_by(   0.0f,  100.0f);
        case VK_DOWN:  return pan_by(   0.0f, -100.0f);
        default:
            return 0;
    }
}

void PdfCanvas::on_size(int w, int h) {
    if (impl_->rt && (w > 0 && h > 0)) {
        D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(w),
                                     static_cast<UINT32>(h));
        HRESULT hr = impl_->rt->Resize(sz);
        if (hr == D2DERR_RECREATE_TARGET) {
            discard_render_target();
            resubmit_current_page();
        } else if (SUCCEEDED(hr)) {
            impl_->last_size = sz;
        }
    }
    // #55: after the target resize, never instead of it. The strip keeps its
    // viewport-top point; only the clamp can move it (spec 4.5).
    if (layout() == LayoutKind::Strip) {
        const DipSize vp = strip_viewport_dip();
        impl_->strip_view.set_viewport(vp.w, vp.h);
        strip_after_change();
        strip_end_thumb_drag();   // spec 4.5: after the SetScrollInfo above
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PdfCanvas::on_paint() {
    impl_->painted_selection_pages.clear();
    if (layout() == LayoutKind::Strip) {   // #55 (PdfCanvasStrip.cpp)
        strip_paint();
        return;
    }
    create_render_target();
    if (!impl_->rt) {
        ValidateRect(hwnd_, nullptr);  // nothing to do
        return;
    }
    const bool had_bitmap = static_cast<bool>(impl_->current_bitmap);
    // #135: fetched once and kept: the overlay below draws exactly this list,
    // and on_search_hits_changed compares the next search update against it.
    impl_->painted_hits = overlay_hits();

    impl_->rt->BeginDraw();
    // (Phase 8 D7) Chrome polarity flip — dark canvas for Invert Colors,
    // matches the inverted page bitmap so the surround does not glare.
    const UINT32 bg_rgb = impl_->invert_chrome ? 0x202020u : 0xF0F0F0u;
    impl_->rt->Clear(D2D1::ColorF(bg_rgb));

    // (Phase 8 D10) Two-page-spread layout. Each page gets a half-
    // canvas-width slot minus an 8 DIP gutter. Cover-page (page 0) and
    // odd-tail cases render the LEFT slot only and leave the RIGHT slot
    // as an empty placeholder rectangle.
    if (impl_->dual_page) {
        D2D1_SIZE_F vp = impl_->rt->GetSize();
        const float gutter   = 8.0f;
        const float slot_w   = std::max(0.0f, (vp.width - gutter) * 0.5f);
        const float slot_h   = vp.height;
        const float left_x0  = 0.0f;
        const float right_x0 = slot_w + gutter;

        const float rt_dpi = static_cast<float>(GetDpiForWindow(hwnd_));
        const litepdf::core::Rotation rot = view_rotation();

        // Unpanned placement of each slot; the pan is clamped once against the
        // painted union of both (content_extent), never per slot -- with
        // unequal pages a per-slot clamp describes neither what is on screen
        // nor what the arrow keys move.
        auto slot_placement = [&](ID2D1Bitmap* bm) -> Placement {
            if (!bm) return Placement{};
            const D2D1_SIZE_F src_px = view_px(*bm, rot);
            return place_bitmap(bitmap_px_to_dip(src_px.width,  rt_dpi),
                                bitmap_px_to_dip(src_px.height, rt_dpi),
                                slot_w, slot_h, 0.0f, 0.0f);
        };
        const Placement le = slot_placement(impl_->current_bitmap.Get());
        const Placement re = slot_placement(impl_->right_bitmap.Get());

        ContentBox box{};
        content_extent(box);
        const float pan_x = clamp_pan(impl_->pan_x, box.w, vp.width);
        const float pan_y = clamp_pan(impl_->pan_y, box.h, slot_h);

        // When the union overflows, pan is measured from ITS left/top edge, not
        // from the canvas origin -- otherwise both clamp endpoints are offset by
        // box.l and neither reaches a painted edge (pan 0 leaves a blank strip,
        // pan at the limit stops short of the viewport edge). When it fits, the
        // slots keep their natural centered positions and the base is zero.
        const float base_x = (box.w > vp.width) ? -box.l : 0.0f;
        const float base_y = (box.h > slot_h)   ? -box.t : 0.0f;

        const int   total_pages = impl_->view ? impl_->view->page_count() : 0;
        const int   left_page   = impl_->view
            ? dual_page_compute_left(impl_->view->current_page(), total_pages) : 0;
        const int   right_page  = dual_page_compute_right(left_page, total_pages);

        // (#276) Right to left: everything here and in content_extent is worked out
        // left to right, then each rect is reflected about the canvas's centre as it
        // is drawn, so "left" keeps meaning the lower-numbered page. The rects only,
        // never the target's transform: that would mirror the page itself.
        const bool mirrored = spread_mirrored();
        auto drawn_x = [&](float x, float w) {
            return mirrored ? vp.width - (x + w) : x;
        };

        // A left page with no page beside it may use the whole canvas. Kept to its
        // own band, a page wider than its slot would lose its right side for good:
        // content_extent measures it against the canvas, not the slot, so the pan
        // stops short of the rest, or there is none.
        const bool right_free = right_slot_free();

        auto draw_slot = [&](ID2D1Bitmap* bm, float x0, float band_w,
                             const Placement& pl, int page) {
            if (!bm) return;
            // The drawn rect, in the view frame (#53): the placement's turned
            // extent at the slot's panned origin.
            const litepdf::core::ViewRect dst{drawn_x(x0 + pl.x + base_x + pan_x, pl.w),
                                              pl.y + base_y + pan_y, pl.w, pl.h};
            // Confine each page to its own band. `place_bitmap` returns the
            // bitmap's FULL width (p.w == src_w) whatever the slot measures, so
            // once the user zooms past the spread fit -- Zoom In and Ctrl+wheel
            // both allow it, and nothing clamps to the fit -- the left page's
            // dst runs past right_x0 and the right draw_slot call, which paints
            // second, lands on top of it. Before PR-A1 dual mode shrink-to-fit
            // made zoom inert here, so the overlap could not happen.
            //
            // This hides the overflow rather than making it reachable: the pan
            // is clamped once against the union of both slots, so the clipped
            // part cannot be panned into view. That belongs with PR-A2's
            // scrolling work; a clipped page still beats one page painting over
            // its neighbour. ALIASED matches the axis-aligned band edges and
            // avoids a blend pass on a full-height rect.
            //
            // Corner case: when the two pages differ in width and the left page
            // fits its slot but the right page overflows, the clip hides a strip
            // of the right page that was visible before. This is an accepted cost
            // of the fixed-band layout—hiding content is strictly better than one
            // page painting over another. Per-slot scrolling in PR-A2 resolves it.
            //
            // (#53, spec 3.4) The clip is pushed under identity, before the
            // page's turn: pushed under the turn, D2D would clip to the turned
            // band's bounding box instead, off the slot.
            const float band_x = drawn_x(x0, band_w);
            impl_->rt->PushAxisAlignedClip(
                D2D1::RectF(band_x, 0.0f, band_x + band_w, slot_h),
                D2D1_ANTIALIAS_MODE_ALIASED);
            // The page and its overlays in the page's local frame, turned onto
            // the drawn rect `dst` (a pure translation at rotation 0).
            const litepdf::core::ViewSize u = litepdf::core::view_size(dst.w, dst.h, rot);
            impl_->rt->SetTransform(to_d2d(litepdf::core::draw_affine(rot, dst)));
            impl_->rt->DrawBitmap(bm, D2D1::RectF(0.0f, 0.0f, u.w, u.h), 1.0f,
                                  D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            // #191: the hits of this slot's page, inside its clip so a hit on a
            // part of the page the band hides is hidden with it. overlay_hits()
            // already left out a slot still showing another page. Placed at the
            // zoom this slot's bitmap was rendered at: after a zoom the halves
            // land one at a time, each over its own older render (#195).
            const float pct = shown_page_pct(page);
            for (const auto& hit : impl_->painted_hits) {
                if (static_cast<int>(hit.page) == page) {
                    paint_hit(hit, 0.0f, 0.0f, pct);
                }
            }
            impl_->rt->SetTransform(D2D1::Matrix3x2F::Identity());
            impl_->rt->PopAxisAlignedClip();
        };
        draw_slot(impl_->current_bitmap.Get(), left_x0, right_free ? vp.width : slot_w,
                  le, left_page);
        draw_slot(impl_->right_bitmap.Get(), right_x0, slot_w, re, right_page);

        // Empty-right placeholder when there is no right page (cover or
        // odd-tail). Without it the user's first Ctrl+Shift+D press on
        // page 0 looks suspiciously like "nothing happened" — see plan
        // R15 for the rationale. Left out when the left page runs into it: past
        // the outline, not just past the slot, because a page fitted to the slot is
        // rounded up to a whole pixel and may pass its edge by a fraction.
        const bool covered = right_free && left_x0 + le.x + le.w > right_x0 + 4.0f;
        if (!impl_->right_bitmap && !covered) {
            const float outline_w = slot_w - 8.0f;
            const float outline_x = drawn_x(right_x0 + 4.0f, outline_w);
            const D2D1_RECT_F r = D2D1::RectF(
                outline_x, 4.0f, outline_x + outline_w, slot_h - 4.0f);
            ComPtr<ID2D1SolidColorBrush> placeholder;
            const UINT32 ph_rgb = impl_->invert_chrome ? 0x404040u : 0xC0C0C0u;
            if (SUCCEEDED(impl_->rt->CreateSolidColorBrush(
                    D2D1::ColorF(ph_rgb), &placeholder))) {
                impl_->rt->DrawRectangle(r, placeholder.Get(), 1.0f);
            }
        }

        HRESULT hr_dual = impl_->rt->EndDraw();
        if (hr_dual == D2DERR_RECREATE_TARGET) {
            discard_render_target();
            resubmit_current_page();
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else if (SUCCEEDED(hr_dual) && had_bitmap) {
            ColdStartTimer::mark(4);
            ColdStartTimer::emit_if_complete(log_timings_);
        }
        ValidateRect(hwnd_, nullptr);
        return;
    }

    Placement pl;
    if (single_page_placement(pl)) {
        // Natural size: no shrink-to-fit. The shipped code scaled the
        // destination to fit the viewport unconditionally, which is why a
        // changed render scale never changed the displayed size.
        //
        // (#53, spec 3.4) `pl` is the drawn rect in the view frame. The page and
        // its overlays are drawn in the page's local frame, [0, u.w] x [0, u.h],
        // under the page's turn onto that rect (a pure translation at rotation
        // 0); the target goes back to identity after the overlays.
        const litepdf::core::Rotation rot = view_rotation();
        const litepdf::core::ViewSize u   = litepdf::core::view_size(pl.w, pl.h, rot);
        impl_->rt->SetTransform(to_d2d(litepdf::core::draw_affine(
            rot, litepdf::core::ViewRect{pl.x, pl.y, pl.w, pl.h})));
        impl_->rt->DrawBitmap(impl_->current_bitmap.Get(),
                              D2D1::RectF(0.0f, 0.0f, u.w, u.h), 1.0f,
                              D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

        // --- Overlays: search hits (Phase 6 Task 9), then the selection (#52) ---
        // PDF-point -> local-DIP mapping, in the page's local frame under the
        // page's turn:
        //   local_DIP = pdf_point_to_dip(pdf_pt, zoom_pct)
        // MuPDF page coords are top-left origin, Y-down -- matching D2D -- so no
        // Y-flip. Quads are drawn as axis-aligned bounding boxes of the local
        // frame (v1), which the turn keeps axis-aligned on screen.
        //
        // Only over THIS view's bitmap of THIS page. After a tab switch or a
        // page turn the canvas keeps painting the outgoing bitmap until the new
        // render lands, and the incoming page's quads drawn over it would sit on
        // the wrong glyphs (spec §4.4).
        if (own_bitmap()) {
            // One PDF point is exactly zoom_pct DIPs: the pixmap is
            // page_pt * render_scale pixels wide, and dividing that by
            // rt_dpi/96 to reach DIPs cancels the dpi factor back out. Using
            // render_scale() here instead would double every rectangle at
            // 200% scaling. The zoom is the one THIS bitmap was rendered at:
            // after a zoom it stays on screen until the new render lands
            // (#195).
            const int   pg  = impl_->view->current_page();
            const float pct = shown_page_pct(pg);

            // overlay_hits() already checked the source and both fill brushes.
            for (const auto& hit : impl_->painted_hits) {
                paint_hit(hit, 0.0f, 0.0f, pct);
            }

            // The selection, after the hits so it reads as the active thing.
            // Painted only on its own page and only in single-page mode (this
            // branch is unreachable in spread mode -- spec §1).
            const litepdf::core::TextSelection* sel = painted_selection();
            if (const litepdf::core::PageSpan* s = sel ? sel->span(pg) : nullptr) {
                paint_selection_quads(*s, 0.0f, 0.0f, pct);
                if (!s->quads.empty()) impl_->painted_selection_pages.push_back(pg);
            }
        }
        impl_->rt->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    HRESULT hr = impl_->rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        discard_render_target();
        resubmit_current_page();
        // Next paint rebuilds; schedule one.
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (SUCCEEDED(hr) && had_bitmap) {
        // T4 — first paint that actually drew a real bitmap. mark()/emit
        // are both idempotent so subsequent paints are no-ops.
        ColdStartTimer::mark(4);
        ColdStartTimer::emit_if_complete(log_timings_);
    }
    ValidateRect(hwnd_, nullptr);
}

}  // namespace litepdf::ui
