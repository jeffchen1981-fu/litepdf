#pragma once
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

#include "app/AppPaths.hpp"      // Phase 12: app_data_dir / session_file_under
#include "app/AppRunGuard.hpp"   // Phase 12: abnormal-exit run marker
#include "app/CrossTabSearch.hpp"
#include "core/DocumentView.hpp"   // #254: DocumentView::ZoomMode in apply_fit_mode (MuPDF-free)
#include "core/MruList.hpp"
#include "core/SessionStore.hpp" // Phase 12: SessionState + save_session
#include "core/ViewPrefs.hpp"    // #55: the continuous-scroll preference
#include "ui/CopyProgressDlg.hpp"  // #258 PR 2: the copy progress window
#include "ui/FindBar.hpp"
#include "ui/OutlinePane.hpp"
#include "ui/PdfCanvas.hpp"
#include "ui/PendingCopy.hpp"      // #258 PR 2: the copy that waits
#include "ui/ResultsPanel.hpp"
#include "ui/Splitter.hpp"
#include "ui/StatusBar.hpp"
#include "ui/TabManager.hpp"
#include "ui/VerticalSplitter.hpp"
#include "ui/detail/EffectiveLayout.hpp"
#include "ui/detail/PostCoalescer.hpp"

namespace litepdf::app { class ThreadPoolDispatcher; }

namespace litepdf::ui {

class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    MainWindow(const MainWindow&)            = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // Registers window class, creates HWND, runs message pump.
    // If initial_path is non-empty, opens it asynchronously after ShowWindow
    // (deferred until a restore, if any, completes — see Task 9).
    // offer_restore (set by wWinMain from AppRunGuard) drives the
    // prompt-after-abnormal-exit session restore.
    // Returns WM_QUIT's wParam (0 on clean exit).
    int run(HINSTANCE hInstance, int nCmdShow,
            const std::filesystem::path& initial_path = {},
            bool offer_restore = false);

    // When true, PdfCanvas mirrors the cold-start timing line to stderr in
    // addition to OutputDebugStringW. Set before run().
    void set_log_timings(bool on) { log_timings_ = on; }
    bool log_timings() const { return log_timings_; }

    // Phase 12: borrow the wWinMain-owned AppRunGuard (non-owning; it
    // outlives run()). Set before run() so on_clean_exit() can clear the
    // abnormal-exit marker. Left null => marker handling is skipped.
    void set_run_guard(litepdf::app::AppRunGuard* g) { run_guard_ = g; }

    // Phase 12: the resolved %LOCALAPPDATA%\LitePDF dir, or empty when
    // resolution failed (persistence disabled). wWinMain reuses this single
    // resolution for the crash handler + run marker so the crash dir, marker,
    // and session file all share one path. Valid after construction.
    const std::filesystem::path& app_data_dir() const { return app_data_dir_; }

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle_message(HWND, UINT, WPARAM, LPARAM);

    // Open a new tab for `path` asynchronously (one request -> one tab).
    void open_tab_async(std::filesystem::path path);
    void kick_render(int page, litepdf::ui::KickReason reason);  // recompute zoom, submit render, post to canvas
    // #254: View > Fit Width / Fit Page. Sets the active tab's fit mode, refits
    // through the canvas, re-renders and saves. Called only with a fit mode.
    void apply_fit_mode(litepdf::core::DocumentView::ZoomMode mode);

    // #57: push the active view's live zoom percentage to the status bar.
    // No-op without a status bar or an active view (the empty state is
    // StatusBar::set_empty's job). Writes text only -- it must never submit a
    // render or change the view, because the canvas calls it from inside its
    // render-completion arm.
    void refresh_zoom_readout();

    // Navigate to `page` from a click (outline entry, thumbnail). Fires the
    // page-change observer, anchors the new page at its top, and renders --
    // but only anchors when the VIEW actually moves. In spread mode a click on
    // the other half of the current spread changes the page without changing
    // what is displayed, and must leave the scroll position alone.
    void navigate_click(int page);

