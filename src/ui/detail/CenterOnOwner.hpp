#pragma once
// ui::detail helper that centres a dialog on the window that owns it (#268).
//
// DS_CENTER centres in the work area of the owner's monitor, which can be far from
// a small owner window. Every dialog template keeps DS_CENTER as the fallback for
// the cases this leaves alone.

#include <algorithm>

#include <windows.h>

namespace litepdf::ui::detail {

// Call from WM_INITDIALOG, before the dialog is shown. Keeps the dialog inside the
// work area of the owner's monitor; one too large for it keeps its top left corner
// there. Does nothing without an owner, or with a minimised one: that window's rect
// is a parking place off the desktop.
inline void center_on_owner(HWND dialog) noexcept {
    const HWND owner = GetWindow(dialog, GW_OWNER);
    if (!owner || IsIconic(owner)) return;

    RECT o{};
    RECT d{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetWindowRect(owner, &o) || !GetWindowRect(dialog, &d) ||
        !GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi)) {
        return;
    }
    const RECT& work = mi.rcWork;
    const LONG  w    = d.right - d.left;
    const LONG  h    = d.bottom - d.top;
    const LONG  x = (std::max)(work.left,
                               (std::min)(o.left + (o.right - o.left - w) / 2, work.right - w));
    const LONG  y = (std::max)(work.top,
                               (std::min)(o.top + (o.bottom - o.top - h) / 2, work.bottom - h));
    SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

}  // namespace litepdf::ui::detail
