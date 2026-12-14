#pragma once

// ui::StatusBar -- PR-B: a msctls_statusbar32 docked at the bottom of
// MainWindow, hosting the page indicator, the go-to-page input and the zoom
// box (#57; editable since the zoom input was added).
//
// Single part, children at fixed offsets -- no SB_SETPARTS. MainWindow owns
// positioning: it asks for height_px() in on_layout, reserves that much at the
// bottom of the client area, and calls set_bounds().
//
// WM_SIZE is sent EXPLICITLY in two places -- construction and update_dpi --
// only to make the control compute its own themed natural height for the
// current font, which is then read back and handed to MainWindow.
//
// It also arrives implicitly from every SetWindowPos in set_bounds, and
// msctls_statusbar32 re-docks itself to the parent's bottom when it gets one.
// That is harmless rather than a race, and the reason is worth stating because
// it is not obvious: the control re-docks to
// (0, parent_h - internal_h, parent_w, internal_h), and `internal_h` is exactly
// what measure() read into height_px, which is what on_layout subtracts. The
// two can only disagree if internal_h changes without measure() following, and
// internal_h changes only on WM_SETFONT -- which happens in the constructor and
// in update_dpi, each immediately followed by measure(). So the control's own
// idea of where it belongs and the layout's are the same rect by construction.

#include <functional>
#include <memory>

#include <windows.h>

namespace litepdf::ui {

class StatusBar {
public:
    // A page was committed in the box. The argument is a ZERO-BASED index --
    // the 1-based UI value is converted inside the bar (detail::parse_page_input).
    using OnGoto = std::function<void(int page_index)>;
    // The box is done with the keyboard: Esc, or any commit (valid or not).
    // The owner returns focus to the canvas.
    using OnFocusOut = std::function<void()>;
    // A wheel message (WM_MOUSEWHEEL or WM_MOUSEHWHEEL) reached the box. Wheel
    // input can be delivered to the FOCUSED window, so without forwarding, the
    // wheel would be dead whenever the reader had clicked into the page box.
    // The owner returns the canvas's own result, and the box hands that back
    // to the sender -- so a WM_MOUSEHWHEEL keeps the canvas's TRUE (#56).
    using OnWheel = std::function<LRESULT(UINT msg, WPARAM, LPARAM)>;
    // A zoom was committed in the zoom box: `pct` is a DocumentView::zoom_pct()
    // value (1.0 is 100%), parsed by detail::parse_zoom_input and NOT clamped --
    // DocumentView::set_zoom_pct clamps, and the owner's set_zoom() then shows
    // the value it landed on.
    using OnZoom = std::function<void(float pct)>;

    StatusBar(HINSTANCE hInstance, HWND parent);
    ~StatusBar();

    StatusBar(const StatusBar&)            = delete;
    StatusBar& operator=(const StatusBar&) = delete;

    // Forward-declared PUBLICLY, not privately: the two subclass procedures in
    // StatusBar.cpp are free functions and receive an Impl* as their ref_data,
    // so they have to be able to name the type. Same reason FindBar.hpp
    // declares FindBar::Impl in its public section. Impl stays opaque here.
    struct Impl;

    HWND hwnd() const;

    // Natural height at the current DPI, in pixels -- or 0 while the bar is
    // hidden, which is what makes MainWindow's layout give the strip back.
    // Measured from the control itself at construction and re-measured by
    // update_dpi().
    int height_px() const;

    // #59: show or hide the whole bar. Hiding hands the keyboard back first if
    // the page box holds it. The measured height is kept while hidden, so a
    // DPI change in between cannot bring back a reserved strip. The owner
    // re-runs its layout afterwards.
    void set_visible(bool visible);
    bool visible() const;

    // Position the bar in parent-client coordinates and re-lay the children.
    void set_bounds(const RECT& bounds);

    // Rebuild the font and re-measure after a DPI change.
    void update_dpi(UINT dpi);

    // Show a live document: `page_index` is 0-based, the box shows page_index+1.
    // Honours detail::should_overwrite_page_box, so it will not clobber digits
    // the reader is in the middle of typing.
    void set_page(int page_index, int page_count);

    // Show the magnification (#57). `pct` is DocumentView::zoom_pct(): 1.0 is
    // "100%". Skips the write and the repaint when the formatted text has not
    // changed, so callers may call it on every render completion. Like
    // set_page, it does not clobber a number the reader is typing into the box.
    void set_zoom(float pct);

    // No document (last tab closed): clear all three children and disable the box.
    void set_empty();

    // True while the page box holds the keyboard focus AND the bar is visible.
    //
    // MainWindow needs this because ESC is a BARE ACCELERATOR in this app
    // (`{ FVIRTKEY, VK_ESCAPE, IDM_FIND_CLOSE }`), and TranslateAcceleratorW
    // runs before the message is dispatched to any child -- so ESC never
    // reaches this control's WM_KEYDOWN and the status bar cannot claim it on
    // its own. The IDM_FIND_CLOSE arm in Task 5 asks this question instead.
    bool page_box_has_focus() const;
    // The same for the zoom box, which ESC hands back to the canvas the same way.
    bool zoom_box_has_focus() const;

    // #48: the box can take a page number -- the box exists and a document
    // with at least one page is showing. Read from the state set_page() and
    // set_empty() keep, not IsWindowEnabled, so it cannot drift from
    // set_empty(). Ignores visibility: MainWindow shows a hidden bar first.
    // MainWindow's Ctrl+G guard and the View-menu enable state both use it.
    bool page_box_enabled() const;

    // #48 (Ctrl+G): give the page box the keyboard and select all of its text,
    // so the next digit replaces the page number. No-op unless
    // page_box_enabled(). The caller makes sure the bar is visible.
    void focus_page_box();

    void set_on_goto(OnGoto cb);
    void set_on_focus_out(OnFocusOut cb);
    void set_on_wheel(OnWheel cb);
    void set_on_zoom(OnZoom cb);

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace litepdf::ui
