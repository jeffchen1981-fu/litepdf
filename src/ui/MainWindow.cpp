// LitePDF -- ui::MainWindow: top-level window, menu, message pump.
#include "ui/MainWindow.hpp"
#include "MainMenu.rc.h"

#include "ui/PdfCanvasLayout.hpp"  // Phase 8 Task 4: dual-page snap helper

#include "app/SearchDispatcher.hpp"
#include "app/SingleInstance.hpp"
#include "core/Document.hpp"
#include "core/DocumentView.hpp"
#include "core/MuPdfPatchNotice.hpp" // #229 modified-MuPDF notice
#include "core/SearchSession.hpp"
#include "core/TabList.hpp"
#include "core/Version.hpp"          // #60 build identity
#include "ui/Clipboard.hpp"
#include "ui/ColdStartTimer.hpp"
#include "ui/PasswordDialog.hpp"  // Phase 8 Task 1
#include "ui/password_retry.hpp"  // Phase 8 Task 1
#include "printing/PrintJob.hpp"  // Phase 8.5 Task 10
#include "ui/ThumbnailPane.hpp"  // Phase 7 Task 8: F4 toggle uses ThumbnailPane methods.
#include "ui/detail/ApplyLayout.hpp"  // #167: the layout switch and the two-page kick
#include "ui/detail/ExtractionDrain.hpp"  // #258: the completion step and begin_copy
#include "ui/detail/FindBarMath.hpp"  // #274: the find bar's counter text
#include "ui/detail/FullScreenMath.hpp"  // #54: session placement in full screen
#include "ui/detail/MakeDocumentView.hpp"  // #229: one render worker for FB2
#include "ui/detail/OpenErrorMessage.hpp"  // #184: unconvertible-path text
#include "ui/detail/SplitterMath.hpp"  // #93: results panel height clamp

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <strsafe.h>   // Phase 12: StringCchPrintfW (bounded) for the restore prompt
#include <stdlib.h>
#include <algorithm>
#include <cassert>
#include <cwctype>
#include <cwchar>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {
constexpr wchar_t kWindowClassName[] = L"LitePDFMainWindow";
constexpr wchar_t kWindowTitle[]     = L"LitePDF";

// #60: a non-release build names its version in every title, so a dev build
// can never pass for a release. Release builds keep the bare product name.
// kWindowTitle itself stays "LitePDF": it is also every MessageBox caption.
std::wstring title_base() {
    const auto& id = litepdf::core::build_identity();
    std::wstring t = kWindowTitle;
    if (!id.is_release) {
        t += L' ';
        t += litepdf::core::ascii_to_wide(id.display_version);
    }
    return t;
}

constexpr UINT WM_USER_OPEN_OK       = WM_USER + 1;
constexpr UINT WM_USER_OPEN_FAILED   = WM_USER + 2;
// WM_USER + 3 to + 7 are WM_USER_RENDER_DONE, WM_USER_RENDER_DONE_RIGHT,
// WM_USER_TEXT_READY, WM_USER_STRIP_DONE and WM_USER_TEXT_DROPPED, reserved by
// PdfCanvas.
// Phase 8 Task 1: encrypted-PDF password handshake. Worker thread can't
// run a modal dialog (no message pump, no parent HWND), so on
// OpenError::NeedsPassword the worker posts this message carrying the
// still-alive Document + path; the UI thread runs the 3-attempt loop,
// calls authenticate() on the same Document, and either constructs a
// DocumentView/Tab inline or drops the Document on cancel/exhaustion.
constexpr UINT WM_USER_PASSWORD_PROMPT = WM_USER + 12;
// Phase 6 Task 10: per-tab SearchSession on_update() observer fires on a
// worker thread and PostMessage-marshals to this message on the UI thread.
// Fired once per completed page scan, but at most one is ever queued (#135,
// make_search_update_poster). The handler refreshes the counter and repaints
// the canvas only if the hit overlay changed.
constexpr UINT WM_USER_SEARCH_UPDATE = WM_USER + 10;
// Phase 6 Tasks 11-14: CrossTabSearch aggregation observer fires on a
// worker thread as each per-tab SearchSession's page scan completes.
// PostMessage-marshals to this message on the UI thread so the docked
// ResultsPanel can ListView_SetItemCountEx without cross-thread UI calls.
constexpr UINT WM_USER_CROSS_TAB_UPDATE = WM_USER + 11;
// #54 D10: the full-screen geometry guard. Posted (never sent, so WM_SIZE is not
// re-entered) on every WM_SIZE (not minimized), WM_MOVE, WM_DPICHANGED and
// WM_DISPLAYCHANGE while in full screen; no coalescing, every one runs the same
// idempotent refit_full_screen(). + 17 and + 18 are ThumbnailPane's.
constexpr UINT WM_USER_FULL_SCREEN_REFIT = WM_USER + 19;
// #258 D9: "spans landed". A tab's extractor posts it (no payload) through
// extraction_gate_, so at most one is queued for every tab together. The
// handler releases the gate first, then drains every tab (the message names
// no tab).
constexpr UINT WM_USER_EXTRACTION_UPDATE = WM_USER + 20;
// #258 spec 3.5, plan ruling 4: the copy progress window's Cancel, Esc or close
// box posts this with wParam = the copy's serial. PendingCopy::cancel ignores a
// serial that is not the live copy's (a late post after the copy ended).
constexpr UINT WM_USER_COPY_CANCEL = WM_USER + 21;

// #258 plan ruling 2: the copy's error boxes, one text per CopyError.
constexpr wchar_t kCopyNoMemoryText[] = L"Not enough memory to copy the text.";
constexpr wchar_t kCopyClipboardUnavailableText[] =
    L"The text could not be put on the clipboard. Another program may be using it. "
    L"Try Copy again.";
constexpr wchar_t kCopyCouldNotWaitText[] = L"The text could not be copied.";

// Phase 8 Task 1: bundle handed across the worker→UI thread boundary
// when Document::open returns NeedsPassword. The worker posts a heap
// pointer; the UI handler adopts ownership via unique_ptr.
struct PendingPasswordOpen {
    litepdf::core::Document doc;        // already opened, awaiting authenticate()
    std::filesystem::path   path;        // for tab label + status feedback
};

// "&1 foo.pdf", "&2 foo.pdf", ..., "&9 foo.pdf", "1&0 foo.pdf".
// The '&' marks the mnemonic character (Alt-shortcut).
std::wstring format_mru_label(std::size_t i, const std::wstring& full_path) {
    std::wstring fname = std::filesystem::path(full_path).filename().wstring();
    if (fname.empty()) fname = full_path;  // defensive: path ends in separator
    std::wstring prefix = (i < 9)
        ? (L"&" + std::to_wstring(i + 1) + L" ")
        : std::wstring(L"1&0 ");
    return prefix + fname;
}

// save_session fails CLOSED when it cannot tell whether the file it is about to
// replace holds a recoverable v1 session. Both call sites are fire-and-forget,
// so without this the refusal is invisible: a transient share-mode lock
// (antivirus, a backup agent, a sync client) silently drops one debounced save,
// and an occupied session.v1.bak that copy_file cannot overwrite drops every
// save from then on, permanently, with no signal anywhere. Leave a breadcrumb
// for whoever debugs "my tabs stopped coming back".
//
// Deliberately NOT a MessageBox: the save is debounced and the condition is
// usually sticky, so a modal here would fire repeatedly and be worse than the
// silence. OutputDebugStringW is the channel this project already uses for
// diagnostics (see ColdStartTimer). Latched to ONE emission per process for the
// same reason -- a stuck condition must not flood the debugger. The latch is a
// plain bool because every caller is on the UI thread, inside the wndproc.
//
// "Refused", not "failed": declining to destroy the user's only recoverable
// copy is the guard working as designed, and the message should not send a
// reader hunting for a bug in the writer.
// Returns whether the save actually landed. The one-shot latch above only
// controls the DIAGNOSTIC; the return value is per-call, so a caller that owns
// the abnormal-exit marker can react to every refusal, not just the first one
// (see on_clean_exit).
bool save_session_or_report(const std::filesystem::path& file,
                            const litepdf::core::SessionState& s) {
    if (litepdf::core::save_session(file, s)) return true;
    static bool reported = false;
    if (reported) return false;
    reported = true;
    // save_session returns false from five sites and this is the only signal
    // any of them ever produces, so the message must not guess which one
    // fired. Name the file and the one extra breadcrumb that is cheap to
    // compute: the .v1.bak path, since an occupied backup is the STICKY
    // failure mode (it repeats on every save, unlike a transient lock or a
    // full disk) and therefore the most likely one a developer is chasing.
    std::filesystem::path bak = file;
    bak.replace_extension(L".v1.bak");
    std::wstring msg =
        L"LitePDF: session save REFUSED for ";
    msg += file.wstring();
    msg += L" (tabs will not persist until this clears). If ";
    msg += bak.wstring();
    msg += L" exists and cannot be overwritten, that is the likely sticky cause.\n";
    OutputDebugStringW(msg.c_str());
    return false;
}

// #52. Accelerators pre-empt every child window (see IDM_FIND_CLOSE), so a
// Ctrl+C or Ctrl+A meant for an edit control reaches MainWindow as WM_COMMAND
// and must be handed back. Keyed on the window CLASS, so another standard EDIT
// control added later needs no change here -- but a different edit class (a
// RichEdit, a custom control) does, and would otherwise be treated as the
// canvas. Every edit control in the app today is a standard EDIT, which reports
// exactly L"Edit"; _wcsicmp makes the L"EDIT" creation spelling irrelevant; a
// subclassed edit (the status bar's page box) keeps its class name.
HWND focused_edit_control() {
    HWND focus = GetFocus();
    if (!focus) return nullptr;
    wchar_t cls[16] = {};
    if (GetClassNameW(focus, cls, static_cast<int>(std::size(cls))) == 0) return nullptr;
    return _wcsicmp(cls, L"Edit") == 0 ? focus : nullptr;
}

// A popup identified by a command it OWNS, never by its position in the bar.
// GetMenuState returns 0xFFFFFFFF for a command the popup does not contain.
// Caveat: MF_BYCOMMAND also searches nested submenus, so if a popup ever gains
// one, choose probe IDs from its own top level.
bool popup_owns(HMENU popup, UINT id) {
    return GetMenuState(popup, id, MF_BYCOMMAND) != static_cast<UINT>(-1);
}
}  // namespace

