#include "core/ViewPrefs.hpp"

#include <windows.h>

namespace litepdf::core {

namespace {
constexpr wchar_t kContinuousScrollValue[] = L"ContinuousScroll";
constexpr wchar_t kTwoPageContinuousValue[] = L"TwoPageContinuous";

// A REG_DWORD as a flag; `fallback` when it is missing or of another type.
bool read_flag(HKEY hkey, const wchar_t* name, bool fallback) {
    DWORD value = 0;
    DWORD type = 0;
    DWORD cb = sizeof(value);
    const LONG rc = RegQueryValueExW(hkey, name, nullptr, &type,
                                     reinterpret_cast<BYTE*>(&value), &cb);
    if (rc != ERROR_SUCCESS || type != REG_DWORD || cb != sizeof(value)) return fallback;
    return value != 0;
}

bool write_flag(HKEY hkey, const wchar_t* name, bool on) {
    const DWORD value = on ? 1 : 0;
    return RegSetValueExW(hkey, name, 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value),
                          sizeof(value)) == ERROR_SUCCESS;
}
}  // namespace

ViewPrefs::ViewPrefs(const wchar_t* registry_subkey)
    : registry_subkey_(registry_subkey) {}

void ViewPrefs::load() {
    continuous_scroll_ = kContinuousScrollDefault;
    two_page_continuous_ = kTwoPageContinuousDefault;

    HKEY hkey = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, registry_subkey_.c_str(),
                            0, KEY_READ, &hkey);
    if (rc != ERROR_SUCCESS) return;  // key doesn't exist yet -> defaults

    continuous_scroll_ = read_flag(hkey, kContinuousScrollValue, kContinuousScrollDefault);
    two_page_continuous_ =
        read_flag(hkey, kTwoPageContinuousValue, kTwoPageContinuousDefault);
    RegCloseKey(hkey);
}

bool ViewPrefs::save() const {
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, registry_subkey_.c_str(),
                              0, nullptr, REG_OPTION_NON_VOLATILE,
                              KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return false;

    // Both are attempted: a failed write of one does not cost the other.
    const bool scroll_ok   = write_flag(hkey, kContinuousScrollValue, continuous_scroll_);
    const bool two_page_ok = write_flag(hkey, kTwoPageContinuousValue, two_page_continuous_);
    RegCloseKey(hkey);
    return scroll_ok && two_page_ok;
}

}  // namespace litepdf::core
