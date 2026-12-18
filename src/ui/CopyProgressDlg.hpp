#pragma once
// src/ui/CopyProgressDlg.hpp -- #258 PR 2/2
// Modeless "Copying page X of Y" dialog with a progress bar and a Cancel button,
// shown when a whole-document Copy waits for background text extraction.
// MainWindow owns it. The owner's enable state and focus are MainWindow's business,
// not the dialog's (spec section 3.5: the owner is already disabled).

#include <cstdint>
#include <windows.h>

namespace litepdf::ui {

class CopyProgressDlg {
public:
    // Modeless, owned by `owner`, shown at once (SW_SHOWNORMAL). is_valid() is false when
    // CreateDialogIndirectParamW failed. Cancel, Esc (IDCANCEL via IsDialogMessageW) and the
    // close box post `cancel_msg` with wParam = serial to the owner; nothing else.
    CopyProgressDlg(HWND owner, UINT cancel_msg, std::uint32_t serial);
    ~CopyProgressDlg();  // DestroyWindow; never touches the owner
    CopyProgressDlg(const CopyProgressDlg&)            = delete;
    CopyProgressDlg& operator=(const CopyProgressDlg&) = delete;

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] bool is_valid() const noexcept { return hwnd_ != nullptr; }

    // Title "Copying page <landed> of <total>"; the bar's range is [0, total], position landed.
    void set_progress(int landed, int total);

    // Internal accessors for the dialog procedure.
    [[nodiscard]] HWND          owner() const noexcept { return owner_; }
    [[nodiscard]] UINT          cancel_msg() const noexcept { return cancel_msg_; }
    [[nodiscard]] std::uint32_t serial() const noexcept { return serial_; }

private:
    HWND          hwnd_       = nullptr;
    HWND          owner_      = nullptr;
    UINT          cancel_msg_ = 0;
    std::uint32_t serial_     = 0;
};

} // namespace litepdf::ui