    void on_layout();                    // reposition canvas + outline + tab strip
    // Results panel height `h` clamped to the live client (#93). on_layout
    // and the splitter drag both go through it, so they agree on the bounds.
    int clamp_results_panel_height(int h) const;
    void toggle_outline();               // F5 handler
    void toggle_thumbs();                // F4 handler (Phase 7 Task 8)
    void on_toggle_status_bar();         // IDM_VIEW_STATUS_BAR (#59)
    // Show or hide the status bar and re-fit the canvas to the new height.
    // The toggle calls it, and so does Ctrl+G on a hidden bar (#48).
    void set_status_bar_visible(bool visible);
    void on_goto_page();                 // IDM_VIEW_GOTO_PAGE (#48)
    void on_outline_navigate(int page);  // callback from OutlinePane

    // #54: full screen (spec 3.3). Enter saves the placement, un-maximizes,
    // hides the status bar, detaches the menu, drops the frame and covers the
    // monitor; exit reverses it. Window-level, not per tab (D1).
    void enter_full_screen();
    void exit_full_screen();
    void toggle_full_screen();           // IDM_VIEW_FULL_SCREEN (F11)
    // D10: the geometry guard. Runs from the posted WM_USER_FULL_SCREEN_REFIT; re-reads
    // the live state, so a message left in the queue across an exit is a no-op.
    void refit_full_screen();
    // The tab strip's height in the layout: 0 in full screen or with no tab.
    // on_layout and clamp_results_panel_height both read it, so the two never
    // disagree about the strip (D4).
    int tab_strip_height(UINT dpi) const;

    // Phase 7 Task 8: which left-dock pane (if any) is currently
    // visible. Returns the pane's HWND for layout, or nullptr if both
    // outline + thumb pane are hidden. F4/F5 enforce mutual exclusion
    // so at most one is non-null at any time.
    HWND left_pane_hwnd() const;

    // Send a theme message to every tab's thumbnail pane, hidden or not,
    // so each is current when it next shows (#90). Tabs whose pane was
    // never created are skipped; the pane reads the theme when it is.
    void send_to_thumb_panes(UINT msg, WPARAM w, LPARAM l);

    // Phase 6 Task 10: find-bar integration.
    void on_find_open();        // IDM_FIND: show or focus find bar
    void on_find_next();        // IDM_FIND_NEXT or Enter / F3
    void on_find_prev();        // IDM_FIND_PREV or Shift+Enter / Shift+F3
    void on_find_close();       // IDM_FIND_CLOSE: hide, clear highlight, refocus canvas
    void on_find_query_changed(const std::wstring& q, bool match_case,
                               bool whole_word, bool regex);
    void update_find_counter();           // read SearchSession -> set_counter
    void update_canvas_hits_source();     // rebind canvas HitsFn to active view
    void on_search_update_posted();       // WM_USER_SEARCH_UPDATE handler
    // The SearchSession observer every tab installs: posts WM_USER_SEARCH_UPDATE
    // through search_update_gate_, so at most one is ever queued (#135).
    litepdf::core::SearchSession::OnUpdate make_search_update_poster();

    // Phase 6 Tasks 11-14: cross-tab search + bottom results panel.
    void on_cross_tab_find();                        // IDM_CROSS_TAB_FIND (Ctrl+Shift+F)
    void on_toggle_results();                        // IDM_TOGGLE_RESULTS (F6)
    void on_results_query(const std::wstring& q, bool mc, bool ww,
                          bool rx);                  // ResultsPanel Enter / toggle
    void on_results_row_click(std::size_t hit_idx);  // ResultsPanel row click
    void on_results_close();                         // ResultsPanel x button / cleanup

    // Active-tab view accessor -- replaces the old `view_` raw reference.
    // Returns nullptr when no tab is active.
    litepdf::core::DocumentView* active_view();

    // Tab-switch handler registered with TabManager.
    void on_tab_switch(int new_index, int old_index);

