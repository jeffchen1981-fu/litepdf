#pragma once

// core::ViewPrefs — view preferences backed by the Windows registry under
// HKCU. Headless and unit-testable: the constructor accepts a registry
// sub-key path so tests can use a disposable key (same shape as MruList).
//
// Usage:
//   ViewPrefs prefs;     // uses default key SOFTWARE\LitePDF\Settings
//   prefs.load();        // read from registry; missing/invalid -> defaults
//   prefs.set_continuous_scroll(true);
//   prefs.save();        // write back
//
// Values:
//   ContinuousScroll (REG_DWORD)   for a tab that is not in two-page view:
//                                  0 = single page, non-zero = strip;
//                                  missing = strip (#55).
//   TwoPageContinuous (REG_DWORD)  the same choice for a tab in two-page view:
//                                  non-zero = two-column strip;
//                                  missing = paged spread (#167).

#include <string>

namespace litepdf::core {

class ViewPrefs {
public:
    static constexpr wchar_t kDefaultKey[] = L"SOFTWARE\\LitePDF\\Settings";
    static constexpr bool kContinuousScrollDefault = true;
    static constexpr bool kTwoPageContinuousDefault = false;

    explicit ViewPrefs(const wchar_t* registry_subkey = kDefaultKey);

    // Read values from the registry. A missing key, missing value or value
    // of the wrong type leaves the default in place.
    void load();

    // Write values to the registry. Returns false if the key could not be
    // created or a value write failed.
    bool save() const;

    bool continuous_scroll() const noexcept { return continuous_scroll_; }
    void set_continuous_scroll(bool on) noexcept { continuous_scroll_ = on; }

    bool two_page_continuous() const noexcept { return two_page_continuous_; }
    void set_two_page_continuous(bool on) noexcept { two_page_continuous_ = on; }

private:
    std::wstring registry_subkey_;
    bool continuous_scroll_ = kContinuousScrollDefault;
    bool two_page_continuous_ = kTwoPageContinuousDefault;
};

}  // namespace litepdf::core
