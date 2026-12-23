#include "ui/Clipboard.hpp"

#include "ui/detail/ClipboardText.hpp"

#include <cstddef>
#include <cstring>
#include <new>
#include <string>

namespace litepdf::ui {

namespace {

// Every path past a successful OpenClipboard must reach CloseClipboard. A
// clipboard left open stays held for the rest of the process's life and breaks
// copy and paste in every other application. A guard, not a sequence of early
// returns that each have to remember.
class ClipboardSession {
public:
    explicit ClipboardSession(HWND owner) noexcept
        : open_(OpenClipboard(owner) != FALSE) {}
    ~ClipboardSession() {
        if (open_) CloseClipboard();
    }
    ClipboardSession(const ClipboardSession&)            = delete;
    ClipboardSession& operator=(const ClipboardSession&) = delete;

    bool is_open() const noexcept { return open_; }

private:
    bool open_;
};

}  // namespace

ClipboardWrite write_clipboard_text(HWND owner, std::string_view utf8) noexcept {
    if (utf8.empty()) return ClipboardWrite::Empty;
    std::wstring wide;
    try {
        wide = utf8_to_utf16(utf8);
    } catch (const std::bad_alloc&) {
        return ClipboardWrite::NoMemory;
    }
    if (wide.empty()) return ClipboardWrite::NoMemory;   // a conversion that produced nothing

    // Build the handle BEFORE opening the clipboard, so it is held open for as
    // short a time as possible.
    const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!h) return ClipboardWrite::NoMemory;
    auto* dst = static_cast<wchar_t*>(GlobalLock(h));
    if (!dst) {
        GlobalFree(h);
        return ClipboardWrite::NoMemory;
    }
    std::memcpy(dst, wide.c_str(), bytes);   // c_str() includes the terminator
    GlobalUnlock(h);

    // One transient lock by another process must not fail a copy that now shows a box on
    // failure (plan ruling 7): up to 5 opens, 20 ms apart.
    constexpr int kAttempts = 5;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        if (attempt > 0) Sleep(20);
        ClipboardSession clip(owner);
        if (!clip.is_open()) continue;
        if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, h)) {
            GlobalFree(h);   // the call failed, so we still own the handle
            return ClipboardWrite::Unavailable;
        }
        return ClipboardWrite::Written;   // the system owns `h` now -- never free it
    }
    GlobalFree(h);
    return ClipboardWrite::Unavailable;
}

}  // namespace litepdf::ui