    // #55, spec 3.4 / 7.3: the only owner of layout switches. Computes the
    // layout `tab` should show (PagedSingle for a null tab or view -- the last
    // tab closed) from its two-page flag and that view's preference, and applies
    // it (ApplyLayout.hpp): the view's continuous flag and L1 cap, then, for a
    // switch into or out of the strip or between its one and two columns, the
    // canvas's layout-switch reset; a paged single <-> spread switch keeps
    // set_dual_page (spec deviation 2). The caller kicks the render. `carry_position` carries the reader's position across a
    // switch within one tab (spec 7.3).
    void apply_effective_layout(litepdf::core::Tab* tab, bool carry_position);

    // #55, spec 7.3: the View > Continuous Scroll item's enabled / checked state,
    // for the active tab. The one predicate both the WM_INITMENUPOPUP arm and the
    // IDM_VIEW_CONTINUOUS handler read, so the handler refuses exactly when the
    // item is greyed and a posted command cannot toggle it either (the #48 rule).
    litepdf::ui::ContinuousMenuState continuous_item_state();

    // Tab-close handler registered with TabManager (from middle-click).
    // The one path that destroys a tab; refuses while print_running_.
    void on_tab_close_request(int index);

    // #237: true for the whole of PrintJob::run, which holds the active tab's
    // Document by reference. Its modal dialogs and its abort procedure dispatch
    // queued messages on this thread, so a queued tab close would otherwise
    // destroy that Document mid-job.
    bool print_running_ = false;

    // Rewrite window title based on the active tab (or reset to the bare title; dev builds add "<version>-dev").
    void update_window_title();

    // WM_COPYDATA handler for single-instance IPC (see app/SingleInstance.hpp).
    LRESULT on_copydata(HWND hwnd, WPARAM w, LPARAM l);

    // Absolutize + resolve the path so MRU entries don't accumulate
    // ".\foo.pdf" / "C:\tmp\foo.pdf" / "foo.pdf" duplicates. On
    // canonicalization failure (permission denied, race, etc.) the
    // input is returned unchanged -- MRU staleness beats data loss.
    static std::filesystem::path canonicalize_for_mru(
        const std::filesystem::path& p);