namespace litepdf::ui {

MainWindow::MainWindow()
    // Phase 6: one dispatcher, shared by every tab's SearchSession.
    // 2 workers is the Phase 6 design default (§4 D5); re-tune once we
    // have perf data on large corpora.
    : search_dispatcher_(
          std::make_unique<litepdf::app::ThreadPoolDispatcher>(2)) {
    mru_.load();
    view_prefs_.load();   // #55, #167: both layout preferences
    // Phase 12: resolve %LOCALAPPDATA%\LitePDF (creates it + crashes\).
    // Empty on failure => session persistence silently disabled everywhere.
    app_data_dir_ = litepdf::app::app_data_dir();
}
MainWindow::~MainWindow() {
    if (haccel_) { DestroyAcceleratorTable(haccel_); haccel_ = nullptr; }
    // search_dispatcher_ is destroyed AFTER tabs_ (reverse declaration
    // order in MainWindow.hpp) — its dtor drains queued tasks so any
    // in-flight search finishes before the pool disappears.
}

std::filesystem::path MainWindow::canonicalize_for_mru(
    const std::filesystem::path& p)
{
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(p, ec);
    return ec ? p : canon;
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = reinterpret_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handle_message(hwnd, msg, w, l);
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

litepdf::core::DocumentView* MainWindow::active_view() {
    if (!tabs_) return nullptr;
    auto* t = tabs_->active_tab();
    return t ? t->view.get() : nullptr;
}

void MainWindow::update_window_title() {
    if (!hwnd_) return;
    auto* t = tabs_ ? tabs_->active_tab() : nullptr;
    std::wstring title = title_base();
    if (t) {
        title += L" \u2014 ";
        title += t->label;
    }
    SetWindowTextW(hwnd_, title.c_str());
}

void MainWindow::open_tab_async(std::filesystem::path path) {
    HWND hwnd = hwnd_;
    // Capture dispatcher by raw ref — it lives for the entire MainWindow
    // lifetime (declared before tabs_ in MainWindow.hpp) and the UI
    // thread waits on window messages, so the dispatcher is guaranteed
    // to be alive when we either construct a DocumentView here or post
    // WM_USER_OPEN_OK. If hwnd is destroyed before PostMessageW runs,
    // the ownership-recovery path (delete raw) still works because
    // DocumentView's dtor tears down its SearchSession before anything
    // else touches the dispatcher.
    auto& dispatcher = *search_dispatcher_;
    std::thread([hwnd, &dispatcher, path = std::move(path)]() {
        litepdf::ui::ColdStartTimer::mark_sub(
            litepdf::ui::ColdStartTimer::Sub::OpenStart);
        litepdf::core::Document doc;
        std::optional<litepdf::core::Document::OpenError> err;
        try {
            err = doc.open(path);
        } catch (...) {
            // open() reports its own failures as an OpenError. Anything that
            // still escapes it (a std::bad_alloc, or a filesystem_error from
            // its existence check) would otherwise reach this thread's
            // boundary and terminate the app; show it as a failed open.
            err = litepdf::core::Document::OpenError::Other;
        }
        litepdf::ui::ColdStartTimer::mark_sub(
            litepdf::ui::ColdStartTimer::Sub::OpenDone);
        if (err.has_value()) {
            // Phase 8 Task 1: NeedsPassword is now a non-fatal handshake.
            // Hand the still-alive Document + path to the UI thread; it
            // runs the modal + retry loop and either re-enters tab
            // construction (success) or drops the Document (cancel /
            // exhaustion).
            if (*err == litepdf::core::Document::OpenError::NeedsPassword) {
                auto* bundle = new PendingPasswordOpen{
                    std::move(doc), std::move(path)};
                // Mirrors the WM_USER_OPEN_OK handoff pattern below: if
                // PostMessageW returns FALSE the bundle is freed here.
                // If it returns TRUE but the HWND is destroyed before
                // dispatch, the OS drops the queued message and the
                // bundle leaks. The leak is bounded (at most one bundle
                // in flight per shutdown) and the OS reclaims process
                // memory; Phase 12 crash-protection may track in-flight
                // bundles in MainWindow if the leak window matters.
                if (!PostMessageW(hwnd, WM_USER_PASSWORD_PROMPT,
                                  reinterpret_cast<WPARAM>(bundle), 0)) {
                    delete bundle;
                    // Phase 12: symmetric with the OK-post-fail path below — a
                    // dropped password-prompt post would otherwise stall a
                    // restore chain forever (no terminal for the in-flight
                    // encrypted open). Post a failure so the chain advances.
                    // Best-effort: fails too if the window is gone (restore moot).
                    PostMessageW(hwnd, WM_USER_OPEN_FAILED,
                                 static_cast<WPARAM>(
                                     litepdf::core::Document::OpenError::Other), 0);
                }
                return;
            }
            // Heap-allocate the path string so the UI handler can include
            // it in the MessageBox. Handler adopts ownership and deletes.
            // Without this, the error dialog says "File not found" but
            // gives no clue WHICH path failed — a real UX gap when a
            // relative CLI arg doesn't resolve against the user's cwd.
            auto* path_copy = new std::wstring(path.wstring());
            if (!PostMessageW(hwnd, WM_USER_OPEN_FAILED,
                              static_cast<WPARAM>(*err),
                              reinterpret_cast<LPARAM>(path_copy))) {
                delete path_copy;
            }
            return;
        }
        try {
            auto tab = std::make_unique<litepdf::core::Tab>();
            tab->path  = path;
            tab->label = path.filename().wstring();
            tab->view  = litepdf::ui::make_document_view(std::move(doc), dispatcher);
            litepdf::ui::ColdStartTimer::mark_sub(
                litepdf::ui::ColdStartTimer::Sub::ViewBuilt);
            // Transfer ownership across thread boundary via raw ptr.
            auto* raw = tab.release();
            // Ownership has crossed the thread boundary. If PostMessageW
            // fails (target HWND destroyed between the hwnd capture and
            // now — e.g., user closed the window while we were opening),
            // there is no consumer to adopt the Tab; delete it here to
            // avoid a leak. Cannot use RAII (unique_ptr scope guard)
            // because release() has already happened — the ownership is
            // external to this scope until the message is received.
            if (!PostMessageW(hwnd, WM_USER_OPEN_OK,
                              reinterpret_cast<WPARAM>(raw), 0)) {
                delete raw;
                // Phase 12: a dropped success would otherwise stall a restore
                // chain forever (no terminal for the in-flight open). Post a
                // failure (lParam 0) so the chain advances. Best-effort: if the
                // OK post failed because the window is gone, this fails too —
                // harmless, restore is moot once the window is destroyed.
                PostMessageW(hwnd, WM_USER_OPEN_FAILED,
                             static_cast<WPARAM>(
                                 litepdf::core::Document::OpenError::Other), 0);
            }
        } catch (...) {
            // DocumentView ctor can throw (e.g., ui-ctx clone or worker
            // thread creation failed). Map to the closest existing error.
            PostMessageW(hwnd, WM_USER_OPEN_FAILED,
                         static_cast<WPARAM>(
                             litepdf::core::Document::OpenError::Other), 0);
        }
    }).detach();
}

// #254: View > Fit Width / Fit Page. The mode setters already refit from the
// stored viewport; apply_viewport() is the canvas's one fit entry (half slot and
// pair page in a spread, full client otherwise) and stays as a defensive refit
// for any path that leaves the stored viewport stale. A repeated command still
// refits and re-kicks, as Ctrl+0 always did.
void MainWindow::apply_fit_mode(litepdf::core::DocumentView::ZoomMode mode) {
    using ZoomMode = litepdf::core::DocumentView::ZoomMode;
    assert(mode != ZoomMode::Custom);   // Custom is not a fit mode
    auto* view = active_view();
    if (!view || !canvas_) return;
    if (mode == ZoomMode::FitPage) view->set_zoom_mode_fit_page();
    else                           view->set_zoom_mode_fit_width();
    canvas_->apply_viewport();
    kick_render(view->current_page(), litepdf::ui::KickReason::Zoom);
    schedule_session_save();  // Phase 12: zoom mode changed
}

void MainWindow::kick_render(int page, litepdf::ui::KickReason reason) {
    // Only the continuous strip consults the reason; both paged branches below
    // behave as before. Every call site still names one (no default argument).
    auto* view = active_view();
    if (!view || !canvas_) return;

    // #55, spec 3.4: the strip branch, by reason. It submits through the
    // canvas's own scheduler, so it opens no paged submission batch: the paged
    // next_render_seq binds page anchors the strip does not use.
    if (canvas_->layout() == litepdf::ui::LayoutKind::Strip) {
        const auto a = litepdf::ui::strip_kick_actions(reason);
        if (a.refit) canvas_->apply_viewport();
        // #57: a zoom change reaches the readout in the same message.
        if (a.refresh_readout) refresh_zoom_readout();
        // The active tab's stored strip position when `a.restore_tab_position`
        // (spec 7.4): only a TabSwitch kick restores, and only a tab that last
        // left while the strip showed it has one.
        const litepdf::ui::StripTabState* restore_ptr = nullptr;
        if (a.restore_tab_position && tabs_) {
            auto* tab = tabs_->active_tab();
            if (tab && tab->strip_state) restore_ptr = &tab->strip_state.value();
        }
        canvas_->strip_kick(a, restore_ptr);
        return;
    }

    HWND target = canvas_->hwnd();
    // Stamp every render with the canvas epoch at submit time so a result
    // that lands after a tab switch (e.g. the last-restored tab's render
    // arriving after restore_finish re-activates the saved tab) is dropped
    // by the canvas instead of painted over the now-active tab (issue #35).
    const std::uint64_t epoch = canvas_->render_epoch();
    // One submission batch: both halves of a spread carry this seq, and it is
    // what binds the pending page anchor to this submission (PR-A2 §3.2).
    const std::uint64_t seq = canvas_->next_render_seq();

    if (view->dual_page()) {
        // (Phase 8 D10) Spread layout: snap to the LEFT page of the
        // pair containing `page` (cover-rule + odd-tail handled by the
        // helper) and submit two render requests.
        //
        // Canonicalize the pair FIRST: the fit is derived from current_page, so
        // deriving it before the snap fits the wrong page.
        const int total = view->page_count();
        const int left  = litepdf::ui::dual_page_compute_left(page, total);
        const int right = litepdf::ui::dual_page_compute_right(left, total);
        view->cancel_stale_renders(0);
        // Route through the canvas so the page-change observer fires -- the
        // thumbnail highlight is wrong in spread mode without it. No anchor:
        // this runs on EVERY spread render, same-page ones included, and a
        // snap must leave the reader's scroll position alone.
        canvas_->change_current_page(left);
        canvas_->apply_viewport();
        // #57: this branch returns early, so it carries its own refresh.
        refresh_zoom_readout();

        view->request_render(left,
            [target, epoch, left, seq](fz_pixmap* p, fz_context* worker_ctx) {
                PdfCanvas::post_render_done(target, p, worker_ctx, epoch, left, seq);
            });
        if (right >= 0) {
            view->request_render(right,
                [target, epoch, right, seq](fz_pixmap* p, fz_context* worker_ctx) {
                    PdfCanvas::post_render_done_right(target, p, worker_ctx,
                                                      epoch, right, seq);
                });
        }
        InvalidateRect(canvas_->hwnd(), nullptr, FALSE);
        return;
    }

    canvas_->apply_viewport();
    // #57: the fit is re-derived by now, so the readout changes in the same
    // message as the command that caused it.
    refresh_zoom_readout();

    view->request_render_with_prefetch(page,
        [target, epoch, page, seq](fz_pixmap* p, fz_context* worker_ctx) {
            PdfCanvas::post_render_done(target, p, worker_ctx, epoch, page, seq);
        },
        [target, epoch](litepdf::core::Document::TextPage t) {
            PdfCanvas::post_text_ready(target, std::move(t), epoch);
        });
}

void MainWindow::refresh_zoom_readout() {
    if (!status_bar_) return;
    auto* v = active_view();
    if (!v) return;
    // A document with no pages has nothing to magnify: DocumentView reports
    // 1.0 for it, but the page box beside the readout is empty, so the readout
    // is too. 0 formats as the empty string.
    status_bar_->set_zoom(v->page_count() > 0 ? v->zoom_pct() : 0.0f);
}

void MainWindow::navigate_click(int page) {
    auto* v = active_view();
    if (!v || !canvas_) return;
    // #55, spec 3.4 / 6.3: the strip navigates in its own coordinates, before
    // the paged early return below, so going to the current page while mid-page
    // scrolls back to its anchor. No PageAnchor; the kick only reschedules.
    if (canvas_->layout() == litepdf::ui::LayoutKind::Strip) {
        canvas_->strip_navigate(page);
        kick_render(page, litepdf::ui::KickReason::Navigate);
        return;
    }
    const int  total   = v->page_count();
    const bool spread  = canvas_->dual_page();
    const auto canon   = [&](int p) {
        return spread ? litepdf::ui::dual_page_compute_left(p, total) : p;
    };
    // `view_moves` MUST be computed before change_current_page: afterwards
    // canon(v->current_page()) would equal canon(page), collapsing it to false
    // on exactly the clicks that do move the view.
    // The anchor is installed AFTER instead -- the opposite of
    // navigate_to_page's install-before-change rule -- because whether to
    // install at all depends on change_current_page's return value. Safe only
    // while no observer navigates or reads the pending anchor.
    const bool view_moves = canon(page) != canon(v->current_page());
    if (!canvas_->change_current_page(page)) return;
    if (view_moves) {
        canvas_->set_pending_anchor(litepdf::ui::PageAnchor::top());
    }
    kick_render(page, litepdf::ui::KickReason::Navigate);
}

HWND MainWindow::left_pane_hwnd() const {
    // Phase 7 Task 8: return whichever left-dock pane is visible.
    // Mutual exclusion (F4/F5 handlers) guarantees at most one is
    // visible at a time, so order of these checks doesn't matter.
    if (outline_ && outline_->visible()) return outline_->hwnd();
    auto* v = const_cast<MainWindow*>(this)->active_view();
    if (v) {
        if (auto* tp = v->thumb_pane(); tp && tp->visible()) {
            return tp->hwnd();
        }
    }
    return nullptr;
}

void MainWindow::send_to_thumb_panes(UINT msg, WPARAM w, LPARAM l) {
    if (!tabs_) return;
    for (int i = 0, n = tabs_->count(); i < n; ++i) {
        auto* t = tabs_->tab_at(i);
        if (!t || !t->view) continue;
        if (auto* tp = t->view->thumb_pane(); tp && tp->hwnd()) {
            SendMessageW(tp->hwnd(), msg, w, l);
        }
    }
}

void MainWindow::on_layout() {
    if (!hwnd_) return;
    RECT rc; GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const UINT dpi = GetDpiForWindow(hwnd_);

    // PR-B: the status bar owns the bottom strip. Everything laid out below
    // measures against `layout_h`, not the raw client height. THREE call sites
    // depend on this, not one -- see (b) and the splitter drag clamp.
    const int status_h = status_bar_ ? status_bar_->height_px() : 0;
    const int layout_h = std::max(0, h - status_h);
    if (status_bar_ && status_bar_->hwnd() && status_bar_->visible()) {
        RECT sb = { 0, layout_h, w, h };
        status_bar_->set_bounds(sb);
    }

    // Tab strip: only when there's at least one tab, and never in full screen
    // (#54 D4: this pass re-shows the strip whenever tab_h > 0).
    const int tab_h = tab_strip_height(dpi);
    if (tabs_) {
        tabs_->set_visible(tab_h > 0);
        if (tab_h > 0) {
            SetWindowPos(tabs_->hwnd(), nullptr,
                         0, 0, w, tab_h,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    const int row_y = tab_h;

    // Phase 6 Tasks 12-13: reserve bottom space for splitter + results
    // panel when visible. Splitter is 4 DIP tall, docked immediately
    // above the panel. When the panel is hidden, both vanish and the
    // canvas spans the full remaining vertical strip.
    // #93: the stored height is clamped against the live strip, the way
    // left_pane_width_px_ is below; a window that shrank would otherwise
    // push the splitter and the query row above the tab strip. Visibility
    // decides the splitter, not panel_h, which a tiny window can clamp to 0.
    const bool panel_shown = results_panel_ && results_panel_->visible();
    const int panel_h = panel_shown
                         ? clamp_results_panel_height(results_panel_height_px_)
                         : 0;
    const int splitter_h = panel_shown
                           ? MulDiv(4, static_cast<int>(dpi), 96) : 0;
    const int row_h = std::max(0, layout_h - row_y - splitter_h - panel_h);
    const int canvas_bottom = row_y + row_h;

    // Phase 7 Task 8: left dock — at most one of outline / thumb pane
    // is visible at a time (F4/F5 mutual exclusion). When either is
    // visible, the VerticalSplitter (4 DIP wide) sits immediately to
    // its right and the canvas takes the remaining width.
    HWND left_hwnd = left_pane_hwnd();
    const int v_splitter_w = (left_hwnd != nullptr)
                              ? MulDiv(4, static_cast<int>(dpi), 96) : 0;
    // Clamp left_pane_width_px_ to the live client width — handles
    // window-shrink races where the saved width would push the canvas
    // off-screen. Same min/max as the v_splitter_->set_on_drag clamp.
    int left_w = 0;
    if (left_hwnd != nullptr) {
        const int min_w = MulDiv(120, static_cast<int>(dpi), 96);
        const int max_w = std::max(min_w + 1, w - 100);
        left_w = std::clamp(left_pane_width_px_, min_w, max_w);
    }

    if (left_hwnd != nullptr) {
        SetWindowPos(left_hwnd, nullptr,
                     0, row_y, left_w, row_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (v_splitter_ && v_splitter_->hwnd()) {
            RECT vr = { left_w, row_y,
                        left_w + v_splitter_w, row_y + row_h };
            v_splitter_->set_bounds(vr);
            ShowWindow(v_splitter_->hwnd(), SW_SHOW);
        }
        if (canvas_) {
            // Guard: if window is narrower than the left dock + splitter,
            // clamp canvas width to 0 rather than passing a negative
            // value to SetWindowPos (undefined behavior).
            const int canvas_w = std::max(0, w - left_w - v_splitter_w);
            SetWindowPos(canvas_->hwnd(), nullptr,
                         left_w + v_splitter_w, row_y, canvas_w, row_h,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    } else {
        if (v_splitter_ && v_splitter_->hwnd()) {
            ShowWindow(v_splitter_->hwnd(), SW_HIDE);
        }
        if (canvas_) {
            SetWindowPos(canvas_->hwnd(), nullptr,
                         0, row_y, w, row_h,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    // Splitter + results panel bottom strip.
    if (splitter_) {
        if (panel_shown) {
            // Clipped to layout_h like the panel below: in a client too
            // short for the tab strip, splitter and status bar together it
            // would otherwise overlap the status bar.
            const int split_top = std::min(canvas_bottom, layout_h);
            RECT sr = { 0, split_top, w,
                        std::min(split_top + splitter_h, layout_h) };
            splitter_->set_bounds(sr);
            if (splitter_->hwnd()) {
                ShowWindow(splitter_->hwnd(), SW_SHOW);
            }
        } else if (splitter_->hwnd()) {
            ShowWindow(splitter_->hwnd(), SW_HIDE);
        }
    }
    if (panel_shown) {
        // min(): a client shorter than the tab strip + splitter leaves no
        // room at all; never hand the panel a negative height.
        RECT pr = { 0, std::min(canvas_bottom + splitter_h, layout_h),
                    w, layout_h };
        results_panel_->set_bounds(pr);
    }

    // Phase 6 Task 10: anchor the find bar to the canvas's top-right.
    // Only when visible — reposition() calls SetWindowPos which would
    // otherwise force a move even though the window stays hidden.
    if (find_bar_ && find_bar_->visible() && canvas_) {
        RECT cr;
        GetWindowRect(canvas_->hwnd(), &cr);
        // Convert canvas screen rect to MainWindow client-space so
        // reposition() (which treats the rect as child coordinates)
        // anchors inside the canvas region.
        POINT tl = { cr.left,  cr.top    };
        POINT br = { cr.right, cr.bottom };
        ScreenToClient(hwnd_, &tl);
        ScreenToClient(hwnd_, &br);
        RECT cr_client = { tl.x, tl.y, br.x, br.y };
        find_bar_->reposition(cr_client);
    }
}

int MainWindow::clamp_results_panel_height(int h) const {
    // Minimums in DIP: the panel keeps its 32-DIP query row plus the list
    // header and about one row; the canvas keeps 100.
    constexpr int kPanelMinDip  = 80;
    constexpr int kCanvasMinDip = 100;
    RECT rc; GetClientRect(hwnd_, &rc);
    const UINT dpi = GetDpiForWindow(hwnd_);
    // The strip the canvas and the panel share -- the same terms on_layout
    // subtracts: status bar, tab strip, splitter.
    const int status_h   = status_bar_ ? status_bar_->height_px() : 0;
    const int tab_h      = tab_strip_height(dpi);
    const int splitter_h = MulDiv(4, static_cast<int>(dpi), 96);
    const int avail_h    = static_cast<int>(rc.bottom - rc.top)
                           - status_h - tab_h - splitter_h;
    return detail::clamp_bottom_panel_height(
        h, avail_h,
        MulDiv(kPanelMinDip,  static_cast<int>(dpi), 96),
        MulDiv(kCanvasMinDip, static_cast<int>(dpi), 96));
}

void MainWindow::toggle_outline() {
    if (!outline_) return;
    if (outline_->visible()) {
        outline_->hide();
    } else {
        // Phase 7 Task 8: F4/F5 mutual exclusion — hide the active tab's
        // thumb pane (if currently visible) before showing outline.
        if (auto* v = active_view()) {
            if (auto* tp = v->thumb_pane(); tp && tp->visible()) {
                tp->hide();
                if (auto* t = tabs_->active_tab()) t->thumb_visible = false;
            }
        }
        // Populate from the active tab's outline before showing. The on-
        // tab-switch restore path (case TCN_SELCHANGE) repopulates from
        // the incoming tab, but a fresh F5 on a tab that was never
        // switched away from would otherwise show an empty TreeView —
        // observed regression (handoff doc 2026-05-01) on bookmarks.pdf
        // first-launch + F5 with a single tab open. Re-populating on
        // every show is cheap (O(entries) and outlines are small) and
        // keeps the F5 and tab-switch paths aligned.
        if (auto* v = active_view()) {
            const auto& entries = v->document().outline();
            outline_->clear();
            if (!entries.empty()) outline_->populate(entries);
        }
        outline_->show();
    }
    on_layout();
    // Rendering follows the new canvas size so FitWidth stays correct.
    // on_tab_switch's outgoing-snapshot writes outline_visible back into
    // the active Tab when the user switches away -- that's the single
    // source of truth, so we don't write it here.
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
}

void MainWindow::on_toggle_status_bar() {
    // #59: window-level state, so no active_view() gate -- the toggle works
    // with no document open.
    if (!status_bar_) return;
    set_status_bar_visible(!status_bar_->visible());
}

void MainWindow::set_status_bar_visible(bool visible) {
    if (!status_bar_ || status_bar_->visible() == visible) return;
    status_bar_->set_visible(visible);
    on_layout();
    // The canvas just changed height. Its own WM_SIZE resubmits only when the
    // render target has to be recreated, so without this a fit mode would keep
    // the fit it derived for the old height.
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
}

int MainWindow::tab_strip_height(UINT dpi) const {
    // #54 D4: 0 in full screen. TabManager::strip_height is never 0 while its
    // HWND exists, so the flag has to be applied here, once, for both readers.
    if (full_screen_) return 0;
    return (tabs_ && tabs_->count() > 0) ? tabs_->strip_height(dpi) : 0;
}

void MainWindow::toggle_full_screen() {
    if (full_screen_) {
        exit_full_screen();
    } else {
        enter_full_screen();
    }
}

void MainWindow::enter_full_screen() {
    // #54, spec 3.3. The steps run in this order on purpose.
    // 1. A posted command can arrive while minimized; entering there would set
    //    the flag on a window the geometry guard never re-fits, so it is ignored.
    if (full_screen_ || !hwnd_ || IsIconic(hwnd_)) return;
    // 2. The placement to return to (normal rect and maximized state); on
    //    failure stay windowed. length must be set before the call.
    pre_full_screen_ = {};
    pre_full_screen_.length = sizeof(pre_full_screen_);
    if (!GetWindowPlacement(hwnd_, &pre_full_screen_)) return;
    // 2a. The monitor the reader sees the window on, taken before step 3: a
    //     window maximized on one monitor can have its normal rect on another,
    //     and SW_RESTORE moves it there.
    HMONITOR target = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    // 3. Un-maximize first (D2), so the borderless window never carries
    //    WS_MAXIMIZE. The flag is not set yet: this WM_SIZE is a windowed one,
    //    and the save it arms fires after step 4 and writes the saved placement.
    if (IsZoomed(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    // 3a. Restored on exit (D5).
    status_bar_before_full_screen_ = status_bar_ && status_bar_->visible();
    // 4. Before any call that lays out, so every on_layout pass sees it.
    full_screen_ = true;
    // 5.
    set_status_bar_visible(false);
    // 6. The menu stays in menu_; WM_DESTROY frees it if still detached (D12).
    SetMenu(hwnd_, nullptr);
    // 7. Drop the frame; WS_CLIPCHILDREN and WS_VISIBLE stay.
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    SetWindowLongPtrW(hwnd_, GWL_STYLE,
                      style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
    // 8. Cover the monitor from step 2a, taskbar included. HWND_TOP, not
    //    HWND_TOPMOST: a topmost window would stay above other programs after
    //    Alt+Tab.
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(target, &mi)) {
        const RECT& m = mi.rcMonitor;
        SetWindowPos(hwnd_, HWND_TOP, m.left, m.top,
                     m.right - m.left, m.bottom - m.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        // Still apply the style change; the window keeps its rect.
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                     SWP_NOZORDER | SWP_NOOWNERZORDER);
    }
    // 9.
    on_layout();
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
}

void MainWindow::exit_full_screen() {
    // #54, spec 3.3: enter in reverse. The flag is cleared first, so every
    // layout pass below shows the tab strip again.
    if (!full_screen_) return;
    full_screen_ = false;
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    SetWindowLongPtrW(hwnd_, GWL_STYLE,
                      style | static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
    SetMenu(hwnd_, menu_);
    // Restores the normal rect and the maximized state together. A rect that
    // would be completely off-screen is moved by the call itself; that is
    // accepted as is. D10a: landing on a monitor at another scale sends
    // WM_DPICHANGED from inside this call; placing_ makes it keep the restored
    // rect instead of applying its DPI-scaled suggestion.
    placing_ = true;
    SetWindowPlacement(hwnd_, &pre_full_screen_);
    placing_ = false;
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                 SWP_NOZORDER | SWP_NOOWNERZORDER);
    set_status_bar_visible(status_bar_before_full_screen_);
    on_layout();
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
    schedule_session_save();
}

void MainWindow::refit_full_screen() {
    // #54 D10: the idempotent check every posted WM_USER_FULL_SCREEN_REFIT runs.
    // It reads the state at the time it runs, so one left in the queue across an
    // exit or a re-entry does nothing wrong. Iconic is skipped: a minimized
    // window's parked rect (-32000, ...) never matches a monitor.
    if (!full_screen_ || !hwnd_ || IsIconic(hwnd_)) return;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const RECT& m = mi.rcMonitor;
    if (!detail::full_screen_needs_refit(wr, m, false)) return;
    SetWindowPos(hwnd_, nullptr, m.left, m.top, m.right - m.left, m.bottom - m.top,
                 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}

void MainWindow::on_goto_page() {
    // #48. This guard is required, not redundant. The GRAYED menu state stops
    // only the routes that pass WM_INITMENUPOPUP (the accelerator and the
    // menu); a posted WM_COMMAND skips it. And while a mouse-opened View popup
    // is up, a second instance can open a 0-page document between the enable
    // check and the click. Keep it the same expression as the View arm's
    // EnableMenuItem for IDM_VIEW_GOTO_PAGE.
    if (!status_bar_ || !status_bar_->page_box_enabled()) return;
    // #54 D6 (H4): leave full screen first. The box lives in the status bar, which
    // full screen hides; showing the bar inside full screen would break D5's
    // save/restore, and focusing an invisible box would let page_box_has_focus()
    // claim the next ESC. After the guard, so a refused Ctrl+G stays full screen.
    if (full_screen_) exit_full_screen();
    // The box lives in the status bar, so a hidden bar is shown first and
    // stays shown: there is no reliable hook to hide it again afterwards (the
    // box's WM_KILLFOCUS reverts text and tells no one), and the bar's
    // visibility is not persisted anyway.
    if (!status_bar_->visible()) set_status_bar_visible(true);
    status_bar_->focus_page_box();
}

void MainWindow::toggle_thumbs() {
    // Phase 7 Task 8: F4 handler. Implements D10 logic:
    //   - F4 with thumb visible → hide thumb (no need to touch outline).
    //   - F4 with thumb hidden  → if outline visible, hide outline; show thumb.
    //   - VerticalSplitter visibility tracks left_pane_hwnd() (handled in on_layout).
    auto* v = active_view();
    if (!v || !hwnd_) return;

    // Lazily create the thumb pane on first F4 for this tab. Construction
    // also seeds set_renderer / set_cache / set_page_count + current page,
    // so the very first F4 immediately starts rendering visible thumbs.
    HINSTANCE hinst = reinterpret_cast<HINSTANCE>(
        GetWindowLongPtrW(hwnd_, GWLP_HINSTANCE));
    auto* tp = v->ensure_thumb_pane(hinst, hwnd_);
    // Click-to-navigate. Re-set on every toggle (idempotent — ThumbnailPane
    // just overwrites the std::function). Route through navigate_click (same
    // as the outline pane) so the T7 page-change observer fires — keeps the
    // thumb pane's own current-page highlight in sync with the canvas, and
    // matches the behavior of every other navigation site (PgUp/PgDn,
    // outline click, search jump).
    // Capture `this` because MainWindow outlives every DocumentView
    // (tabs_ is destroyed during ~MainWindow before the HWND tear-down
    // completes via OS WM_NCDESTROY cascade).
    tp->set_on_navigate([this](int page) {
        navigate_click(page);
    });

    if (tp->visible()) {
        tp->hide();
        if (auto* t = tabs_ ? tabs_->active_tab() : nullptr) {
            t->thumb_visible = false;
        }
    } else {
        // Mutual exclusion: hide outline if it was the visible left pane.
        // Reset outline_visible too so on_tab_switch's restore path
        // doesn't bring outline back on a tab-switch round-trip.
        // Symmetric with toggle_outline()'s thumb_visible=false reset.
        if (outline_ && outline_->visible()) {
            outline_->hide();
            if (auto* t = tabs_ ? tabs_->active_tab() : nullptr) {
                t->outline_visible = false;
            }
        }
        tp->show();
        if (auto* t = tabs_ ? tabs_->active_tab() : nullptr) {
            t->thumb_visible = true;
        }
    }
    on_layout();
    // Canvas width may have changed — recompute fit-zoom + resubmit.
    kick_render(v->current_page(), litepdf::ui::KickReason::Layout);
}

void MainWindow::on_outline_navigate(int page) {
    auto* view = active_view();
    if (!view || !canvas_) return;
    // navigate_click fires the T7 page-change observer (T8 wires this to the
    // per-tab thumbnail pane), anchors the new page at its top when the view
    // actually moves, and renders -- it no-ops when the page does not move.
    navigate_click(page);
}

void MainWindow::on_tab_switch(int new_index, int old_index) {
    // Snapshot outgoing state. cancel_background_renders() flags the
    // outgoing view's queued P1 prefetch and P3 thumbnails so its workers
    // stop competing with the incoming tab for CPU. Queued P0s still run
    // (see RenderEngine::cancel_background). This is a performance
    // optimization, not a correctness measure: the cross-tab drop
    // safety of any in-flight pixmap is guaranteed by the per-render
    // escrow ctx (see PdfCanvas::post_render_done).
    if (old_index >= 0) {
        if (auto* outgoing = tabs_->tab_at(old_index)) {
            auto p = canvas_ ? canvas_->pan() : PdfCanvas::Pan{0.0f, 0.0f};
            // #55, spec 7.4: the strip's own position is strip_state below, and
            // its pan is not a paged pan. A tab left in the strip that comes back
            // paged (the preference turned off meanwhile) must land at its
            // current page's top, so the paged pan snapshot is zero.
            if (canvas_ && canvas_->layout() == litepdf::ui::LayoutKind::Strip) {
                p = PdfCanvas::Pan{0.0f, 0.0f};
            }
            outgoing->pan_x = p.x;
            outgoing->pan_y = p.y;
            // #55, spec 7.4: the strip's position, before set_view resets it;
            // empty when the canvas shows a paged layout.
            outgoing->strip_state = canvas_ ? canvas_->strip_tab_state()
                                            : std::nullopt;
            outgoing->outline_visible = outline_ && outline_->visible();
            // Phase 7 Task 8 / D11: snapshot outgoing tab's thumb-pane
            // visibility into the Tab struct. Live pane->visible() is
            // the source of truth (the Tab struct flag may have lagged
            // if the pane was hidden via mutual exclusion in the F5
            // handler), then hide the pane unconditionally so the
            // incoming tab's pane lifecycle starts clean.
            if (outgoing->view) {
                if (auto* tp = outgoing->view->thumb_pane()) {
                    outgoing->thumb_visible = tp->visible();
                    if (tp->visible()) tp->hide();
                }
                outgoing->view->cancel_background_renders();
                // (#159) Every tab owns its own L1, so without this N tabs
                // left zoomed in hold N full budgets while only the active
                // tab is on screen. Keep the pages it shows, so switching
                // back is still an L1 hit. set_active also reports a
                // "switch" to the tab already active (Ctrl+N on itself, a
                // search result in it, session restore); that tab stays on
                // screen, so it keeps its cache.
                if (new_index != old_index) {
                    auto& v = *outgoing->view;
                    const auto shown = litepdf::ui::shown_pages(
                        v.current_page(), v.page_count(), v.dual_page());
                    // The canvas still shows the outgoing view here (its
                    // set_view is below), so a strip tab's visible pages are
                    // read from it. A paged tab keeps its shown pages, as
                    // before.
                    const bool strip_shown =
                        canvas_ && canvas_->layout() == litepdf::ui::LayoutKind::Strip;
                    const std::vector<int> strip_pages =
                        strip_shown ? canvas_->strip_retained_pages(v.l1_capacity())
                                    : std::vector<int>{};
                    v.trim_l1_for_background(litepdf::ui::background_retain_pages(
                        strip_shown, strip_pages, shown));
                }
            }
        }
    }

    auto* incoming = tabs_->active_tab();
    if (canvas_) {
        canvas_->set_view(incoming ? incoming->view.get() : nullptr);
        // PR-B: set_view's null branch returns before firing the page-change
        // observer, so the indicator would otherwise keep showing the closed
        // document's page. This is the only path to the empty state.
        if (!incoming && status_bar_) status_bar_->set_empty();
        // (Phase 8 D9) Carry the incoming tab's Invert Colors polarity
        // onto the canvas chrome so a switch lands on a chrome that
        // matches the tab's page bitmap. Empty-tabs case clears it.
        canvas_->set_invert_chrome(incoming && incoming->view
                                       ? incoming->view->invert_colors()
                                       : false);
        // (Phase 8 D10) Same per-tab carry for two-page-spread layout, and
        // (#55) the continuous strip: the incoming tab's effective layout, or
        // PagedSingle when no tab is left. After set_invert_chrome, which does
        // not depend on the layout (spec 3.4, deviation 3).
        apply_effective_layout(incoming, false);
        // #171: after the layout, whose switch zeroes the pan when the two tabs
        // differ (set_dual_page). A spread tab sits beside a non-spread one more
        // often than beside another spread.
        if (incoming) canvas_->set_pan(incoming->pan_x, incoming->pan_y);
        else          canvas_->set_pan(0.0f, 0.0f);
    }

    if (outline_) {
        outline_->clear();
        if (incoming) {
            const auto& entries = incoming->view->document().outline();
            if (!entries.empty() && incoming->outline_visible) {
                outline_->populate(entries);
                outline_->show();
            } else {
                outline_->hide();
            }
        } else {
            outline_->hide();
        }
    }

    // Phase 7 Task 8 / D11: restore incoming tab's thumb-pane visibility.
    // Mutual exclusion still holds — if incoming has BOTH thumb_visible
    // and outline_visible (shouldn't happen post-T8, but defensive),
    // outline wins because its show() above already ran.
    if (incoming && incoming->view && incoming->thumb_visible
        && (!outline_ || !outline_->visible()))
    {
        // Lazy-create the pane if this tab's first F4 was followed by a
        // tab switch before any second F4. ensure_thumb_pane is
        // idempotent — returns the existing pane on subsequent calls.
        HINSTANCE hinst = reinterpret_cast<HINSTANCE>(
            GetWindowLongPtrW(hwnd_, GWLP_HINSTANCE));
        auto* tp = incoming->view->ensure_thumb_pane(hinst, hwnd_);
        // Re-bind navigate callback — see toggle_thumbs for rationale.
        // Each tab has its own pane instance, so the callback storage
        // is per-tab; binding once on first show is enough but
        // re-binding on every show is cheap and trivially correct.
        tp->set_on_navigate([this](int page) {
            navigate_click(page);
        });
        // The page count may have shifted between when ensure_thumb_pane
        // first ran and now (it shouldn't, since DocumentView's page
        // count is immutable for a fixed Document, but defense-in-depth
        // for future re-open paths). set_page_count also clears any
        // pending in-flight renders, which is fine: WM_DRAWITEM will
        // re-queue cache misses on the next paint.
        tp->set_page_count(incoming->view->page_count());
        tp->set_current_page(incoming->view->current_page());
        tp->show();
    }

    on_layout();
    update_window_title();

    if (incoming && canvas_) {
        // The kick refits for the current viewport, through the canvas, which
        // knows the slot a page fits. Not here (#167): the tab already shown gets
        // a kick that keeps the strip's layout, and a full-width fit under it
        // would draw two-column pages at twice their layout size.
        kick_render(incoming->view->current_page(), litepdf::ui::tab_switch_reason(new_index, old_index));
    } else if (canvas_) {
        InvalidateRect(canvas_->hwnd(), nullptr, FALSE);
    }

    // Phase 6 Task 10: refresh canvas hits-source + counter for the new
    // active view. The HitsFn callback itself just closes over `this`
    // and looks up active_view() each paint, so the binding is stable
    // across tab switches — but we still need to replace the
    // current-hit highlight carried over from the outgoing tab with the
    // incoming tab's own, which the counter shows (#274), and refresh the
    // find bar counter.
    update_canvas_hits_source();
    if (canvas_) {
        const auto* v = active_view();
        canvas_->set_current_hit(v ? v->search().current() : std::nullopt);
    }
    update_find_counter();

    schedule_session_save();  // Phase 12: active tab / open set changed
}

void MainWindow::apply_effective_layout(litepdf::core::Tab* tab, bool carry_position) {
    if (!canvas_) return;
    auto* v = tab ? tab->view.get() : nullptr;
    const auto target = litepdf::ui::effective_layout(
        v != nullptr, v && v->dual_page(), view_prefs_.continuous_scroll(),
        view_prefs_.two_page_continuous(),
        v && litepdf::ui::strip_format_ok(v->source_path(), v->page_count()));
    litepdf::ui::apply_layout(*canvas_, v, target, carry_position);
}

litepdf::ui::ContinuousMenuState MainWindow::continuous_item_state() {
    auto* v = active_view();
    // Qualified: a member named like the free function would hide it.
    return litepdf::ui::continuous_menu_state(
        v != nullptr,
        v && litepdf::ui::strip_format_ok(v->source_path(), v->page_count()),
        v && v->dual_page(), view_prefs_.continuous_scroll(),
        view_prefs_.two_page_continuous());
}

void MainWindow::on_tab_close_request(int index) {
    if (!tabs_) return;
    // #237: a close dispatched during a print (by the print dialogs' modal
    // loops or PrintJob's abort procedure) is dropped, not deferred: closing
    // the tab would free the Document the print job is still reading, and a
    // close the user made before the print ends should not land after it.
    // The user can close the tab once the print ends.
    if (print_running_) return;
    // #258 spec 3.6: closing the copy's tab ends the copy first, then the close
    // proceeds (nothing holds the Document across a pump, unlike print).
    // tab_at returns null for a negative or stale index; close_tab
    // bounds-checks later.
    if (auto* t = tabs_->tab_at(index);
        t && pending_copy_.identity().view == t->view.get()) {
        cancel_pending_copy();
    }
    // CrossTabSearch holds every searched tab's DocumentView by raw pointer
    // until clear(), so drop its sentinel and restore the per-session
    // observers BEFORE destroying the tab. Do it whether or not the results
    // panel is visible: F6 hides the panel and keeps the results, and a view
    // left in there is written to by the next dispatch() or clear(). Also
    // defense-in-depth against C2 while a scan is in flight: the chained
    // observer lambda held by each SearchSession captures
    // `view` / `sess` by raw pointer; clearing now means any task that
    // finishes during ~SearchSession's drain (C1) will see an expired
    // weak_sentinel and return early without touching the dying view.
    if (cross_tab_) cross_tab_->clear();
    if (results_panel_) {
        // Push the now-empty hit count down to the virtual ListView so it
        // invalidates any stale row display. Without this the list keeps
        // SetItemCountEx(N) from the prior dispatch; subsequent paint or
        // focus events would issue LVN_GETDISPINFO for rows 0..N-1,
        // which still have proper bounds checks but leave the list
        // visually stuck on dead rows. Belt-and-braces hygiene.
        results_panel_->refresh_count();
    }
    tabs_->close_tab(index);
    // close_tab() fires on_switch only when the active tab *instance* changes
    // (closing the active tab, or dropping the last tab -> new_active=-1);
    // on_tab_switch() then rebinds the canvas / outline / layout to the new
    // active view. Closing a non-active tab leaves the active view bound and
    // needs no canvas work, so no further work is needed here either way.
    schedule_session_save();  // Phase 12: a closed tab changes the set
}

// ---------------- Phase 12: crash-safe session persistence -----------------

litepdf::core::SessionState MainWindow::capture_session() const {
    litepdf::core::SessionState s;
    s.version = litepdf::core::kSessionVersion;

    WINDOWPLACEMENT live{}; live.length = sizeof(live);
    if (GetWindowPlacement(hwnd_, &live)) {
        // #54 D3: in full screen the live normal rect is the monitor; save the
        // placement from before entry, or a crash restore would bring back a
        // framed, monitor-sized window.
        const WINDOWPLACEMENT& wp =
            detail::session_placement(full_screen_, live, pre_full_screen_);
        s.window.flags = static_cast<int>(wp.flags);
        s.window.show  = static_cast<int>(wp.showCmd);
        s.window.x = wp.rcNormalPosition.left;
        s.window.y = wp.rcNormalPosition.top;
        s.window.w = wp.rcNormalPosition.right  - wp.rcNormalPosition.left;
        s.window.h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
    }
    // active_tab is stored as the index WITHIN the filtered (non-empty-path)
    // tab list we actually emit, NOT the raw TabManager index — so validate()'s
    // range check is meaningful and restore lands on the right document.
    const int raw_active = tabs_ ? tabs_->active_index() : -1;
    const int count      = tabs_ ? tabs_->count() : 0;
    s.active_tab = -1;
    for (int i = 0; i < count; ++i) {
        auto* tab = tabs_->tab_at(i);
        if (!tab || tab->path.empty()) continue;
        if (i == raw_active) s.active_tab = static_cast<int>(s.tabs.size());
        litepdf::core::SessionTab st;
        st.path = tab->path;
        if (auto* v = tab->view.get()) {
            st.page = v->current_page();
            switch (v->zoom_mode()) {
                case litepdf::core::DocumentView::ZoomMode::FitWidth:
                    st.zoom_mode = litepdf::core::SessionZoom::FitWidth; break;
                case litepdf::core::DocumentView::ZoomMode::FitPage:
                    st.zoom_mode = litepdf::core::SessionZoom::FitPage;  break;
                case litepdf::core::DocumentView::ZoomMode::Custom:
                    st.zoom_mode = litepdf::core::SessionZoom::Custom;   break;
            }
            st.zoom_scale = v->zoom_pct();
        }
        s.tabs.push_back(std::move(st));
    }
    if (s.active_tab < 0 && !s.tabs.empty()) s.active_tab = 0;  // keep validate() satisfied
    return s;
}

void MainWindow::schedule_session_save() {
    if (app_data_dir_.empty() || restoring_) return;   // disabled / mid-restore
    SetTimer(hwnd_, kSessionSaveTimer, 1500, nullptr);  // coalesces bursts
}

void MainWindow::on_clean_exit() {
    KillTimer(hwnd_, kSessionSaveTimer);            // drain any pending debounce
    // If a restore is still in flight, do NOT touch session.json or the
    // marker: capture_session() now would persist a HALF-restored set, and
    // clearing the marker would suppress the next launch's prompt — together
    // they permanently lose the unrestored remainder of the crash session.
    // Leaving both intact means the next launch re-offers the FULL session.
    if (restoring_) return;
    // The same coupling, second case: a REFUSED save must not clear the marker
    // either. save_session fails closed — an Unknown v1 probe, or a
    // session.v1.bak copy it cannot make — and when it refuses, session.json
    // keeps its OLDER contents. Clearing the marker on top of that would tell
    // the next launch the exit was clean, so it would never offer restore and
    // the stale-but-readable file would go unused: every tab and page change
    // since the last SUCCESSFUL save silently gone. Leaving the marker set
    // instead offers restore from that stale file — the user gets their older
    // tabs back rather than nothing, which is the same trade the restoring_
    // comment above already makes.
    //
    // The cost, stated so a maintainer does not have to rediscover it: when
    // the refusal is the sticky kind (an occupied session.v1.bak), EVERY
    // subsequent exit leaves the marker set, so the user is offered restore on
    // every launch until the condition clears. That is noisy, and it is still
    // the right trade against silently losing their state.
    //
    // run_guard_ is null exactly when app_data_dir_ is empty (main.cpp
    // constructs it only under a resolved data dir), so the
    // persistence-disabled build path has no marker to strand.
    bool saved = false;
    if (!app_data_dir_.empty()) {
        saved = save_session_or_report(
            litepdf::app::session_file_under(app_data_dir_), capture_session());
    }
    if (saved && run_guard_) run_guard_->mark_clean_exit();  // idempotent
}

// ------------- Phase 12 Task 9: sequential restore orchestrator ------------

void MainWindow::maybe_offer_restore(bool offer) {
    // Test/automation hook: LITEPDF_NO_RESTORE (set to anything) suppresses the
    // restore prompt. A driver that force-kills the app — the CI smoke test and
    // ux-probe runs — leaves the abnormal-exit marker behind, so without this
    // every relaunch after a kill would get the "restore previous tabs?" modal
    // and never open the file passed on the command line.
    const bool suppress =
        GetEnvironmentVariableW(L"LITEPDF_NO_RESTORE", nullptr, 0) > 0;
    if (!offer || app_data_dir_.empty() || suppress) {
        open_deferred_initial_path();
        return;
    }
    auto saved = litepdf::core::load_session(
        litepdf::app::session_file_under(app_data_dir_));
    if (!saved || saved->tabs.empty()) { open_deferred_initial_path(); return; }

    // Pre-filter to existing files (skip deleted/moved/disconnected silently),
    // capped so a runaway session can't spawn an unbounded restore.
    restore_queue_.clear();
    restore_active_path_.clear();
    const int saved_active = saved->active_tab;
    for (int i = 0; i < static_cast<int>(saved->tabs.size()) &&
                    restore_queue_.size() < kMaxRestoreTabs; ++i) {
        std::error_code ec;
        if (std::filesystem::exists(saved->tabs[i].path, ec) && !ec) {
            if (i == saved_active) restore_active_path_ = saved->tabs[i].path;
            restore_queue_.push_back(saved->tabs[i]);
        }
    }
    if (restore_queue_.empty()) { open_deferred_initial_path(); return; }
    if (restore_active_path_.empty())
        restore_active_path_ = restore_queue_.front().path;

    // English to match every other runtime MessageBoxW in this app (the plan's
    // zh-TW literal would be the lone Chinese dialog in an English UI).
    wchar_t msg[160];
    StringCchPrintfW(msg, ARRAYSIZE(msg),
                     L"LitePDF closed unexpectedly last time.\n"
                     L"Restore the %zu previously open tab(s)?",
                     restore_queue_.size());
    if (MessageBoxW(hwnd_, msg, kWindowTitle,
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON1) != IDYES) {
        restore_queue_.clear();
        open_deferred_initial_path();
        return;
    }

    restoring_ = true;   // BEFORE SetWindowPlacement so its WM_SIZE can't arm a save

    // Window geometry, guarded against (a) an off-screen multi-monitor change
    // and (b) a minimized / garbage show state, which would run the whole
    // restore against a 0x0 client rect, which FitWidth/FitPage cannot fit.
    if (saved->window.w > 0 && saved->window.h > 0) {
        UINT show = static_cast<UINT>(saved->window.show);
        if (show != SW_SHOWMAXIMIZED) show = SW_SHOWNORMAL;  // whitelist
        WINDOWPLACEMENT wp{}; wp.length = sizeof(wp);
        wp.flags   = 0;
        wp.showCmd = show;
        wp.rcNormalPosition = { saved->window.x, saved->window.y,
                                saved->window.x + saved->window.w,
                                saved->window.y + saved->window.h };
        if (MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONULL) != nullptr)
            SetWindowPlacement(hwnd_, &wp);  // skip rect if entirely off all monitors
    }

    restore_index_ = 0;
    restore_open_next();
}

void MainWindow::restore_open_next() {
    if (restore_index_ >= restore_queue_.size()) { restore_finish(); return; }
    restore_pending_path_ = restore_queue_[restore_index_].path;  // correlation tag
    open_tab_async(restore_pending_path_);   // one at a time => saved order preserved
}

// Called from WM_USER_OPEN_OK AND the password-success path, AFTER add_tab has
// inserted (and activated) the new tab. `opened` is the path that completed.
void MainWindow::restore_on_tab_ready(const std::filesystem::path& opened) {
    // Correlation guard: consume a queue slot ONLY if this completion is the
    // open the orchestrator issued. A concurrent user/IPC open (drag-drop,
    // Ctrl+O, MRU, WM_COPYDATA from a 2nd instance) completing mid-restore
    // falls through to normal handling and must NOT shift the restore queue.
    if (!restoring_ || restore_index_ >= restore_queue_.size() ||
        opened != restore_pending_path_) {
        return;
    }

    const auto& st = restore_queue_[restore_index_];
    if (auto* v = active_view()) {   // the just-added tab is the active one
        // add_tab fired on_tab_switch synchronously, seeding the view's
        // viewport dims and kicking ONE render that the kick_render below
        // cancels before it can paint (cancel-on-new-request) — no page-0 flash.
        // Route through the canvas so the page-change observer fires: after a
        // session restore the model and the thumbnail highlight otherwise
        // disagree until the user's first navigation. This one IS a navigation,
        // so it installs Top -- a restored tab has no pan to preserve
        // (SessionTab carries path, page and zoom, not a scroll offset).
        //
        // #55, spec 3.4 Restore row: the strip navigates in its own coordinates
        // and installs no PageAnchor. This first navigation makes the saved page
        // the view's current page, so the kick's refit uses it
        // (DocumentView::set_viewport fits the current page); its scroll is
        // clamped against the pre-refit layout and is replaced after the kick.
        const bool strip = canvas_->layout() == litepdf::ui::LayoutKind::Strip;
        if (strip) {
            canvas_->strip_navigate(st.page);
        } else {
            canvas_->change_current_page(st.page);
            canvas_->set_pending_anchor(litepdf::ui::PageAnchor::top());
        }
        // The saved zoom (st.zoom_mode / st.zoom_scale) is not applied, by
        // decision: a restored tab opens at 100% like a newly opened file, and
        // make_document_view already set that. session.json still records the
        // zoom, so the schema is unchanged.
        kick_render(st.page, litepdf::ui::KickReason::Restore);
        // The exact anchor on the final layout: the Restore kick refit and
        // re-laid out the strip, and a navigation before it would have clamped
        // anchor(page) against the shorter pre-refit layout (a high Custom zoom
        // near the end of a document). Ends in a reschedule.
        if (strip) canvas_->strip_navigate(st.page);
    }
    restore_pending_path_.clear();
    ++restore_index_;
    restore_open_next();
}

// Called on EVERY non-success terminal of the in-flight restore open:
// OPEN_FAILED (missing/corrupt/worker ctor-throw/dropped OK post), password
// cancel, password exhaustion, and the post-auth construction catch. Advances
// the chain exactly once.
void MainWindow::restore_on_tab_failed() {
    if (!restoring_) return;
    restore_pending_path_.clear();
    ++restore_index_;        // skip the failed tab, keep the chain moving
    restore_open_next();
}

void MainWindow::restore_finish() {
    // Resolve the active tab by PATH (indices were filtered/reordered). If the
    // saved-active doc failed to open / was filtered out, fall back to tab 0.
    int active = -1;
    const int count = tabs_ ? tabs_->count() : 0;
    for (int i = 0; i < count; ++i) {
        auto* t = tabs_->tab_at(i);
        if (t && t->path == restore_active_path_) { active = i; break; }
    }
    if (active < 0 && count > 0) active = 0;
    if (active >= 0) tabs_->set_active(active);

    restoring_ = false;             // SINGLE terminal exit: re-enables live auto-save
    restore_queue_.clear();
    restore_pending_path_.clear();
    open_deferred_initial_path();   // now honor the CLI file, if any
    schedule_session_save();        // one save reflecting the restored state
}

void MainWindow::open_deferred_initial_path() {
    if (!deferred_initial_path_ || deferred_initial_path_->empty()) {
        deferred_initial_path_.reset();
        return;
    }
    // Replicate the eager-open block run() used to perform: canonicalize +
    // MRU push BEFORE opening (a Phase 5 fix; dropping it regresses MRU for
    // the most common open path — Explorer double-click / CLI).
    std::filesystem::path normalized =
        canonicalize_for_mru(*deferred_initial_path_);
    mru_.push(normalized.wstring());
    mru_.save();
    deferred_initial_path_.reset();
    open_tab_async(std::move(normalized));
}

LRESULT MainWindow::handle_message(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            tabs_ = std::make_unique<TabManager>(cs->hInstance, hwnd);
            tabs_->set_on_switch(
                [this](int n, int o) { on_tab_switch(n, o); });
            tabs_->set_on_close_request(
                [this](int i) { on_tab_close_request(i); });
            tabs_->set_visible(false);  // no tabs yet
            canvas_ = std::make_unique<PdfCanvas>(cs->hInstance, hwnd);
            canvas_->set_log_timings(log_timings_);
            outline_ = std::make_unique<OutlinePane>(cs->hInstance, hwnd);
            outline_->set_on_navigate(
                [this](int page) { on_outline_navigate(page); });
            // Phase 6 Task 10: floating find bar, initially hidden. Wire
            // callbacks before Ctrl+F can ever fire.
            find_bar_ = std::make_unique<FindBar>(cs->hInstance, hwnd);
            find_bar_->set_on_query_changed(
                [this](std::wstring q, bool mc, bool ww, bool rx) {
                    on_find_query_changed(q, mc, ww, rx);
                });
            find_bar_->set_on_next ([this] { on_find_next();  });
            find_bar_->set_on_prev ([this] { on_find_prev();  });
            find_bar_->set_on_close([this] { on_find_close(); });
            // No active tab yet, so canvas_->set_hits_source wiring is a
            // no-op. We set it once on first tab open via
            // update_canvas_hits_source() (called from on_tab_switch).

            // Phase 6 Tasks 11-14: cross-tab search orchestrator + bottom
            // results panel + drag splitter. Created at WM_CREATE for
            // cleaner lifetime than lazy allocation on first Ctrl+Shift+F.
            // ResultsPanel + Splitter are hidden via results_panel_->hide()
            // and the layout branch in on_layout() (panel_h == 0 suppresses
            // splitter positioning); they become visible on first
            // IDM_CROSS_TAB_FIND / IDM_TOGGLE_RESULTS.
            cross_tab_     = std::make_unique<litepdf::app::CrossTabSearch>();
            results_panel_ = std::make_unique<ResultsPanel>(
                cs->hInstance, hwnd, *cross_tab_);
            splitter_      = std::make_unique<Splitter>(cs->hInstance, hwnd);
            // Hide both until first Ctrl+Shift+F. ResultsPanel is created
            // with WS_CHILD only (no WS_VISIBLE) so hide() is the no-op
            // path; Splitter is created with WS_VISIBLE so we explicitly
            // hide it here.
            results_panel_->hide();
            if (splitter_->hwnd()) {
                ShowWindow(splitter_->hwnd(), SW_HIDE);
            }
            results_panel_->set_on_query_submit(
                [this](std::wstring q, bool mc, bool ww, bool rx) {
                    on_results_query(q, mc, ww, rx);
                });
            results_panel_->set_on_row_click(
                [this](std::size_t i) { on_results_row_click(i); });
            results_panel_->set_on_close(
                [this] { on_results_close(); });
            splitter_->set_on_drag([this](int new_h) {
                // Clamp the dragged height so the splitter can't swallow
                // the canvas entirely. #93: the bounds are the ones on_layout
                // applies on every layout (clamp_results_panel_height: at
                // least 100 DIP of canvas, a panel of at least 80 DIP), so a
                // drag can never store a height the next layout would move.
                // PR-B: `new_h` is computed by Splitter (Splitter.cpp) against
                // the PARENT'S RAW client rect -- GetClientRect(hwnd_, ...)
                // there is NOT reduced for the status bar's strip, so new_h
                // is "raw_client_h - mouse_y" in raw-client space. The
                // results panel, however, is laid out inside layout_h
                // (on_layout pins its bottom there, not at the raw client
                // height). Converting raw-space -> layout_h-space means
                // subtracting status_h; skip it and every drag ends up
                // offset upward by status_h px (the panel's top lands at
                // mouse_y - status_h instead of tracking the cursor at
                // mouse_y).
                // Splitter only keeps new_h inside the raw client
                // (Splitter.cpp); the bounds are all ours. It used to reserve
                // 200 raw px itself, which below ~150 % DPI was tighter than
                // the layout bound, so a grabbed splitter jumped down.
                const int status_h = status_bar_ ? status_bar_->height_px() : 0;
                results_panel_height_px_ =
                    clamp_results_panel_height(new_h - status_h);
                on_layout();
                // #109: the canvas just changed height. Re-derive the fit on
                // every move, the cadence WM_SIZE already accepts for drags.
                if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
            });

            // PR-B: bottom status bar. Created before the first on_layout so
            // height_px() is already measured when the layout reserves for it.
            status_bar_ = std::make_unique<StatusBar>(cs->hInstance, hwnd);

            // PR-B: go-to-page. navigate_click is the same entry point the
            // outline and thumbnail panes use -- it canonicalises to the
            // spread's left page, computes view_moves BEFORE the page changes,
            // installs a Top anchor only when the view actually moves, and
            // kicks the render. change_current_page takes ONE argument and
            // installs no anchor of its own; do not call it directly here.
            status_bar_->set_on_goto([this](int page_index) {
                navigate_click(page_index);
            });
            // A percentage typed into the zoom box: the Zoom In / Out path with
            // a value instead of a rung. set_zoom_pct clamps to [25%, 800%] and
            // switches to Custom; the kick refreshes the box with the result.
            status_bar_->set_on_zoom([this](float pct) {
                auto* view = active_view();
                if (!view || view->page_count() <= 0) return;
                view->set_zoom_pct(pct);
                kick_render(view->current_page(), litepdf::ui::KickReason::Zoom);
                schedule_session_save();  // Phase 12: zoom changed
            });
            // Enter and Esc both hand the keyboard back to the canvas, so the
            // next PgDn or wheel notch goes where the reader expects.
            status_bar_->set_on_focus_out([this] {
                if (canvas_ && canvas_->hwnd()) SetFocus(canvas_->hwnd());
            });
            // Wheel input can go to the FOCUSED window: with the caret in the
            // page box the canvas would never see a notch. Forward whichever
            // wheel message arrived and return the canvas's result (#56).
            status_bar_->set_on_wheel([this](UINT wheel_msg, WPARAM w, LPARAM l) -> LRESULT {
                if (canvas_ && canvas_->hwnd()) {
                    return SendMessageW(canvas_->hwnd(), wheel_msg, w, l);
                }
                return 0;
            });

            // Observer chains: CrossTabSearch's own aggregator runs on a
            // worker thread when any tab's SearchSession finishes a page
            // scan. Marshal to UI thread so ResultsPanel's
            // ListView_SetItemCountEx is called from the right thread.
            {
                HWND target = hwnd;
                cross_tab_->set_on_update([target] {
                    PostMessageW(target, WM_USER_CROSS_TAB_UPDATE, 0, 0);
                });
            }

            // Phase 7 Task 8: vertical splitter for the left dock
            // (outline + thumb pane). Singleton — one MainWindow owns
            // one VerticalSplitter, regardless of which left pane is
            // visible. Hidden until F4 / F5 toggles a left pane on.
            v_splitter_ = std::make_unique<VerticalSplitter>(cs->hInstance, hwnd);
            if (v_splitter_->hwnd()) {
                ShowWindow(v_splitter_->hwnd(), SW_HIDE);
            }
            v_splitter_->set_on_drag([this](int new_w) {
                // Clamp left dock width: never wider than (client - 100)
                // so the canvas always has at least ~100 px of room, and
                // never narrower than ~120 px (below which the thumb
                // tile placeholders no longer fit centered).
                RECT client; GetClientRect(hwnd_, &client);
                const UINT dpi = GetDpiForWindow(hwnd_);
                const int min_w = MulDiv(120, static_cast<int>(dpi), 96);
                const int max_w = std::max(min_w + 1,
                    static_cast<int>(client.right) - 100);
                left_pane_width_px_ = std::clamp(new_w, min_w, max_w);
                on_layout();
                // #109: the canvas just changed width, so FitWidth must be
                // re-derived -- on every move, like the results splitter.
                if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
            });

            // Seed left_pane_width_px_ to ~250 dip — matches the prior
            // hard-coded outline_w (no behavior change for users who
            // never resize). DPI-aware via MulDiv.
            {
                const UINT dpi = GetDpiForWindow(hwnd);
                left_pane_width_px_ = MulDiv(250, static_cast<int>(dpi), 96);
            }

            // Phase 7 Task 7 (deferred wiring, completed in T8): install
            // the canvas's page-change observer ONCE here. The callback
            // closes over `this` and looks up the active view's thumb
            // pane on every fire — works correctly across tab switches
            // without re-wiring. The observer is also fired by
            // PdfCanvas::set_view (T7), so a tab switch into a new
            // active view broadcasts the new view's current_page() into
            // its own pane immediately.
            canvas_->set_on_page_changed([this](int page) {
                if (auto* v = active_view()) {
                    if (auto* tp = v->thumb_pane()) {
                        // ThumbnailPane::set_current_page no-ops when
                        // the value matches what the model already has,
                        // so cross-tab search's documented double-fire
                        // (M2 from T7 review: tabs_->set_active fires,
                        // then change_current_page fires again) does
                        // not cause a flash.
                        tp->set_current_page(page);
                    }
                }
                // PR-B: the page indicator. This observer covers every page
                // transition after PR-A2 -- PgDn/PgUp/Home/End, outline and
                // thumbnail clicks, search navigation, wheel flips, dual-page
                // snaps, session restore, and tab switches (set_view fires it
                // for a non-null view). The one case it does NOT cover is the
                // null view, handled in on_tab_switch's empty branch.
                if (status_bar_) {
                    if (auto* v = active_view()) {
                        status_bar_->set_page(page, v->page_count());
                    }
                }
                schedule_session_save();  // Phase 12: persist new page (debounced)
            });

            // Ctrl+wheel zoom lives in the canvas; persist it like menu zoom so
            // a wheel-zoom-only change survives a crash/force-kill (debounced).
            canvas_->set_on_zoom_changed([this] { schedule_session_save(); });
            // #57: kick_render covers the commands that go through it. This
            // covers the two paths that do not: Ctrl+wheel and the canvas's
            // own page turns.
            canvas_->set_on_completion_arrived([this] { refresh_zoom_readout(); });

            DragAcceptFiles(hwnd, TRUE);
            return 0;
        }
        case WM_DROPFILES: {
            cancel_pending_copy();  // #258 spec 3.6: before its MessageBoxW
            auto hdrop = reinterpret_cast<HDROP>(w);
            UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
            // Query required buffer length (includes null terminator).
            // Handles paths longer than MAX_PATH (260) on Windows 10 1607+.
            UINT len = (count > 0) ? DragQueryFileW(hdrop, 0, nullptr, 0) : 0;
            std::wstring buf(len, L'\0');
            if (len > 0 && DragQueryFileW(hdrop, 0, buf.data(), len + 1)) {
                std::filesystem::path p(buf);
                // Accept .pdf, .epub, .cbz, .xps (Phase 2 supported formats)
                // and .oxps (OpenXPS, #246).
                auto ext = p.extension().wstring();
                std::transform(ext.begin(), ext.end(), ext.begin(),
                    [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
                if (ext == L".pdf" || ext == L".epub" ||
                    ext == L".cbz" || ext == L".xps" || ext == L".oxps") {
                    // Canonicalize before push so MRU doesn't accumulate
                    // spelling-variant duplicates of the same file.
                    std::filesystem::path normalized = canonicalize_for_mru(p);
                    mru_.push(normalized.wstring());
                    mru_.save();
                    open_tab_async(std::move(normalized));
                } else {
                    MessageBoxW(hwnd,
                        L"LitePDF only opens PDF/ePub/CBZ/XPS files.",
                        kWindowTitle, MB_ICONINFORMATION);
                }
            }
            DragFinish(hdrop);
            return 0;
        }
        case WM_SIZE: {
            on_layout();
            if (auto* view = active_view()) {
                // Recompute FitWidth (or whatever mode) scale for the new
                // viewport and resubmit. We resubmit on every WM_SIZE;
                // the brief stutter during drag-resize is acceptable.
                kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
            }
            // Phase 12: maximize/restore are discrete geometry changes that
            // skip WM_EXITSIZEMOVE (no drag). Persist them (debounced). The
            // schedule_session_save() restoring_ guard + the WM_TIMER re-check
            // suppress the SetWindowPlacement-induced WM_SIZE during restore.
            if (w == SIZE_MAXIMIZED || w == SIZE_RESTORED) schedule_session_save();
            // #54 D10: a size change in full screen re-fits to the monitor.
            // Posted, not called, so this WM_SIZE is not re-entered. Not on
            // SIZE_MINIMIZED: the parked rect never matches a monitor.
            if (full_screen_ && w != SIZE_MINIMIZED) {
                PostMessageW(hwnd, WM_USER_FULL_SCREEN_REFIT, 0, 0);
            }
            return 0;
        }
        case WM_MOVE:
            // #54 D10: a move between two monitors at the same scale sends no
            // WM_SIZE and no WM_DPICHANGED, so the guard listens here too.
            if (full_screen_) PostMessageW(hwnd, WM_USER_FULL_SCREEN_REFIT, 0, 0);
            return 0;
        case WM_DISPLAYCHANGE:
            // #54 D10: a resolution change leaves the borderless window at the
            // old monitor size. This also reaches a minimized window; the
            // refit itself skips iconic.
            if (full_screen_) PostMessageW(hwnd, WM_USER_FULL_SCREEN_REFIT, 0, 0);
            return 0;
        case WM_USER_FULL_SCREEN_REFIT:
            refit_full_screen();
            return 0;
        case WM_EXITSIZEMOVE:
            // Phase 12: a drag-move or drag-resize just settled. Persist the
            // new window placement (debounced).
            schedule_session_save();
            return 0;
        case WM_SETFOCUS:
            if (canvas_) SetFocus(canvas_->hwnd());
            return 0;
        case WM_DPICHANGED: {
            // LPARAM points to a suggested RECT in physical pixels for the new DPI.
            // #54 D10 / D10a: in full screen, and during exit's
            // SetWindowPlacement, the suggested rect is not applied. Full
            // screen re-fits to the monitor instead (posted, D10); the exit
            // keeps the restored placement rather than a DPI-scaled one (D10a).
            // The rest of this arm runs unchanged.
            if (full_screen_ || placing_) {
                if (full_screen_) PostMessageW(hwnd, WM_USER_FULL_SCREEN_REFIT, 0, 0);
            } else {
                auto* suggested = reinterpret_cast<const RECT*>(l);
                SetWindowPos(hwnd, nullptr,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            // The canvas (child) receives WM_DPICHANGED_BEFOREPARENT /
            // WM_DPICHANGED_AFTERPARENT; it discards its render target and
            // lets the next paint rebuild at the new DPI. Also re-seed the
            // active tab's zoom scale for the new DPI. Inactive tabs re-seed
            // their own zoom on switch, so a single active-tab kick suffices.
            // The kick itself is deferred past on_layout() below -- see there.
            // Phase 7 T8 #2 follow-up: forward new DPI to ALL tabs' thumb
            // panes, not just the active one. Multi-monitor drag between
            // mismatched-DPI displays must update inactive panes' cached
            // tile geometry + GDI brushes too, otherwise switching to an
            // inactive tab after the drag paints at the previous DPI's
            // pixel size until that pane next observes a layout event.
            if (tabs_) {
                for (int i = 0, n = tabs_->count(); i < n; ++i) {
                    auto* t = tabs_->tab_at(i);
                    if (t && t->view) {
                        if (auto* tp = t->view->thumb_pane()) {
                            tp->on_dpi_changed(HIWORD(w));
                        }
                    }
                }
            }
            // PR-B: the status bar's font and natural height are DPI-derived.
            if (status_bar_) status_bar_->update_dpi(HIWORD(w));
            // #87: so are the find bar's and the results panel's, hidden or
            // not. on_layout() below re-derives their sizes.
            if (find_bar_) find_bar_->update_dpi(HIWORD(w));
            if (results_panel_) {
                // The panel height is physical px at the panel's old DPI
                // (seeded or dragged). Scale it by the same ratio as the
                // window, so the panel keeps its share of the client area.
                const UINT old_dpi = results_panel_->dpi();
                if (results_panel_height_px_ > 0 && old_dpi != HIWORD(w)) {
                    results_panel_height_px_ = MulDiv(results_panel_height_px_,
                        HIWORD(w), static_cast<int>(old_dpi));
                }
                results_panel_->update_dpi(HIWORD(w));
            }
            // The user's left_pane_width_px_ is in physical px at the
            // OLD DPI. The on_layout clamp will keep it inside [120
            // dip, client - 100 px] at the NEW DPI; a too-narrow stored
            // value will snap up to the new min, a too-wide one will
            // snap down. Re-anchoring to 250 dip would lose the user's
            // drag — accept the clamp's slight imperfection instead.
            on_layout();
            // Kick the active view's render only now that on_layout() has
            // resized the canvas HWND to its final post-DPI bounds. The
            // status bar's height (set by update_dpi() just above) changes
            // the canvas height that on_layout() computes, and kick_render's
            // apply_viewport() reads the canvas's CURRENT client rect
            // synchronously (GetClientRect), which feeds a FitPage view's
            // fit_percentage(). Rendering before on_layout() would size the
            // bitmap against the pre-DPI-change canvas height, leaving a
            // stale render until the next navigation or resize.
            if (auto* view = active_view(); view && canvas_) {
                kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
            }
            return 0;
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(l);
            if (tabs_ && dis && dis->hwndItem == tabs_->hwnd()) {
                if (tabs_->handle_draw_item(dis)) return TRUE;
            }
            break;
        }
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            // The tab strip's accent bar follows the DWM colour, which is
            // black under High Contrast; this repaints it when DWM restores
            // or the user changes it (#83). The thumbnail panes' current-page
            // frame follows it the same way (#90).
            if (tabs_) tabs_->handle_accent_change();
            send_to_thumb_panes(msg, w, l);
            break;
        case WM_SYSCOLORCHANGE:
        case WM_SETTINGCHANGE: {
            // Both messages are broadcast to top-level windows only, so no
            // child HWND ever sees them directly, even the ones with their
            // own arm that re-detects the theme and repaints. Forward to each
            // of them (PR-B: the status bar; #51: the find bar, results panel
            // and both splitters; #83: WM_SYSCOLORCHANGE, which a switch
            // between two High Contrast themes sends and which a top-level
            // window must hand to its common controls) unconditionally rather
            // than gating on a section name such as "ImmersiveColorSet": a
            // High Contrast toggle does not necessarily carry it, and every
            // forwarded arm already no-ops when its state did not change
            // (outside High Contrast; under it each arm repaints, see
            // detail::theme_needs_rebuild). A
            // hidden control is forwarded too, so it is current when it next
            // shows. The tab strip has no arm of its own; handle_theme_change
            // is its equivalent, ungated for the same reason (#83).
            const HWND themed_children[] = {
                status_bar_    ? status_bar_->hwnd()    : nullptr,
                find_bar_      ? find_bar_->hwnd()      : nullptr,
                results_panel_ ? results_panel_->hwnd() : nullptr,
                splitter_      ? splitter_->hwnd()      : nullptr,
                v_splitter_    ? v_splitter_->hwnd()    : nullptr,
            };
            for (HWND child : themed_children) {
                if (child) SendMessageW(child, msg, w, l);
            }
            // One thumbnail pane per tab, so they are not in the fixed list
            // above (#90).
            send_to_thumb_panes(msg, w, l);
            if (tabs_) {
                if (msg == WM_SYSCOLORCHANGE && tabs_->hwnd()) {
                    SendMessageW(tabs_->hwnd(), msg, w, l);
                }
                tabs_->handle_theme_change();
            }
            break;
        }
        case WM_NOTIFY: {
            auto* hdr = reinterpret_cast<NMHDR*>(l);
            if (tabs_ && tabs_->handle_notify(hdr)) return 0;
            if (outline_ && hdr && hdr->hwndFrom == outline_->hwnd() &&
                hdr->code == TVN_SELCHANGEDW) {
                auto* nm = reinterpret_cast<NMTREEVIEWW*>(l);
                LPARAM lp = nm->itemNew.lParam;
                if (lp != -1) {
                    on_outline_navigate(static_cast<int>(lp));
                }
                return 0;
            }
            break;  // fall through to DefWindowProc for other notifications
        }
        case WM_INITMENUPOPUP: {
            // Skip window/system menu popups.
            if (HIWORD(l) != 0) return 0;
            auto popup = reinterpret_cast<HMENU>(w);
            // Popups are identified by a command they own, never by position:
            // inserting the Edit menu (#52) moved View from index 1 to 2, and a
            // positional test would have run the View arm against Edit, leaving
            // the View checkmarks silently stale.

            // (Phase 8 T3/T4) View popup: reflect Invert Colors, Two-Page
            // Spread and Status Bar (#59) state on each show. The first two
            // flags are per-tab (D9), so their checkmarks are read off
            // active_view(); when no tab is open, both default to unchecked.
            // Status Bar is window-level and is checked whenever the bar is
            // visible, tab or no tab.
            if (popup_owns(popup, IDM_VIEW_INVERT)) {
                auto* v = active_view();
                const bool invert_on = v && v->invert_colors();
                const bool dual_on   = v && v->dual_page();
                CheckMenuItem(popup, IDM_VIEW_INVERT,
                              MF_BYCOMMAND
                              | (invert_on ? MF_CHECKED : MF_UNCHECKED));
                CheckMenuItem(popup, IDM_VIEW_DUAL_PAGE,
                              MF_BYCOMMAND
                              | (dual_on ? MF_CHECKED : MF_UNCHECKED));
                // #59: window-level, so not read off active_view(). It must
                // sit inside this block: the block returns, so an arm after it
                // would never run.
                const bool bar_on = status_bar_ && status_bar_->visible();
                CheckMenuItem(popup, IDM_VIEW_STATUS_BAR,
                              MF_BYCOMMAND
                              | (bar_on ? MF_CHECKED : MF_UNCHECKED));
                // #48: the same expression as on_goto_page()'s guard.
                // TranslateAcceleratorW sends WM_INITMENUPOPUP before acting
                // on Ctrl+G, and a GRAYED item swallows the key with no
                // WM_COMMAND -- the intended outcome with no page to go to.
                const bool can_goto = status_bar_ && status_bar_->page_box_enabled();
                EnableMenuItem(popup, IDM_VIEW_GOTO_PAGE,
                               MF_BYCOMMAND
                               | (can_goto ? MF_ENABLED : MF_GRAYED));
                // #55: Continuous Scroll is greyed when the tab cannot show the
                // strip, and checked from the preference of the view
                // it is in, two-page or single (#167). The same
                // continuous_item_state() the command handler reads.
                const auto cont = continuous_item_state();
                EnableMenuItem(popup, IDM_VIEW_CONTINUOUS,
                               MF_BYCOMMAND
                               | (cont.enabled ? MF_ENABLED : MF_GRAYED));
                CheckMenuItem(popup, IDM_VIEW_CONTINUOUS,
                              MF_BYCOMMAND
                              | (cont.checked ? MF_CHECKED : MF_UNCHECKED));
                // #276: a pair of pages is what has a direction, so the item is
                // greyed outside two-page view, the handler's own test. The check
                // mark is the tab's, greyed or not.
                EnableMenuItem(popup, IDM_VIEW_RIGHT_TO_LEFT,
                               MF_BYCOMMAND
                               | (dual_on ? MF_ENABLED : MF_GRAYED));
                CheckMenuItem(popup, IDM_VIEW_RIGHT_TO_LEFT,
                              MF_BYCOMMAND
                              | (v && v->right_to_left() ? MF_CHECKED : MF_UNCHECKED));
                // #53: the rotate commands need a document, the same test as
                // the handler's early return; a grayed item also swallows its
                // accelerator.
                const UINT rotate_state =
                    MF_BYCOMMAND | (v ? MF_ENABLED : MF_GRAYED);
                EnableMenuItem(popup, IDM_VIEW_ROTATE_CW,  rotate_state);
                EnableMenuItem(popup, IDM_VIEW_ROTATE_CCW, rotate_state);
                // #254: the active tab's fit mode is checked; Custom, no tab or a
                // failed tab checks neither. Never grayed (see the command arm).
                using ZoomMode = litepdf::core::DocumentView::ZoomMode;
                CheckMenuItem(popup, IDM_ZOOM_FIT_WIDTH,
                              MF_BYCOMMAND
                              | (v && v->zoom_mode() == ZoomMode::FitWidth
                                     ? MF_CHECKED : MF_UNCHECKED));
                CheckMenuItem(popup, IDM_ZOOM_FIT_PAGE,
                              MF_BYCOMMAND
                              | (v && v->zoom_mode() == ZoomMode::FitPage
                                     ? MF_CHECKED : MF_UNCHECKED));
                return 0;
            }
            // #52 Edit popup. TranslateAcceleratorW sends WM_INITMENUPOPUP
            // before acting on Ctrl+C / Ctrl+A, and an accelerator whose item is
            // GRAYED is disabled: the keystroke is consumed and no WM_COMMAND is
            // sent. So this enable state must match the WM_COMMAND dispatch
            // exactly -- an edit control holding the keyboard always gets both
            // items, or "no document selection" would kill Ctrl+C in the find
            // box.
            if (popup_owns(popup, IDM_EDIT_COPY)) {
                auto* v = active_view();
                const bool edit_has_focus = focused_edit_control() != nullptr;
                const bool has_doc        = v && v->document().is_open();
                // A live drag selection too: Copy copies it (#69). Only a stale
                // one can be live here -- no WM_INITMENUPOPUP arrives while a
                // capture is held. (Nor does Ctrl+C: while a capture is held,
                // TranslateAcceleratorW sends no WM_COMMAND at all.)
                const bool has_selection  = has_doc && (v->selection().has_value()
                                            || (canvas_ && canvas_->has_live_selection()));
                const bool can_select_all = has_doc && canvas_ && canvas_->can_select_all();
                EnableMenuItem(popup, IDM_EDIT_COPY,
                               MF_BYCOMMAND
                               | ((edit_has_focus || has_selection) ? MF_ENABLED : MF_GRAYED));
                EnableMenuItem(popup, IDM_EDIT_SELECT_ALL,
                               MF_BYCOMMAND
                               | ((edit_has_focus || can_select_all) ? MF_ENABLED : MF_GRAYED));
                return 0;
            }
            // Only rebuild MRU when the File popup is about to show.
            if (!popup_owns(popup, IDM_FILE_OPEN)) return 0;
            // Phase 8.5: gray Print menu when no document is open.
            // Spec §1 Non-goals: "Print menu disabled until Document is_ready()".
            {
                auto* v = active_view();
                const bool has_doc = v && v->document().is_open();
                EnableMenuItem(popup, IDM_FILE_PRINT,
                               MF_BYCOMMAND
                               | (has_doc ? MF_ENABLED : MF_GRAYED));
            }
            // Remove any existing MRU items + the dynamic SEP (safe when absent).
            DeleteMenu(popup, IDM_MRU_SEPARATOR, MF_BYCOMMAND);
            for (int id = IDM_MRU_1; id <= IDM_MRU_10; ++id) {
                DeleteMenu(popup, id, MF_BYCOMMAND);
            }
            // Bracket: only insert SEP + MRU entries when MRU has content.
            // Empty-MRU layout stays as Open / static SEP / Exit (single
            // separator). With entries: Open / SEP / MRU1..N / SEP / Exit.
            // Insert SEP first (before Exit), then MRU items in order before
            // SEP -- InsertMenuW pushes prior insertions further from anchor,
            // preserving &1, &2, ... order.
            const auto& entries = mru_.entries();
            if (!entries.empty()) {
                InsertMenuW(popup, IDM_FILE_EXIT,
                            MF_BYCOMMAND | MF_SEPARATOR,
                            IDM_MRU_SEPARATOR, nullptr);
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    InsertMenuW(popup, IDM_MRU_SEPARATOR,
                                MF_BYCOMMAND | MF_STRING,
                                IDM_MRU_1 + static_cast<UINT>(i),
                                format_mru_label(i, entries[i]).c_str());
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            // #258 spec 3.5: the chokepoint while a copy waits (and while it
            // closes: EmptyClipboard and EnableWindow send messages). A
            // disabled window keeps a focused child's keyboard focus, and the
            // canvas's Ctrl+Tab / Ctrl+W fallback posts WM_COMMAND straight
            // here, so disabling the window alone refuses nothing. Control
            // notifications are refused too, harmless with focus removed. The
            // progress window's Cancel goes to its own procedure (D15).
            if (!pending_copy_.allows_command()) return 0;
            const int id = LOWORD(w);
            // MRU range: click reopens the file, or warns + removes if gone.
            // Plan: MRU click does NOT re-rank (no mru_.push here); only real
            // Open/Drop sites push. Per D4 literal text.
            if (id >= IDM_MRU_1 && id <= IDM_MRU_10) {
                std::size_t index = static_cast<std::size_t>(id - IDM_MRU_1);
                const auto& e = mru_.entries();
                if (index < e.size()) {
                    std::filesystem::path p(e[index]);
                    // Non-throwing exists(): MRU paths go stale on removable
                    // drives or disconnected SMB shares, and the throwing
                    // overload would propagate out of handle_message and
                    // crash the UI thread. Any error (permission denied,
                    // network unreachable, ENOENT) collapses to "gone".
                    std::error_code ec;
                    if (std::filesystem::exists(p, ec)) {
                        open_tab_async(std::move(p));
                    } else {
                        MessageBoxW(hwnd,
                            (L"File not found:\n" + e[index]).c_str(),
                            kWindowTitle, MB_OK | MB_ICONWARNING);
                        mru_.remove(index);
                        mru_.save();
                    }
                }
                return 0;
            }
            // Ctrl+1..9 jumps to tab N. core::goto_tab_index returns -1
            // for the silent-no-op case (e.g., Ctrl+5 with 3 tabs).
            if (id >= IDM_TAB_GOTO_1 && id <= IDM_TAB_GOTO_9) {
                if (tabs_) {
                    const int one_indexed = id - IDM_TAB_GOTO_1 + 1;
                    const int target = litepdf::core::goto_tab_index(
                        one_indexed, tabs_->count());
                    if (target >= 0) tabs_->set_active(target);
                }
                return 0;
            }
            switch (id) {
                case IDM_VIEW_OUTLINE:
                    toggle_outline();
                    return 0;
                case IDM_VIEW_THUMBS:
                    toggle_thumbs();
                    return 0;
                case IDM_VIEW_STATUS_BAR:
                    on_toggle_status_bar();
                    return 0;
                case IDM_VIEW_FULL_SCREEN:
                    // #54. No checkmark and never grayed (D9): the menu is
                    // detached in full screen, and a grayed item would eat F11.
                    toggle_full_screen();
                    return 0;
                case IDM_VIEW_GOTO_PAGE:
                    on_goto_page();
                    return 0;
                case IDM_VIEW_INVERT: {
                    // Phase 8 D7/D9: per-tab Invert Colors toggle. Flips
                    // the engine flag (which drains in-flight renders at
                    // the old polarity), flips the canvas chrome
                    // palette, and kicks a fresh render of the active
                    // page so the new polarity lands immediately.
                    auto* v = active_view();
                    if (!v) return 0;
                    v->set_invert_colors(!v->invert_colors());
                    if (canvas_) canvas_->set_invert_chrome(v->invert_colors());
                    kick_render(v->current_page(), litepdf::ui::KickReason::Restyle);
                    return 0;
                }
                case IDM_VIEW_DUAL_PAGE: {
                    // Phase 8 D10: per-tab Two-Page Spread toggle. The canvas
                    // drops both bitmaps in set_dual_page.
                    auto* v = active_view();
                    if (!v || !canvas_) return 0;
                    v->set_dual_page(!v->dual_page());
                    // #55, #167: through the layout owner. Each of the two views
                    // has its own continuous preference, so this can enter or
                    // leave the strip, or change its column count (spec 4.1).
                    apply_effective_layout(tabs_ ? tabs_->active_tab() : nullptr, true);
                    // The paged spread snaps to the pair's left page, so the next
                    // paint lands cleanly; a strip keeps the page it is on.
                    kick_render(litepdf::ui::two_page_kick_page(*canvas_, *v),
                                litepdf::ui::KickReason::Spread);
                    return 0;
                }
                case IDM_VIEW_RIGHT_TO_LEFT: {
                    // #276: refuses exactly when the item is greyed (the #48 rule).
                    // The canvas repaints; there is nothing to render again.
                    auto* v = active_view();
                    if (!v || !v->dual_page() || !canvas_) return 0;
                    canvas_->set_right_to_left(!v->right_to_left());
                    return 0;
                }
                case IDM_VIEW_ROTATE_CW:
                case IDM_VIEW_ROTATE_CCW: {
                    // #53, spec 3.6: the canvas turns the view and lands the
                    // turned page first; a kick before it would lay out the old
                    // sizes. In a paged spread the kick takes the pair's left
                    // page; a strip kick does not read it.
                    auto* v = active_view();
                    if (!v || !canvas_) return 0;
                    canvas_->rotate(id == IDM_VIEW_ROTATE_CW);
                    int p = v->current_page();
                    if (v->dual_page()) {
                        p = litepdf::ui::dual_page_compute_left(
                                p, v->page_count());
                    }
                    kick_render(p, litepdf::ui::KickReason::Rotate);
                    return 0;
                }
                case IDM_VIEW_CONTINUOUS: {
                    // #55, spec 7.3: refuses exactly when the item is greyed, so a
                    // posted command cannot toggle it either (the #48 rule).
                    if (!continuous_item_state().enabled) return 0;
                    auto* v = active_view();
                    if (!v) return 0;
                    // #167 spec 4.1: flips the preference the check mark reads. The
                    // two-page flag is not touched.
                    if (v->dual_page()) {
                        view_prefs_.set_two_page_continuous(!view_prefs_.two_page_continuous());
                    } else {
                        view_prefs_.set_continuous_scroll(!view_prefs_.continuous_scroll());
                    }
                    // A failed write keeps the in-memory value for this session
                    // (spec 7.2); the next start reads whatever the registry holds.
                    view_prefs_.save();
                    apply_effective_layout(tabs_ ? tabs_->active_tab() : nullptr, true);
                    // Spread: a within-tab layout switch apply_effective_layout has
                    // applied (refit, readout, relayout; no tab-position restore).
                    kick_render(v->current_page(), litepdf::ui::KickReason::Spread);
                    return 0;
                }
                case IDM_TAB_CLOSE:
                    if (tabs_ && tabs_->count() > 0) {
                        on_tab_close_request(tabs_->active_index());
                    }
                    return 0;
                case IDM_TAB_NEXT:
                    if (tabs_) {
                        const int n = litepdf::core::next_tab_index(
                            tabs_->active_index(), tabs_->count());
                        if (n >= 0) tabs_->set_active(n);
                    }
                    return 0;
                case IDM_TAB_PREV:
                    if (tabs_) {
                        const int n = litepdf::core::prev_tab_index(
                            tabs_->active_index(), tabs_->count());
                        if (n >= 0) tabs_->set_active(n);
                    }
                    return 0;
                case IDM_FILE_PRINT: {
                    auto* view = active_view();
                    // print_running_: a nested print would share the job's
                    // single abort flag; nothing reaches here mid-print today.
                    // #258 D15: refused while a copy waits (both own the
                    // window's modality); the WM_COMMAND guard already does,
                    // this keeps the rule at its site.
                    if (pending_copy_.active()) return 0;
                    if (!print_running_ && view && view->document().is_open()) {
                        // #237: keeps every tab, so the Document PrintJob
                        // holds outlives the job (see on_tab_close_request).
                        print_running_ = true;
                        struct PrintRunningReset {
                            bool& flag;
                            ~PrintRunningReset() { flag = false; }
                        } print_running_reset{print_running_};
                        // false is a cancel or an error PrintJob has already
                        // reported in its own MessageBox; nothing left to do.
                        (void)litepdf::printing::PrintJob::run(
                            hwnd, view->document(),
                            static_cast<std::size_t>(view->current_page()));
                    }
                    return 0;
                }
                case IDM_FILE_OPEN: {
                    wchar_t buf[MAX_PATH] = {0};
                    OPENFILENAMEW ofn = {0};
                    ofn.lStructSize = sizeof(ofn);
                    ofn.hwndOwner   = hwnd;
                    ofn.lpstrFile   = buf;
                    ofn.nMaxFile    = MAX_PATH;
                    ofn.lpstrFilter =
                        L"PDF files (*.pdf)\0*.pdf\0All files\0*.*\0";
                    ofn.nFilterIndex = 1;
                    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY |
                                OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
                    if (GetOpenFileNameW(&ofn)) {
                        // Canonicalize before push so MRU doesn't accumulate
                        // spelling-variant duplicates of the same file.
                        std::filesystem::path normalized =
                            canonicalize_for_mru(std::filesystem::path(buf));
                        mru_.push(normalized.wstring());
                        mru_.save();
                        open_tab_async(std::move(normalized));
                    }
                    return 0;
                }
                case IDM_FILE_EXIT:
                    DestroyWindow(hwnd);
                    return 0;
                case IDM_HELP_ABOUT: {
                    // #60: version and build come from the build identity, so
                    // there is no version literal to keep in sync.
                    // Named `identity`, not `id`: this case is nested inside
                    // WM_COMMAND's outer `const int id` (the menu command id)
                    // and shadowing it triggered C4456.
                    const auto& identity = litepdf::core::build_identity();
                    std::wstring text = L"LitePDF ";
                    text += litepdf::core::ascii_to_wide(identity.display_version);
                    text += L"\n";
                    if (!identity.build_id.empty()) {
                        text += L"Build: ";
                        text += litepdf::core::ascii_to_wide(identity.build_id);
                        text += L"\n";
                    }
                    text += L"\nA lightweight PDF / ePub / CBZ / XPS viewer for Windows.\n\n"
                            L"License: AGPL-3.0\n"
                            // Source of truth: third_party/mupdf FZ_VERSION; update on bumps.
                            L"Engine: MuPDF 1.28.7\n";
                    // #229: the notice that litepdf's MuPDF is modified, from
                    // the patch itself (third_party/mupdf-patches/).
                    text += litepdf::core::ascii_to_wide(litepdf::core::mupdf_patch_notice());
                    text += L"\nRendering: Direct2D\n\n"
                            L"Releases: https://github.com/jeffchen1981-fu/litepdf/releases";
                    MessageBoxW(hwnd, text.c_str(), kWindowTitle, MB_ICONINFORMATION);
                    return 0;
                }
                case IDM_ZOOM_IN:
                    if (auto* view = active_view();
                        view && view->zoom_in()) {
                        kick_render(view->current_page(), litepdf::ui::KickReason::Zoom);
                        schedule_session_save();  // Phase 12: zoom changed
                    }
                    return 0;
                case IDM_ZOOM_OUT:
                    if (auto* view = active_view();
                        view && view->zoom_out()) {
                        kick_render(view->current_page(), litepdf::ui::KickReason::Zoom);
                        schedule_session_save();  // Phase 12: zoom changed
                    }
                    return 0;
                // #254: View > Fit Width (Ctrl+0) and Fit Page
                // (Ctrl+\). Neither is ever grayed: a grayed item swallows its
                // accelerator, and the helper's null guard is the no-document case.
                case IDM_ZOOM_FIT_WIDTH:
                    apply_fit_mode(litepdf::core::DocumentView::ZoomMode::FitWidth);
                    return 0;
                case IDM_ZOOM_FIT_PAGE:
                    apply_fit_mode(litepdf::core::DocumentView::ZoomMode::FitPage);
                    return 0;
                // #52: Ctrl+C / Ctrl+A and the Edit menu. An edit control that
                // holds the keyboard gets the key back as the message it would
                // have handled. Anywhere else -- the canvas, the outline, the
                // thumbnail and results lists -- acts on the document's
                // selection, so Ctrl+C still works after clicking an outline
                // entry, which does not return focus to the canvas.
                case IDM_EDIT_COPY:
                    if (HWND edit = focused_edit_control()) {
                        SendMessageW(edit, WM_COPY, 0, 0);
                        return 0;
                    }
                    on_canvas_copy();  // #258 D13: copy now, wait, or refuse
                    return 0;
                case IDM_EDIT_SELECT_ALL:
                    if (HWND edit = focused_edit_control()) {
                        SendMessageW(edit, EM_SETSEL, 0, -1);
                        return 0;
                    }
                    if (canvas_) canvas_->select_all();
                    return 0;
                // Phase 6 Task 10: find bar keyboard entrypoints.
                case IDM_FIND:
                    on_find_open();
                    return 0;
                case IDM_FIND_NEXT:
                    on_find_next();
                    return 0;
                case IDM_FIND_PREV:
                    on_find_prev();
                    return 0;
                case IDM_FIND_CLOSE:
                    // ESC belongs to whichever control holds the keyboard, so
                    // the page box is asked first. That reorder is safe rather
                    // than merely convenient: page_box_has_focus() can only be
                    // true in a state that did not exist before PR-B, so the
                    // find bar's claim on ESC is untouched for every situation
                    // that shipped. Checking the find bar first would have let
                    // ESC discard a whole search session -- on_find_close()
                    // calls search().clear() -- when the reader only meant to
                    // cancel a page entry.
                    //
                    // Moving the focus is the whole action here: the box
                    // discards uncommitted text on WM_KILLFOCUS, its single
                    // revert point.
                    // The zoom box is the same kind of box and gets the same.
                    if (status_bar_ && (status_bar_->page_box_has_focus() ||
                                        status_bar_->zoom_box_has_focus())) {
                        if (canvas_ && canvas_->hwnd()) SetFocus(canvas_->hwnd());
                        return 0;
                    }
                    // #47: the results panel next, for the same reason the page
                    // box goes first -- the focused control owns ESC. Before
                    // this, ESC in the results panel fell through to the find
                    // bar branch below and closed the find bar instead, leaving
                    // the panel open. on_results_close() is exactly what the
                    // panel's own close button does. Gated on focus (which
                    // has_focus() only reports for a VISIBLE panel), not on
                    // visibility alone: with the canvas focused, ESC keeps
                    // closing only the find bar, as it always has.
                    if (results_panel_ && results_panel_->has_focus()) {
                        on_results_close();
                        return 0;
                    }
                    // Scope ESC: claim it for the find bar when that is the
                    // active UI.
                    //
                    // NOTE: the comment that used to sit here said the
                    // non-find-bar path would "fall through to DefWindowProc
                    // so other consumers can see ESC as well". It never did --
                    // the arm returns 0 on every branch, and ESC is a bare
                    // accelerator, so no child window has ever received it.
                    if (find_bar_ && find_bar_->visible()) {
                        on_find_close();
                        return 0;
                    }
                    // #54 D8: full screen is the LAST claim on ESC, on purpose.
                    // The page box, the results panel and the find bar each own
                    // ESC while they are the active UI, so ESC closes them first,
                    // as it always has; only a bare ESC leaves full screen.
                    if (full_screen_) {
                        exit_full_screen();
                        return 0;
                    }
                    return 0;
                case IDM_CROSS_TAB_FIND:
                    on_cross_tab_find();
                    return 0;
                case IDM_TOGGLE_RESULTS:
                    on_toggle_results();
                    return 0;
            }
            return 0;
        }
        case WM_USER_OPEN_OK: {
            auto* raw = reinterpret_cast<litepdf::core::Tab*>(w);
            std::unique_ptr<litepdf::core::Tab> t(raw);
            cancel_pending_copy();  // #258 spec 3.6: before any nested loop
            ColdStartTimer::mark(2);  // Document fully loaded.

            // Phase 12: capture the path BEFORE the std::move into add_tab
            // (the unique_ptr is null afterward) so a restore completion can be
            // correlated against the in-flight open.
            std::filesystem::path opened = t ? t->path : std::filesystem::path{};

            // Phase 6 Task 10: install SearchSession observer BEFORE
            // handing ownership to tabs_. Observer fires on a worker
            // thread; we marshal to UI thread via PostMessage. Capture
            // hwnd_ by value — the lambda outlives `this` only if the
            // worker callback fires after MainWindow destruction, in
            // which case PostMessage to a dead hwnd is a silent no-op.
            if (t && t->view) {
                t->view->search().set_on_update(make_search_update_poster());
                // #258 D9: the extractor's "spans landed" poster, its own gate.
                t->view->set_on_extraction_update(litepdf::ui::make_coalesced_poster(
                    hwnd_, WM_USER_EXTRACTION_UPDATE, extraction_gate_));
            }

            const int new_index = tabs_->add_tab(std::move(t));
            // add_tab() fires on_switch synchronously with new_index -- that
            // callback is where canvas/outline/layout/kick_render happens
            // (and, via on_tab_switch, update_canvas_hits_source()).
            (void)new_index;
            // Phase 12: if this completes an in-flight restore open, apply the
            // saved page/zoom and advance the chain. The correlation guard
            // inside makes a concurrent user/IPC open a no-op here.
            if (restoring_) restore_on_tab_ready(opened);
            schedule_session_save();  // Phase 12: a new tab joined the set
            return 0;
        }
        case WM_USER_OPEN_FAILED: {
            using OE = litepdf::core::Document::OpenError;
            // Adopt ownership of the path string the worker allocated (null /
            // lParam 0 for the ctor-throw and dropped-OK-post cases). unique_ptr
            // frees it on every exit below.
            std::unique_ptr<std::wstring> failed_path(
                reinterpret_cast<std::wstring*>(l));
            cancel_pending_copy();  // #258 spec 3.6: before its MessageBoxW
            // Phase 12: while restoring, every terminal of the in-flight open
            // must advance the chain exactly once, and the modal is suppressed
            // so a failed restore tab can't storm dialogs. A null path (worker
            // ctor-throw / dropped OK post) is attributed to the in-flight slot;
            // otherwise correlate by path so a concurrent user/IPC open that
            // fails mid-restore still shows its own error.
            if (restoring_ &&
                (!failed_path ||
                 std::filesystem::path(*failed_path) == restore_pending_path_)) {
                restore_on_tab_failed();
                return 0;
            }
            const wchar_t* emsg = L"Failed to open the document.";
            std::wstring built_msg;  // owns emsg's text when it is built, not literal
            switch (static_cast<OE>(w)) {
                case OE::FileNotFound:
                    emsg = L"File not found or inaccessible."; break;
                case OE::UnsupportedFormat:
                    emsg = L"Unsupported file format."; break;
                case OE::NeedsPassword:
                    // Phase 8 Task 1: NeedsPassword is now handled inline
                    // via WM_USER_PASSWORD_PROMPT; reaching this branch
                    // would mean the worker mis-routed. Fall through to
                    // the generic message rather than misleading the user.
                    emsg = L"Failed to open the document.";
                    break;
                case OE::BadPassword:
                    emsg = L"Incorrect password."; break;
                case OE::Corrupted:
                    emsg = L"Document is corrupted."; break;
                case OE::OutOfMemory:
                    emsg = L"Out of memory while opening the document."; break;
                case OE::UnconvertiblePath:
                    // #184: the bad character may be in a folder, not the
                    // file name; the helper names whichever it is.
                    built_msg = litepdf::ui::detail::unconvertible_path_message(
                        failed_path ? std::filesystem::path(*failed_path)
                                    : std::filesystem::path{});
                    emsg = built_msg.c_str();
                    break;
                case OE::Other:
                default:
                    break;
            }
            std::wstring full_msg = emsg;
            if (failed_path && !failed_path->empty()) {
                full_msg += L"\n\n";
                full_msg += *failed_path;
            }
            // Note: MessageBoxW runs a nested message loop. If another
            // worker posts WM_USER_OPEN_OK during the dialog, its
            // add_tab() + on_tab_switch() will run before this case
            // returns. Surfaces as "dialog dismissed -> active tab
            // changed". Non-fatal; revisit in Phase 5 Task 8 (or
            // Phase 12 crash-protection hardening) if the UX becomes
            // confusing.
            MessageBoxW(hwnd, full_msg.c_str(), kWindowTitle, MB_ICONWARNING);
            return 0;
        }
        case WM_USER_PASSWORD_PROMPT: {
            // Phase 8 Task 1: encrypted-PDF handshake. We adopt the
            // Document the worker handed us, run up to 3 prompt+auth
            // attempts inline on the UI thread (D2 addendum), and either
            // construct a Tab on success or drop the bundle on cancel /
            // exhaustion. MRU is NOT pruned on failure (design §6.1).
            std::unique_ptr<PendingPasswordOpen> bundle(
                reinterpret_cast<PendingPasswordOpen*>(w));
            cancel_pending_copy();  // #258 spec 3.6: before the prompt's modal loop
            if (!bundle) return 0;
            const std::wstring basename = bundle->path.filename().wstring();
            // Phase 12: capture the path for restore correlation (only doc is
            // moved out of the bundle below; path stays valid, but copy it so
            // the restore hooks read a stable value).
            const std::filesystem::path opened = bundle->path;
            // Is THIS open the one the restore orchestrator issued? Restore is
            // sequential (only one restore open in flight) and restore_pending_
            // path_ can't change during this handler, so this is stable here.
            // It MUST gate every terminal below: PasswordDialog::prompt runs a
            // modal nested message loop, so a concurrent user/IPC open of a
            // DIFFERENT encrypted file can be dispatched reentrantly while a
            // restore tab sits on its password modal. Cancelling/exhausting
            // that concurrent open must NOT advance/corrupt the restore queue.
            const bool is_restore_tab = restoring_ && opened == restore_pending_path_;

            // #126: the render workers open their own documents and must be
            // authenticated with the same password, so keep the accepted one
            // until the DocumentView is built. Wiped on every exit from this
            // case (Phase 8 D3).
            struct WipeOnExit {
                std::string& s;
                ~WipeOnExit() { SecureZeroMemory(s.data(), s.size()); }
            };
            std::string accepted_pw;
            const WipeOnExit wipe_accepted{accepted_pw};

            auto result = litepdf::ui::try_authenticate_with_retry(
                [parent = hwnd_, &basename](const std::wstring& status) {
                    return litepdf::ui::PasswordDialog::prompt(
                        parent, basename, status);
                },
                [&bundle, &accepted_pw](const std::string& pw) {
                    const bool ok = bundle->doc.authenticate(pw);
                    if (ok) accepted_pw = pw;
                    return ok;
                },
                [](int failed_count) {
                    // R10: "remaining" reads less anxious than "of 3" and
                    // matches Acrobat / Foxit phrasing.
                    const int remaining = 3 - failed_count;
                    if (remaining == 1) {
                        return std::wstring{
                            L"Incorrect password. (1 attempt remaining.)"};
                    }
                    return L"Incorrect password. ("
                         + std::to_wstring(remaining)
                         + L" attempts remaining.)";
                });

            if (!result.accepted) {
                // R11: only notify the user on attempt-exhaustion; Cancel
                // is a silent close (the user already chose to dismiss).
                // Phase 12: suppress the exhaustion box only for the in-flight
                // restore tab (so restore doesn't storm dialogs); a concurrent
                // user open that exhausts mid-restore still gets its feedback.
                if (result.attempts >= 3 && !is_restore_tab) {
                    std::wstring full_msg =
                        L"Failed to open " + basename
                        + L": password incorrect after 3 attempts.";
                    MessageBoxW(hwnd, full_msg.c_str(), kWindowTitle,
                                MB_OK | MB_ICONWARNING);
                }
                // Phase 12: cancel + exhaustion advance the chain ONLY when this
                // is the restore-issued open (path-correlated) — a reentrant
                // concurrent open must not consume a restore queue slot.
                if (is_restore_tab) restore_on_tab_failed();
                return 0;
            }

            // Authenticated. Build the Tab + DocumentView on the UI
            // thread (mirrors the worker-side path of WM_USER_OPEN_OK
            // but we avoid bouncing back to a worker for the few-µs
            // construction). If construction throws (clone_context OOM,
            // worker thread creation), surface the same generic error
            // path the original worker uses.
            try {
                auto tab = std::make_unique<litepdf::core::Tab>();
                tab->path  = bundle->path;
                tab->label = basename;
                tab->view  = make_document_view(std::move(bundle->doc), *search_dispatcher_,
                                                accepted_pw);

                ColdStartTimer::mark(2);  // Document fully loaded.

                tab->view->search().set_on_update(make_search_update_poster());
                // #258 D9: the extractor's "spans landed" poster, its own gate.
                tab->view->set_on_extraction_update(litepdf::ui::make_coalesced_poster(
                    hwnd_, WM_USER_EXTRACTION_UPDATE, extraction_gate_));
                (void)tabs_->add_tab(std::move(tab));
                // Phase 12: an authenticated tab is a restore success terminal
                // (restore_on_tab_ready also re-checks the path correlation).
                if (is_restore_tab) restore_on_tab_ready(opened);
                schedule_session_save();  // Phase 12: authenticated tab joined
            } catch (...) {
                // Phase 12: a post-auth construction failure is a restore
                // terminal too — but only for the restore-issued open. A
                // concurrent open that throws here falls through to its error
                // box (suppressed for the restore tab to avoid a dialog storm).
                if (is_restore_tab) {
                    restore_on_tab_failed();
                    return 0;
                }
                MessageBoxW(hwnd,
                            L"Failed to open the document after authentication.",
                            kWindowTitle, MB_OK | MB_ICONWARNING);
            }
            return 0;
        }
        case WM_USER_SEARCH_UPDATE:
            on_search_update_posted();
            return 0;
        case WM_USER_CROSS_TAB_UPDATE:
            if (results_panel_) results_panel_->refresh_count();
            return 0;
        case WM_USER_EXTRACTION_UPDATE:
            // #258 D9: release first, so a post claimed after this point is
            // queued anew, then drain every tab: the message names no tab.
            extraction_gate_->release();
            drain_all_tabs();
            return 0;
        case WM_USER_COPY_CANCEL:
            // Plan ruling 4: posted by the progress window; a stale serial is
            // ignored by PendingCopy::cancel. Cancel never shows a box.
            (void)run_copy_steps(pending_copy_.cancel(static_cast<std::uint32_t>(w)), nullptr);
            return 0;
        case WM_COPYDATA:
            return on_copydata(hwnd, w, l);
        case WM_TIMER:
            if (w == kCopyWaitTimer) {
                // #258 spec 3.5: the backstop drain (a final post lost to a
                // second failed PostMessageW) and the 400 ms check. The drain
                // shows its own error, after its loop.
                drain_all_tabs();
                if (auto e = run_copy_steps(pending_copy_.tick(GetTickCount64()), nullptr)) {
                    show_copy_error(*e);
                }
                return 0;
            }
            if (w == kSessionSaveTimer) {
                KillTimer(hwnd_, kSessionSaveTimer);
                // Defense in depth: a save timer can be armed (e.g. by the
                // SetWindowPlacement-induced WM_SIZE during restore) BEFORE
                // restoring_ flips true. Re-check here so a debounced save
                // firing mid-restore can't overwrite session.json with a
                // partial capture.
                if (restoring_ || app_data_dir_.empty()) return 0;
                // Result deliberately discarded: this is the mid-session
                // debounce, which owns no run marker — on_clean_exit is the
                // only caller whose next step depends on the save landing.
                // A refusal here is already latched into the diagnostic, and
                // the next debounce (or the exit save) retries anyway.
                static_cast<void>(save_session_or_report(
                    litepdf::app::session_file_under(app_data_dir_),
                    capture_session()));
            }
            return 0;
        case WM_QUERYENDSESSION:
            cancel_pending_copy();  // #258 spec 3.6
            // We hold no unsaved-but-unsavable state; always allow shutdown.
            return TRUE;
        case WM_ENDSESSION:
            cancel_pending_copy();  // #258 spec 3.6: for either wParam
            // OS shutdown/reboot/logoff terminates the process WITHOUT a
            // WM_DESTROY. Without this, every reboot with tabs open would
            // leave the run marker behind and falsely prompt restore next
            // launch. wParam == TRUE means the session is really ending.
            if (w) on_clean_exit();
            return 0;
        case WM_DESTROY:
            cancel_pending_copy();  // #258 spec 3.6: first
            // #54 D12: a menu detached in full screen is not freed with the
            // window. full_screen_ stays set, so on_clean_exit's save still
            // writes the pre-full-screen placement (D3).
            if (full_screen_ && menu_) {
                DestroyMenu(menu_);
                menu_ = nullptr;
            }
            on_clean_exit();      // Phase 12: flush save + clear run marker
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

// ---------------- Phase 6 Task 10: find-bar helpers -----------------

void MainWindow::update_canvas_hits_source() {
    if (!canvas_) return;
    // Look up the currently-active view on every paint, rather than
    // capturing a raw DocumentView* here: on tab switch the target
    // session changes but the HitsFn binding stays the same. If there
    // is no active view, return empty.
    canvas_->set_hits_source(
        [this](std::size_t page)
            -> std::vector<litepdf::core::SearchSession::Hit>
        {
            auto* v = active_view();
            if (!v) return {};
            return v->search().hits_for_page(page);
        });
}

void MainWindow::on_find_open() {
    if (!find_bar_ || !active_view()) return;  // no tab, no find
    find_bar_->show_or_focus(last_find_query_);
    // Layout again — reposition() only runs when visible, and we just
    // flipped visibility on.
    on_layout();
    update_find_counter();
}

namespace {
// (#140) The page on screen, as the page a search scans first and Find
// Next / Find Previous start from (the spread's left page in two-page mode).
// In the strip (#55, spec 6.3) it is the top visible page, not the current
// page, so every page on screen is scanned first, in reading order.
std::size_t find_start_page(const litepdf::core::DocumentView& v,
                            const litepdf::ui::PdfCanvas* canvas) {
    if (canvas && canvas->layout() == litepdf::ui::LayoutKind::Strip) {
        return static_cast<std::size_t>(canvas->strip_top_visible_page());
    }
    return static_cast<std::size_t>(litepdf::ui::search_start_page(
        v.current_page(), v.page_count(), v.dual_page()));
}
}  // namespace

void MainWindow::on_find_query_changed(const std::wstring& q, bool mc,
                                       bool ww, bool rx) {
    litepdf::core::SearchSession::Flags f{mc, ww, rx};
    auto* v = active_view();
    if (!v) return;
    last_find_query_ = q;
    // Regex / whole-word patterns can fail to compile. Validate before running
    // a scan; on failure flag the find bar and leave the previous results in
    // place rather than clearing to an empty search.
    if ((rx || ww) && !v->search().query_compiles(q, f)) {
        if (find_bar_) find_bar_->set_invalid_pattern(true);
        return;
    }
    if (find_bar_) find_bar_->set_invalid_pattern(false);
    v->search().set_query(q, f, find_start_page(*v, canvas_.get()));
    update_find_counter();
    if (canvas_) {
        canvas_->set_current_hit(std::nullopt);
        InvalidateRect(canvas_->hwnd(), nullptr, FALSE);
    }
}

void MainWindow::on_find_next() {
    auto* v = active_view();
    if (!v || !canvas_) return;
    auto h = v->search().next(find_start_page(*v, canvas_.get()));
    if (!h) return;
    canvas_->set_current_hit(*h);
    canvas_->scroll_into_view(*h);
    // scroll_into_view may have switched the current page; kick a
    // render for the (possibly new) page.
    kick_render(v->current_page(), litepdf::ui::KickReason::Navigate);
    update_find_counter();
}

void MainWindow::on_find_prev() {
    auto* v = active_view();
    if (!v || !canvas_) return;
    auto h = v->search().prev(find_start_page(*v, canvas_.get()));
    if (!h) return;
    canvas_->set_current_hit(*h);
    canvas_->scroll_into_view(*h);
    kick_render(v->current_page(), litepdf::ui::KickReason::Navigate);
    update_find_counter();
}

void MainWindow::on_find_close() {
    if (!find_bar_ || !find_bar_->visible()) return;
    find_bar_->hide();
    if (canvas_) {
        canvas_->set_current_hit(std::nullopt);
    }
    // Phase 6 design Q7 7c: ESC clears highlights. clear() wipes the
    // hit cache and fires on_update so the canvas repaints with no
    // hits. A subsequent Ctrl+F reopens the bar with last_find_query_
    // prefilled, at which point the first keystroke (or an Enter)
    // re-runs the scan.
    if (auto* v = active_view()) {
        v->search().clear();
    }
    update_find_counter();
    if (canvas_) {
        SetFocus(canvas_->hwnd());
        InvalidateRect(canvas_->hwnd(), nullptr, FALSE);
    }
}

void MainWindow::update_find_counter() {
    if (!find_bar_) return;
    auto* v = active_view();
    find_bar_->set_counter(v ? find_counter_text(v->search().progress())
                             : std::wstring());
}

litepdf::core::SearchSession::OnUpdate MainWindow::make_search_update_poster() {
    // Runs on a worker thread. Captures the HWND and the gate by value, never
    // `this`: the lambda can outlive the window, and a PostMessageW to a dead
    // HWND just fails (which reopens the gate, harmlessly).
    return [target = hwnd_, gate = search_update_gate_]() {
        if (!gate->claim()) return;
        if (PostMessageW(target, WM_USER_SEARCH_UPDATE, 0, 0)) return;
        // While our claim held the gate, another worker's update may have
        // found it closed and posted nothing, relying on our message. Reopen
        // and post once more so that update still reaches the UI. A second
        // failure gives up: the window is gone, or its queue (10,000 posted
        // messages) is still full -- then the update waits for the next one.
        gate->post_failed();
        if (gate->claim() && !PostMessageW(target, WM_USER_SEARCH_UPDATE, 0, 0)) {
            gate->post_failed();
        }
    };
}

void MainWindow::on_search_update_posted() {
    // Reopen the gate BEFORE reading any session state: an update claimed
    // before this line is covered by the reads below, one after it posts anew.
    search_update_gate_->release();
    update_find_counter();
    // Not a plain invalidate: every tab's scan posts here once per page (#135).
    if (canvas_) canvas_->on_search_hits_changed();
}

// ---------------- #258 PR 2: a whole-document Copy that waits --------------
// Every rule is PendingCopy's or ExtractionDrain's (unit-tested); what follows
// only maps their steps to Win32 calls. Error boxes come last (D12 step 5):
// after the owner is re-enabled, the timer stopped and, in a drain, after the
// loop over every tab.

void MainWindow::WindowCopyEffects::begin_wait() noexcept {
    // Spec 3.5 steps 1-2: focus first, so no child keeps the keyboard, then the owner.
    win.copy_saved_focus_ = GetFocus();
    SetFocus(nullptr);
    EnableWindow(win.hwnd_, FALSE);
}

bool MainWindow::WindowCopyEffects::start_timer() noexcept {
    // Periodic, until the copy ends (plan ruling 1).
    return SetTimer(win.hwnd_, kCopyWaitTimer, 100, nullptr) != 0;
}

bool MainWindow::WindowCopyEffects::show_dialog() noexcept {
    try {
        win.copy_dlg_ = std::make_unique<CopyProgressDlg>(win.hwnd_, WM_USER_COPY_CANCEL,
                                                          win.pending_copy_.serial());
        if (!win.copy_dlg_->is_valid()) {
            win.copy_dlg_.reset();
            return false;
        }
        const CopyProgress p = win.pending_copy_.progress();
        win.copy_dlg_->set_progress(p.landed, p.total);
        return true;
    } catch (...) {
        // false runs setup_failed(true): no CloseDialog step, so close it here.
        win.copy_dlg_.reset();
        return false;
    }
}

void MainWindow::WindowCopyEffects::update_progress(CopyProgress p) noexcept {
    if (!win.copy_dlg_) return;
    try {
        win.copy_dlg_->set_progress(p.landed, p.total);
    } catch (...) {
        // A title that could not be formatted: the old one stays; the copy goes on.
    }
}

std::optional<CopyError> MainWindow::WindowCopyEffects::write_clipboard() noexcept {
    // No view (tick / cancel / interrupted steps never carry WriteClipboard) or no
    // selection: nothing to write, and the clipboard is left untouched.
    if (!view || !view->selection()) return std::nullopt;
    std::string text;
    try {
        text = litepdf::core::join_text(*view->selection());
    } catch (...) {
        // bad_alloc in practice; noexcept forbids letting anything else out (ruling 2).
        return CopyError::NoMemory;
    }
    switch (write_clipboard_text(win.hwnd_, text)) {
        case ClipboardWrite::Written:
        case ClipboardWrite::Empty:       return std::nullopt;
        case ClipboardWrite::NoMemory:    return CopyError::NoMemory;
        case ClipboardWrite::Unavailable: return CopyError::ClipboardUnavailable;
    }
    return std::nullopt;
}

void MainWindow::WindowCopyEffects::stop_timer() noexcept {
    KillTimer(win.hwnd_, kCopyWaitTimer);
}

void MainWindow::WindowCopyEffects::enable_owner() noexcept {
    // Before CloseDialog, so activation returns to the owner (PrintProgressDlg's order).
    EnableWindow(win.hwnd_, TRUE);
}

void MainWindow::WindowCopyEffects::close_dialog() noexcept {
    win.copy_dlg_.reset();
}

void MainWindow::WindowCopyEffects::restore_focus() noexcept {
    if (IsWindow(win.copy_saved_focus_)) SetFocus(win.copy_saved_focus_);
    win.copy_saved_focus_ = nullptr;
}

std::optional<CopyError> MainWindow::run_copy_steps(CopySteps steps,
                                                    litepdf::core::DocumentView* view) {
    WindowCopyEffects fx(*this, view);
    return perform_copy_steps(pending_copy_, std::move(steps), fx);
}

void MainWindow::show_copy_error(CopyError e) {
    const wchar_t* text = kCopyCouldNotWaitText;
    switch (e) {
        case CopyError::NoMemory:             text = kCopyNoMemoryText; break;
        case CopyError::ClipboardUnavailable: text = kCopyClipboardUnavailableText; break;
        case CopyError::CouldNotWait:         text = kCopyCouldNotWaitText; break;
    }
    MessageBoxW(hwnd_, text, kWindowTitle, MB_OK | MB_ICONWARNING);
}

void MainWindow::on_canvas_copy() {
    // A posted copy with no tab, or no canvas: nothing to copy.
    if (!canvas_) return;
    auto* view = active_view();
    if (!view) return;
    // D15: before live_copy_text() reads any page text. begin_copy keeps its own
    // check for the unit tests.
    if (print_running_) return;

    std::optional<std::string> live;
    try {
        live = canvas_->live_copy_text();
    } catch (const std::bad_alloc&) {
        show_copy_error(CopyError::NoMemory);
        return;
    }

    CopyStart start = begin_copy(*view, pending_copy_, print_running_, std::move(live),
                                 GetTickCount64());
    switch (start.decision) {
        case CopyDecision::Nothing:
            return;
        case CopyDecision::CopyNow:
            switch (write_clipboard_text(hwnd_, start.text)) {
                case ClipboardWrite::NoMemory:
                    show_copy_error(CopyError::NoMemory);
                    break;
                case ClipboardWrite::Unavailable:
                    show_copy_error(CopyError::ClipboardUnavailable);
                    break;
                case ClipboardWrite::Written:
                case ClipboardWrite::Empty:
                    break;
            }
            return;
        case CopyDecision::Error:
            show_copy_error(start.error);
            return;
        case CopyDecision::Wait:
            if (auto e = run_copy_steps(std::move(start.steps), view)) show_copy_error(*e);
            return;
    }
}

void MainWindow::drain_all_tabs() {
    if (!tabs_) return;
    std::vector<litepdf::core::DocumentView*> views;
    const int n = tabs_->count();
    views.reserve(static_cast<std::size_t>(std::max(n, 0)));
    for (int i = 0; i < n; ++i) {
        if (auto* t = tabs_->tab_at(i)) views.push_back(t->view.get());
    }
    litepdf::core::DocumentView* const active = active_view();

    std::optional<CopyError> first_error;
    for (ViewDrain& d : drain_every_view(views, &pending_copy_, GetTickCount64())) {
        if (canvas_ && d.view == active) {
            (void)canvas_->on_selection_drained(d.result.pages, d.result.cleared);
        }
        if (auto e = run_copy_steps(std::move(d.result.steps), d.view); e && !first_error) {
            first_error = e;
        }
    }
    // D12 step 5: one box, the first error, after every tab's steps ran.
    if (first_error) show_copy_error(*first_error);
}

// #258 spec 3.6: end a waiting copy (close the window, re-enable the owner,
// restore focus; the clipboard is untouched) before anything that can run a
// nested loop -- MessageBoxW or the password prompt -- on the disabled owner.
// A copy that completed inside that loop would re-enable the owner under a
// live modal box. Called first in WM_DESTROY, WM_QUERYENDSESSION,
// WM_ENDSESSION (either wParam), WM_USER_OPEN_OK, WM_USER_OPEN_FAILED,
// WM_USER_PASSWORD_PROMPT and WM_DROPFILES, and in on_tab_close_request for
// the copy's own tab. A no-op when no copy waits; never shows a box.
void MainWindow::cancel_pending_copy() {
    (void)run_copy_steps(pending_copy_.interrupted(), nullptr);
}

// ---------------- Phase 6 Tasks 11-14: cross-tab search --------------

void MainWindow::on_cross_tab_find() {
    if (!active_view()) return;      // nothing to search
    if (!results_panel_) return;

    // First-show sizing: one-third of the client height, floored at
    // 200 px so the ListView always has room for a handful of rows.
    if (results_panel_height_px_ == 0) {
        RECT client; GetClientRect(hwnd_, &client);
        results_panel_height_px_ = std::max(200,
            static_cast<int>(client.bottom - client.top) / 3);
    }
    results_panel_->show_and_focus_edit();
    on_layout();
    // #109: the panel took height from the canvas; a fit mode must follow.
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
}

void MainWindow::on_toggle_results() {
    if (!results_panel_) return;
    if (results_panel_->visible()) {
        // Hiding a window does not move the keyboard focus off it: without
        // this, F6 left the focus on the invisible query box (typing went
        // into it) and the next ESC reached the panel instead of the find
        // bar. Read the focus before hide(), while has_focus() can still see
        // it; a focus elsewhere (the canvas, a pane) is left where it is.
        const bool had_focus = results_panel_->has_focus();
        results_panel_->hide();
        if (had_focus && canvas_ && canvas_->hwnd()) SetFocus(canvas_->hwnd());
    } else {
        if (!active_view()) return;  // nothing to search
        if (results_panel_height_px_ == 0) {
            RECT client; GetClientRect(hwnd_, &client);
            results_panel_height_px_ = std::max(200,
            static_cast<int>(client.bottom - client.top) / 3);
        }
        results_panel_->show_and_focus_edit();
    }
    on_layout();
    // #109: either direction changes the canvas height.
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
}

void MainWindow::on_results_query(const std::wstring& q, bool mc, bool ww,
                                  bool rx) {
    if (!cross_tab_ || !tabs_) return;

    // Snapshot open tabs for fan-out. Per §D9 the tab list at dispatch
    // time is frozen; tabs opened afterward are not joined.
    std::vector<litepdf::app::CrossTabSearch::TabRef> snapshot;
    snapshot.reserve(static_cast<std::size_t>(tabs_->count()));
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* t = tabs_->tab_at(i);
        if (!t || !t->view) continue;
        std::wstring label = t->path.filename().wstring();
        if (label.empty()) label = t->label.empty() ? L"Untitled" : t->label;
        snapshot.push_back({t->view.get(), std::move(label)});
    }

    // Cross-tab now carries the panel's own case/whole-word/regex toggles.
    litepdf::core::SearchSession::Flags f{mc, ww, rx};

    // Regex / whole-word patterns can fail to compile. Validate before
    // dispatching; on failure skip the dispatch and keep the prior results in
    // place rather than clearing to an empty search. query_compiles can only
    // judge an OPEN document (it returns true when none is loaded), so probe
    // the first open tab — all tabs share the same pattern grammar, so one
    // open probe is representative. If no tab is open yet (slow-open race),
    // dispatch anyway: each worker's page_hits catches a bad pattern and
    // yields empty, so there is no crash.
    if (rx || ww) {
        for (const auto& tab : snapshot) {
            if (tab.view && tab.view->document().is_open()) {
                if (!tab.view->search().query_compiles(q, f)) return;
                break;
            }
        }
    }

    cross_tab_->dispatch(q, f, std::move(snapshot));

    // Refresh immediately so an empty-query / no-hits case doesn't leave
    // a stale row count visible until the first worker post lands.
    if (results_panel_) results_panel_->refresh_count();
}

void MainWindow::on_results_row_click(std::size_t idx) {
    if (!cross_tab_ || !tabs_ || !canvas_) return;

    const auto hit = cross_tab_->hit_at(idx);
    if (!hit) return;
    const auto& h = *hit;

    // Liveness check: sentinel expires on clear() or the next dispatch().
    // If expired, the owning tab may also be gone; bail without navigation
    // to avoid dereferencing a dangling view_at_submit.
    if (h.session_state.expired()) return;

    // Resolve the tab whose DocumentView produced this hit. Linear search
    // is fine for Phase 6.2 (<=1000 hits, <=32 tabs in practice).
    int target_idx = -1;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* t = tabs_->tab_at(i);
        if (t && t->view.get() == h.view_at_submit) {
            target_idx = i;
            break;
        }
    }
    if (target_idx < 0) return;

    tabs_->set_active(target_idx);
    auto* v = active_view();
    if (!v || !canvas_) return;
    // Recompose a Hit for the canvas overlay + scroll. SearchSession::Hit
    // and CrossTabSearch::Hit share the (page, geom) pair; we copy into
    // the canvas-native shape.
    litepdf::core::SearchSession::Hit sh{h.page, h.geom};
    // scroll_into_view calls change_current_page itself and installs the Hit
    // anchor, so the T7 page-change observer fires for cross-tab search jumps
    // too and the completion lands the page on the hit rather than at its top.
    // set_active above already triggered on_tab_switch -> canvas_->set_view,
    // which fired the observer with the incoming tab's stored page;
    // scroll_into_view's fire reflects the search-jump target.
    //
    // The explicit change_current_page(h.page) that used to sit here is gone:
    // it left scroll_into_view finding the page already correct, which before
    // this task meant the Hit was never installed -- the defect spec 3.4 names.
    // change_current_page installs no anchor of its own; set_pending_anchor is
    // the only installer.
    canvas_->set_current_hit(sh);
    canvas_->scroll_into_view(sh);
    // (#274) The tab's cursor goes to the row too, so the find bar counts from
    // it and Find Next continues from it.
    v->search().select_hit(sh, h.index_on_page);
    kick_render(v->current_page(), litepdf::ui::KickReason::Navigate);
    update_find_counter();
}

void MainWindow::on_results_close() {
    if (!results_panel_) return;
    results_panel_->hide();
    // Drop the cross-tab sentinel (stale hits on this panel after reopen
    // would otherwise keep weak_ptrs alive) and restore each tab's
    // previous on_update observer so the per-tab find-bar counter
    // resumes immediately on Ctrl+F (I1 fix in CrossTabSearch::clear).
    if (cross_tab_) cross_tab_->clear();
    on_layout();
    // #109: the canvas gets the panel's height back.
    if (auto* view = active_view()) kick_render(view->current_page(), litepdf::ui::KickReason::Layout);
    if (canvas_) SetFocus(canvas_->hwnd());
}

LRESULT MainWindow::on_copydata(HWND hwnd, WPARAM, LPARAM l) {
    auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(l);
    if (!cds) return 0;

    if (cds->dwData == litepdf::app::kIpcBringToFront) {
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        return 1;
    }

    if (cds->dwData == litepdf::app::kIpcOpenPath) {
        // Validate: non-empty, sane length, null-terminated UTF-16.
        if (cds->cbData < sizeof(wchar_t)) return 0;
        if (cds->cbData > 64u * 1024u) return 0;
        if (cds->cbData % sizeof(wchar_t) != 0) return 0;
        const wchar_t* data = static_cast<const wchar_t*>(cds->lpData);
        const std::size_t count = cds->cbData / sizeof(wchar_t);
        if (count == 0 || data[count - 1] != L'\0') return 0;

        std::filesystem::path p(std::wstring(data, count - 1));
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        // IPC sender already canonicalizes before forwarding (see main.cpp
        // — sender's CWD is the authoritative context). We canonicalize
        // again here as a safety net in case an older sender / third-party
        // caller skipped sender-side normalization.
        std::filesystem::path normalized = canonicalize_for_mru(p);
        mru_.push(normalized.wstring());
        mru_.save();
        open_tab_async(std::move(normalized));
        return 1;
    }
    return 0;
}

int MainWindow::run(HINSTANCE hInstance, int nCmdShow,
                    const std::filesystem::path& initial_path,
                    bool offer_restore) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc),
        ICC_STANDARD_CLASSES | ICC_TAB_CLASSES |
        ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES |
        ICC_BAR_CLASSES |    // PR-B: msctls_statusbar32
        ICC_PROGRESS_CLASS };  // #258: the copy progress window's bar
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon         = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hIconSm       = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClassName;
    wc.lpszMenuName  = nullptr;  // attach per-instance via CreateWindowEx
    if (!RegisterClassExW(&wc)) return 1;

    // Kept in menu_: full screen detaches it and attaches it again (#54).
    menu_ = LoadMenuW(hInstance, MAKEINTRESOURCEW(IDM_MAIN_MENU));

    // WS_CLIPCHILDREN: belt-and-braces with WS_CLIPSIBLINGS on PdfCanvas.
    // Ensures the frame window's paint never touches any child HWND's
    // area. Important for Phase 6 FindBar, which floats over the canvas
    // and would otherwise be clobbered by the frame's background paint.
    hwnd_ = CreateWindowExW(
        0, kWindowClassName, title_base().c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1024, 768,
        nullptr, menu_, hInstance, this);
    if (!hwnd_) return 1;

    // Accelerators: Ctrl+O for Open; Ctrl+= / Ctrl+- for zoom; Ctrl+0 (Fit
    // Width) and Ctrl+\ (Fit Page, #254) for the fit modes;
    // F5 toggles the outline pane; F4 reserved for the Phase 7 thumbnail
    // pane (registered now so the accelerator slot is taken — handler
    // lands in Phase 7 Task 8). Phase 5 adds tab management:
    // Ctrl+W closes active tab, Ctrl+Tab / Ctrl+Shift+Tab cycles,
    // Ctrl+1..9 jumps to tab N.
    ACCEL accels[] = {
        { FCONTROL | FVIRTKEY, 'O',          IDM_FILE_OPEN     },
        { FCONTROL | FVIRTKEY, 'P',          IDM_FILE_PRINT    },  // Phase 8.5
        // #52. Bare accelerators like every other entry, dispatched by focus in
        // the WM_COMMAND arms so an edit control still gets its own copy.
        { FCONTROL | FVIRTKEY, 'C',          IDM_EDIT_COPY       },
        { FCONTROL | FVIRTKEY, 'A',          IDM_EDIT_SELECT_ALL },
        { FCONTROL | FVIRTKEY, VK_OEM_PLUS,  IDM_ZOOM_IN       },  // Ctrl+=
        { FCONTROL | FVIRTKEY, VK_OEM_MINUS, IDM_ZOOM_OUT      },  // Ctrl+-
        { FCONTROL | FVIRTKEY, '0',          IDM_ZOOM_FIT_WIDTH },
        { FCONTROL | FVIRTKEY, VK_OEM_5,     IDM_ZOOM_FIT_PAGE  },  // Ctrl+\ (#254)
        { FCONTROL | FVIRTKEY, 'G',          IDM_VIEW_GOTO_PAGE },  // #48
        { FVIRTKEY,            VK_F4,        IDM_VIEW_THUMBS   },
        { FVIRTKEY,            VK_F5,        IDM_VIEW_OUTLINE  },
        { FVIRTKEY,            VK_F11,       IDM_VIEW_FULL_SCREEN },  // #54
        // Phase 8: Tier 3 view-mode toggles. Modifier-consistent
        // Ctrl+Shift+_ pair so they read as a deliberate group; bare
        // Ctrl+D is reserved for a future "Duplicate Tab" affordance.
        { FCONTROL | FSHIFT | FVIRTKEY, 'I', IDM_VIEW_INVERT    },
        { FCONTROL | FSHIFT | FVIRTKEY, 'D', IDM_VIEW_DUAL_PAGE },
        // #53: View > Rotate Clockwise / Counterclockwise, Zoom In / Out's keys
        // with Shift added.
        { FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_PLUS,  IDM_VIEW_ROTATE_CW  },  // Ctrl+Shift+=
        { FCONTROL | FSHIFT | FVIRTKEY, VK_OEM_MINUS, IDM_VIEW_ROTATE_CCW },  // Ctrl+Shift+-
        // Phase 5: tab management.
        { FCONTROL | FVIRTKEY,          'W',     IDM_TAB_CLOSE  },
        { FCONTROL | FVIRTKEY,          VK_TAB,  IDM_TAB_NEXT   },
        { FCONTROL | FSHIFT | FVIRTKEY, VK_TAB,  IDM_TAB_PREV   },
        { FCONTROL | FVIRTKEY, '1', IDM_TAB_GOTO_1 },
        { FCONTROL | FVIRTKEY, '2', IDM_TAB_GOTO_2 },
        { FCONTROL | FVIRTKEY, '3', IDM_TAB_GOTO_3 },
        { FCONTROL | FVIRTKEY, '4', IDM_TAB_GOTO_4 },
        { FCONTROL | FVIRTKEY, '5', IDM_TAB_GOTO_5 },
        { FCONTROL | FVIRTKEY, '6', IDM_TAB_GOTO_6 },
        { FCONTROL | FVIRTKEY, '7', IDM_TAB_GOTO_7 },
        { FCONTROL | FVIRTKEY, '8', IDM_TAB_GOTO_8 },
        { FCONTROL | FVIRTKEY, '9', IDM_TAB_GOTO_9 },
        // Phase 6: in-doc find + (stubbed) cross-tab find + results
        // panel toggle. ESC is a bare accelerator, so it reaches
        // IDM_FIND_CLOSE whatever holds the focus; that handler in
        // WM_COMMAND above decides which UI it closes.
        { FCONTROL | FVIRTKEY,          'F',       IDM_FIND           },
        { FVIRTKEY,                     VK_F3,     IDM_FIND_NEXT      },
        { FSHIFT   | FVIRTKEY,          VK_F3,     IDM_FIND_PREV      },
        { FCONTROL | FSHIFT | FVIRTKEY, 'F',       IDM_CROSS_TAB_FIND },
        { FVIRTKEY,                     VK_F6,     IDM_TOGGLE_RESULTS },
        { FVIRTKEY,                     VK_ESCAPE, IDM_FIND_CLOSE     },
    };
    haccel_ = CreateAcceleratorTableW(accels, _countof(accels));

    ShowWindow(hwnd_, nCmdShow);
    ColdStartTimer::mark(1);  // Window visible.
    UpdateWindow(hwnd_);

    // Phase 12 Task 9: the CLI initial_path is deferred — it must not race the
    // restore chain. maybe_offer_restore() either runs the restore (opening the
    // deferred file at restore_finish) or, on decline / no abnormal exit / no
    // session, opens it immediately via open_deferred_initial_path(). The
    // window is shown + laid out by now, so MessageBoxW has a parent and the
    // placement / GetClientRect APIs are valid.
    if (!initial_path.empty()) deferred_initial_path_ = initial_path;
    maybe_offer_restore(offer_restore);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // #258 spec 3.5: the copy progress window's keys (Esc, Tab, Enter) first;
        // accelerators are skipped while a copy waits or closes (Esc is a bare
        // accelerator and would run IDM_FIND_CLOSE).
        if (copy_dlg_ && IsDialogMessageW(copy_dlg_->hwnd(), &msg)) continue;   // before accelerators
        if (haccel_ && pending_copy_.translates_accelerators() &&
            TranslateAcceleratorW(hwnd_, haccel_, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

}  // namespace litepdf::ui
