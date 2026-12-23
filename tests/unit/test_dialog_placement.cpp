// #268: the app's dialogs open centred on the window that owns them, kept inside
// its monitor's work area. Real dialogs on a real (hidden) owner window; the
// modal ones are measured and cancelled by a timer that their own loop dispatches.

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

#include <windows.h>
#include <commctrl.h>

#include "printing/PrintAbortFlag.hpp"
#include "printing/PrintProgressDlg.hpp"
#include "ui/CopyProgressDlg.hpp"
#include "ui/PasswordDialog.hpp"

namespace {

// A borderless popup, so any size is allowed and its rect is exactly the one asked for.
struct Owner {
    HWND hwnd;
    explicit Owner(const RECT& r)
        : hwnd(CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, r.left, r.top,
                               r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr)) {
        REQUIRE(hwnd != nullptr);
        const INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS};
        InitCommonControlsEx(&icc);
    }
    ~Owner() { DestroyWindow(hwnd); }
    Owner(const Owner&)            = delete;
    Owner& operator=(const Owner&) = delete;
};

RECT primary_work_area() {
    RECT work{};
    REQUIRE(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0));
    return work;
}

// Centred a third of the way across and down the primary work area: well off the
// monitor's own centre, and scaled with the work area so that every dialog fits
// around the owner's centre on a small one too.
RECT off_centre_owner() {
    const RECT work = primary_work_area();
    const LONG w = work.right - work.left;
    const LONG h = work.bottom - work.top;
    return {work.left + w / 12, work.top + h / 12,
            work.left + w / 12 + w / 2, work.top + h / 12 + h / 2};
}

HWND dialog_of(HWND owner) {
    struct Search { HWND owner; HWND found; } s{owner, nullptr};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM lp) -> BOOL {
        auto* search = reinterpret_cast<Search*>(lp);
        if (GetWindow(h, GW_OWNER) != search->owner) return TRUE;
        wchar_t cls[16]{};
        GetClassNameW(h, cls, 16);
        if (lstrcmpW(cls, L"#32770") != 0) return TRUE;
        search->found = h;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&s));
    return s.found;
}

RECT dialog_rect(HWND owner) {
    HWND dlg = dialog_of(owner);
    REQUIRE(dlg != nullptr);
    RECT r{};
    REQUIRE(GetWindowRect(dlg, &r));
    return r;
}

RECT g_modal_rect{};

void CALLBACK measure_and_cancel(HWND owner, UINT, UINT_PTR id, DWORD) {
    HWND dlg = dialog_of(owner);
    if (!dlg) return;
    KillTimer(owner, id);
    GetWindowRect(dlg, &g_modal_rect);
    PostMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
}

template <class ShowModal>
RECT modal_rect(HWND owner, ShowModal show) {
    g_modal_rect = {};
    REQUIRE(SetTimer(owner, 1, 10, &measure_and_cancel) != 0);
    show();
    REQUIRE_FALSE(IsRectEmpty(&g_modal_rect));
    return g_modal_rect;
}

void check_centred_on(const RECT& dlg, const RECT& owner) {
    // Doubled centres, so an odd size costs at most 1 per axis.
    CHECK(std::abs((dlg.left + dlg.right) - (owner.left + owner.right)) <= 1);
    CHECK(std::abs((dlg.top + dlg.bottom) - (owner.top + owner.bottom)) <= 1);
}

}  // namespace

TEST_CASE("DialogPlacement copy progress is centred on its owner", "[ui][dialog]") {
    const RECT at = off_centre_owner();
    Owner owner(at);
    litepdf::ui::CopyProgressDlg dlg(owner.hwnd, WM_APP, 1);
    REQUIRE(dlg.is_valid());
    check_centred_on(dialog_rect(owner.hwnd), at);
}

TEST_CASE("DialogPlacement print progress is centred on its owner", "[ui][dialog]") {
    const RECT at = off_centre_owner();
    Owner owner(at);
    litepdf::printing::PrintAbortFlag abort;
    litepdf::printing::PrintProgressDlg dlg(owner.hwnd, abort, 3);
    REQUIRE(dlg.is_valid());
    check_centred_on(dialog_rect(owner.hwnd), at);
}

TEST_CASE("DialogPlacement print scale is centred on its owner", "[ui][dialog]") {
    const RECT at = off_centre_owner();
    Owner owner(at);
    check_centred_on(modal_rect(owner.hwnd, [&] {
        CHECK_FALSE(litepdf::printing::PrintProgressDlg::show_config(owner.hwnd).has_value());
    }), at);
}

TEST_CASE("DialogPlacement password prompt is centred on its owner", "[ui][dialog]") {
    const RECT at = off_centre_owner();
    Owner owner(at);
    check_centred_on(modal_rect(owner.hwnd, [&] {
        CHECK_FALSE(litepdf::ui::PasswordDialog::prompt(owner.hwnd, L"a.pdf", L"").has_value());
    }), at);
}

TEST_CASE("DialogPlacement stays inside the work area", "[ui][dialog]") {
    // Flush to within 1: this process is not DPI aware, so a fractional display
    // scale can round a rect by one.
    const RECT work = primary_work_area();

    SECTION("bottom right corner") {
        // Smaller than the dialog and flush with the corner, so centring alone would
        // push the dialog past both edges.
        Owner owner({work.right - 60, work.bottom - 30, work.right, work.bottom});
        litepdf::ui::CopyProgressDlg dlg(owner.hwnd, WM_APP, 1);
        const RECT r = dialog_rect(owner.hwnd);
        CHECK(std::abs(r.right - work.right) <= 1);
        CHECK(std::abs(r.bottom - work.bottom) <= 1);
    }
    SECTION("top left corner") {
        Owner owner({work.left, work.top, work.left + 60, work.top + 30});
        litepdf::ui::CopyProgressDlg dlg(owner.hwnd, WM_APP, 1);
        const RECT r = dialog_rect(owner.hwnd);
        CHECK(std::abs(r.left - work.left) <= 1);
        CHECK(std::abs(r.top - work.top) <= 1);
    }
}

TEST_CASE("DialogPlacement minimised owner leaves the dialog centred on the monitor",
          "[ui][dialog]") {
    // A minimised window's rect is a parking place off the desktop; centring on it
    // would clamp the dialog into a corner. The owner can be minimised in the 400 ms
    // before the copy progress window opens.
    const RECT work = primary_work_area();
    Owner owner(off_centre_owner());
    ShowWindow(owner.hwnd, SW_SHOWMINNOACTIVE);
    REQUIRE(IsIconic(owner.hwnd));
    litepdf::ui::CopyProgressDlg dlg(owner.hwnd, WM_APP, 1);
    check_centred_on(dialog_rect(owner.hwnd), work);
}
