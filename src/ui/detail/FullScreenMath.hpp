// LitePDF - pure full-screen geometry and session helpers (#54 Task 1).
// Header-only so unit tests link them without a MainWindow.
//
// Spec D10: the full-screen refit is a no-op when the window already covers the
// monitor exactly (no flicker, no resize loop), and is skipped while iconic
// (a minimized window reports a parked rect; refitting it would un-minimize).
// Spec D3: while in full screen the session saves the placement captured
// before entering, never the live borderless one.
#pragma once
#include <windows.h>

namespace litepdf::ui::detail {

// True when `window` must be moved to `monitor`: any edge differs. Never true
// while `iconic`.
inline bool full_screen_needs_refit(const RECT& window, const RECT& monitor,
                                    bool iconic) {
    if (iconic) return false;
    return window.left != monitor.left || window.top != monitor.top ||
           window.right != monitor.right || window.bottom != monitor.bottom;
}

// The placement to persist: the pre-full-screen `saved` one while in full
// screen, otherwise the `live` one. Returns a reference to one of the inputs.
inline const WINDOWPLACEMENT& session_placement(bool full_screen,
                                                const WINDOWPLACEMENT& live,
                                                const WINDOWPLACEMENT& saved) {
    return full_screen ? saved : live;
}

}  // namespace litepdf::ui::detail