    HWND    hwnd_   = nullptr;
    HACCEL  haccel_ = nullptr;
    // #54: the main menu. Owned by the window while attached; detached in full
    // screen, when WM_DESTROY frees it (D12).
    HMENU   menu_   = nullptr;
    bool    full_screen_ = false;
    // The placement saved on entry; valid only while full_screen_. The session
    // saves it instead of the live, monitor-sized one (D3).
    WINDOWPLACEMENT pre_full_screen_{};
    bool    status_bar_before_full_screen_ = false;
    // D10a: set only around exit's SetWindowPlacement, so a WM_DPICHANGED it causes
    // does not apply its DPI-scaled suggested rect to the restored placement.
    bool    placing_ = false;
    // Phase 6: single process-wide dispatcher shared by every tab's
    // SearchSession. Declared BEFORE tabs_/canvas_ so that on
    // MainWindow destruction it is destroyed AFTER them — each tab's
    // DocumentView holds a ref to this dispatcher via its SearchSession.
    // The dispatcher's dtor drains any queued task so in-flight work
    // finishes before the dispatcher goes away.
    std::unique_ptr<litepdf::app::ThreadPoolDispatcher> search_dispatcher_;
    // Phase 6 Task 11-14: cross-tab query orchestrator. Declared AFTER
    // search_dispatcher_ (it captures per-tab session observers whose
    // aggregation lambdas reach into CrossTabSearch::Impl — which in turn
    // gets modified by dispatch() that submits dispatcher tasks) and
    // BEFORE tabs_ so that cross_tab_ outlives every tab's SearchSession.
    // When a tab closes, its SearchSession destructs and drops the chained
    // observer lambda; cross_tab_ is still alive so the lambda's captures
    // (which include weak_sentinel) are safely torn down.
    std::unique_ptr<litepdf::app::CrossTabSearch> cross_tab_;
    // DECLARATION ORDER IS LOAD-BEARING (#52): tabs_ before canvas_, so the
    // canvas is destroyed BEFORE tabs_ at exit. The canvas holds a raw DocumentView*
    // that must never be read after tabs_ has destroyed the views. (Its
    // mid-gesture Document::TextPage is escrow-backed and would survive either
    // order; the raw view pointer would not.)
    std::unique_ptr<TabManager>   tabs_;
    std::unique_ptr<PdfCanvas>    canvas_;
    std::unique_ptr<OutlinePane>  outline_;
    // Phase 6 Task 10: floating find bar, child HWND of MainWindow. Created
    // in WM_CREATE, hidden until Ctrl+F. Destroyed by unique_ptr dtor
    // (which calls DestroyWindow on its HWND). Declared AFTER canvas_ so
    // that on destruction the find bar tears down before the canvas —
    // callbacks captured in find_bar_ reference this-> but never reach into
    // canvas_ at teardown (bar is hidden / destroyed first).
    std::unique_ptr<FindBar>      find_bar_;
    // Phase 6 Tasks 12-13: bottom-docked results panel + drag splitter.
    // Declared AFTER find_bar_/canvas_/tabs_ so that on destruction these
    // tear down first: their callbacks capture `this` and would otherwise
    // try to reach cross_tab_ / tabs_ via on_results_* helpers.
    std::unique_ptr<ResultsPanel> results_panel_;
    std::unique_ptr<Splitter>     splitter_;
    // PR-B: bottom status bar (page indicator + go-to-page). Owns its own
    // height; on_layout reserves status_bar_->height_px() at the bottom.
    std::unique_ptr<StatusBar>    status_bar_;
    // Phase 7 Task 8: one VerticalSplitter for the left dock (shared by
    // OutlinePane + per-tab ThumbnailPane). Visible only when one of the
    // two left panes is. set_on_drag updates left_pane_width_px_ and
    // re-invokes on_layout. Declared after Splitter for symmetry; the
    // dtor order doesn't matter (no cross-references).
    std::unique_ptr<VerticalSplitter> v_splitter_;
    // 0 = hidden; first Ctrl+Shift+F / F6 seeds to max(200 px, 1/3 client).
    // The user's chosen height: on_layout lays out a clamped copy and never
    // writes it back, so the panel grows back when the window does (#93).
    int                           results_panel_height_px_ = 0;
    // Phase 7 D12: width of the left dock (outline / thumb pane) in
    // device pixels. Single-instance app-wide value — no persistence,
    // no per-tab override. Seeded to ~250 dip on WM_CREATE; updated by
    // VerticalSplitter drag events. on_layout reads this; F4/F5 layout
    // path uses it to position the left pane + the splitter.
    int                           left_pane_width_px_ = 0;
    std::wstring                  last_find_query_;
    // #135: one gate for every tab's search updates -- the handler reads only
    // the active view, so one queued message covers them all. Shared with the
    // posters, which run on worker threads and may outlive this window.
    std::shared_ptr<PostCoalescer> search_update_gate_ =
        std::make_shared<PostCoalescer>();
    // #258 D9: one gate for every tab's "spans landed" posts, its own (not
    // search_update_gate_: that handler reads the active view only). The
    // handler releases it, then drains every tab. Shared with the posters.
    std::shared_ptr<PostCoalescer> extraction_gate_ =
        std::make_shared<PostCoalescer>();

    // ---- #258 PR 2: a whole-document Copy that waits (spec 3.5 / 3.6) ----
    // Every rule lives in PendingCopy and ExtractionDrain; these members only
    // map PendingCopy's steps to Win32 calls.
    PendingCopy                      pending_copy_;
    std::unique_ptr<CopyProgressDlg> copy_dlg_;
    HWND                             copy_saved_focus_ = nullptr;  // BeginWait's GetFocus
    static constexpr UINT_PTR        kCopyWaitTimer = 0xC0DF;      // periodic, 100 ms

