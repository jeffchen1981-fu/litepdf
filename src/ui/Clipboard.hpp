#pragma once

// #52: write text to the Windows clipboard.

#include <windows.h>

#include <string_view>

namespace litepdf::ui {

enum class ClipboardWrite {
    Written,      // the clipboard now holds the text
    Empty,        // empty text: nothing touched
    NoMemory,     // the UTF-16 conversion or the global allocation failed
    Unavailable,  // the clipboard could not be opened, emptied or set
};

// Replace the clipboard contents with `utf8` as CF_UNICODETEXT.
//
// Empty text touches nothing -- opening and emptying the clipboard to write
// nothing would destroy whatever the user had there. A clipboard held by another
// process (Explorer, Office -- usually transient) is retried briefly (up to 5
// opens, 20 ms apart), then reported as Unavailable: a failure is no longer
// silent, and the caller shows a box (#258 D13). Never throws.
ClipboardWrite write_clipboard_text(HWND owner, std::string_view utf8) noexcept;

}  // namespace litepdf::ui
