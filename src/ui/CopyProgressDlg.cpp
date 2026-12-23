// src/ui/CopyProgressDlg.cpp -- #258 PR 2/2
#include "ui/CopyProgressDlg.hpp"
#include "ui/detail/CenterOnOwner.hpp"

#include <commctrl.h>
#include <cstdio>
#include <string>
#include <vector>

namespace litepdf::ui {

namespace {

// ------------- DLGTEMPLATE byte-emit helpers (mirror PrintProgressDlg) --

void align_to_dword(std::vector<uint8_t>& v) {
    while ((v.size() % 4) != 0) v.push_back(0);
}

void emit_wstring(std::vector<uint8_t>& v, const std::wstring& s) {
    const auto* p = reinterpret_cast<const uint8_t*>(s.c_str());
    v.insert(v.end(), p, p + (s.size() + 1) * sizeof(wchar_t));
}

void emit_word(std::vector<uint8_t>& v, WORD w) {
    v.insert(v.end(),
             reinterpret_cast<const uint8_t*>(&w),
             reinterpret_cast<const uint8_t*>(&w) + sizeof(WORD));
}

void emit_bytes(std::vector<uint8_t>& v, const void* src, std::size_t n) {
    const auto* p = static_cast<const uint8_t*>(src);
    v.insert(v.end(), p, p + n);
}

constexpr WORD kProgressId = 3001;

// 190 x 50 DLU: a progress bar and a Cancel button.
std::vector<uint8_t> build_template() {
    std::vector<uint8_t> out;
    out.reserve(256);

    DLGTEMPLATE hdr{};
    hdr.style = DS_MODALFRAME | DS_CENTER | DS_SETFONT |
                WS_POPUP | WS_CAPTION | WS_SYSMENU;
    hdr.dwExtendedStyle = 0;
    hdr.cdit = 2;  // progress bar + Cancel button
    hdr.x = 0; hdr.y = 0;
    hdr.cx = 190; hdr.cy = 50;
    emit_bytes(out, &hdr, sizeof(hdr));

    emit_word(out, 0x0000);  // no menu
    emit_word(out, 0x0000);  // default windowClass
    emit_wstring(out, std::wstring(L"Copying"));
    emit_word(out, 9);                          // DS_SETFONT pointsize
    emit_wstring(out, std::wstring(L"Segoe UI"));

    // Item 0: progress bar (class by name).
    {
        align_to_dword(out);
        DLGITEMTEMPLATE item{};
        item.style = WS_CHILD | WS_VISIBLE;
        item.x = 10; item.y = 10; item.cx = 170; item.cy = 10;
        item.id = kProgressId;
        emit_bytes(out, &item, sizeof(item));
        emit_wstring(out, std::wstring(PROGRESS_CLASSW));
        emit_wstring(out, std::wstring{});
        emit_word(out, 0x0000);
    }

    // Item 1: Cancel button.
    {
        align_to_dword(out);
        DLGITEMTEMPLATE item{};
        item.style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON;
        item.x = 70; item.y = 28; item.cx = 50; item.cy = 14;
        item.id = IDCANCEL;
        emit_bytes(out, &item, sizeof(item));
        emit_word(out, 0xFFFF); emit_word(out, 0x0080);  // BUTTON
        emit_wstring(out, std::wstring(L"Cancel"));
        emit_word(out, 0x0000);
    }

    return out;
}

INT_PTR CALLBACK dialog_proc(HWND hDlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<CopyProgressDlg*>(GetWindowLongPtrW(hDlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG:
            SetWindowLongPtrW(hDlg, DWLP_USER, lp);  // lp is `this`
            detail::center_on_owner(hDlg);
            return TRUE;

        case WM_COMMAND:
            if (LOWORD(wp) == IDCANCEL) {
                // Button click, or Esc through IsDialogMessageW. Only tell the owner;
                // the owner decides what cancelling means and destroys us.
                if (self) {
                    PostMessageW(self->owner(), self->cancel_msg(),
                                 static_cast<WPARAM>(self->serial()), 0);
                }
                return TRUE;
            }
            break;

        case WM_CLOSE:  // the close box is Cancel
            if (self) {
                PostMessageW(self->owner(), self->cancel_msg(),
                             static_cast<WPARAM>(self->serial()), 0);
            }
            return TRUE;
    }
    return FALSE;
}

} // anonymous namespace

CopyProgressDlg::CopyProgressDlg(HWND owner, UINT cancel_msg, std::uint32_t serial)
    : owner_(owner), cancel_msg_(cancel_msg), serial_(serial)
{
    auto tmpl = build_template();
    hwnd_ = CreateDialogIndirectParamW(
        GetModuleHandleW(nullptr),
        reinterpret_cast<DLGTEMPLATE*>(tmpl.data()),
        owner,
        dialog_proc,
        reinterpret_cast<LPARAM>(this));
    if (hwnd_) ShowWindow(hwnd_, SW_SHOWNORMAL);
}

CopyProgressDlg::~CopyProgressDlg() {
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

void CopyProgressDlg::set_progress(int landed, int total) {
    if (!hwnd_) return;
    wchar_t buf[64];
    swprintf_s(buf, L"Copying page %d of %d", landed, total);
    SetWindowTextW(hwnd_, buf);
    HWND bar = GetDlgItem(hwnd_, kProgressId);
    if (bar) {
        SendMessageW(bar, PBM_SETRANGE32, 0, static_cast<LPARAM>(total));
        SendMessageW(bar, PBM_SETPOS, static_cast<WPARAM>(landed), 0);
    }
}

} // namespace litepdf::ui