    // The CopyEffects MainWindow implements: each member is one Win32 call (or
    // a few) and catches its own failures. `view` is the DocumentView whose
    // selection write_clipboard joins; null for tick / cancel / interrupted
    // steps, where no WriteClipboard step occurs.
    struct WindowCopyEffects final : CopyEffects {
        WindowCopyEffects(MainWindow& w, litepdf::core::DocumentView* v) noexcept
            : win(w), view(v) {}
        void begin_wait() noexcept override;
        bool start_timer() noexcept override;
        bool show_dialog() noexcept override;
        void update_progress(CopyProgress p) noexcept override;
        std::optional<CopyError> write_clipboard() noexcept override;
        void stop_timer() noexcept override;
        void enable_owner() noexcept override;
        void close_dialog() noexcept override;
        void restore_focus() noexcept override;

        MainWindow&                  win;
        litepdf::core::DocumentView* view;
    };

    void on_canvas_copy();       // IDM_EDIT_COPY's canvas branch (#258 D13)
    void drain_all_tabs();       // WM_USER_EXTRACTION_UPDATE and the wait timer (D9, D12)
    void cancel_pending_copy();  // spec 3.6: end a waiting copy before a nested loop
    std::optional<CopyError> run_copy_steps(CopySteps steps,
                                            litepdf::core::DocumentView* view);
    void show_copy_error(CopyError e);
    // TODO(phase-6.x): preserve match-case across find-bar reopens once
    // FindBar::show_or_focus grows a second arg. For now each reopen
    // inherits whatever checkbox state the bar keeps internally.
    litepdf::core::MruList        mru_;
    // #55: view preferences (the continuous-scroll preference), loaded once at
    // construction beside the MRU.
    litepdf::core::ViewPrefs      view_prefs_;
    bool                          log_timings_ = false;

    // ---- Phase 12: crash-safe session persistence -----------------------
    // Snapshot the live window + tab state into a serializable struct.
    litepdf::core::SessionState capture_session() const;
    // Debounced auto-save (coalesces bursts). No-op when persistence is
    // disabled (empty app_data_dir_) or a restore is in flight.
    void schedule_session_save();
    // Flush a final save + clear the run marker. Shared by WM_DESTROY and
    // WM_ENDSESSION; idempotent. Skips both while restoring_ (Task 9) so a
    // mid-restore exit re-offers the FULL session next launch.
    void on_clean_exit();

    std::filesystem::path      app_data_dir_;          // empty => persistence disabled
    litepdf::app::AppRunGuard* run_guard_   = nullptr; // non-owning; lives in wWinMain
    bool                       restoring_   = false;   // suppresses auto-save mid-restore
    static constexpr UINT_PTR  kSessionSaveTimer = 0xC0DE;

    // ---- Phase 12 Task 9: sequential restore orchestrator ----------------
    // Restore is prompt-after-abnormal-exit only and opens tabs ONE AT A TIME
    // (saved order preserved, completion attributable, encrypted tabs handled).
    // The CLI initial_path is deferred until restore finishes (or is declined)
    // so it never races the restore chain. Every terminal of the in-flight
    // open (success / failure / cancel / exhaustion) funnels back here exactly
    // once so restoring_ can never get stuck true.
    void maybe_offer_restore(bool offer);   // prompt, filter, place window, start
    void restore_open_next();               // issue the next sequential open
    void restore_on_tab_ready(const std::filesystem::path& opened);  // OPEN_OK / password-success
    void restore_on_tab_failed();           // any non-success terminal of the in-flight open
    void restore_finish();                  // resolve active tab by path, re-enable saves
    void open_deferred_initial_path();      // honor the CLI file once, after restore / on decline

    std::vector<litepdf::core::SessionTab> restore_queue_;
    std::size_t                   restore_index_ = 0;
    std::filesystem::path         restore_pending_path_;  // path restore_open_next last issued
    std::filesystem::path         restore_active_path_;   // resolve active tab by PATH, not index
    std::optional<std::filesystem::path> deferred_initial_path_;
    static constexpr std::size_t  kMaxRestoreTabs = 24;   // cap a runaway restore
};

}  // namespace litepdf::ui
