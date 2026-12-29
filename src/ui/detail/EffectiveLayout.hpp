#pragma once

// #55: which layout a tab shows (spec 7.3) and what each kick_render reason does
// in the strip (spec 3.4), as two small pure tables. No Win32, no MuPDF:
// MainWindow (PR 2) feeds effective_layout the tab's state and consults
// strip_kick_actions only when the tab's layout is the strip.

#include <cstddef>
#include <filesystem>

namespace litepdf::ui {

enum class LayoutKind { PagedSingle, PagedSpread, Strip };

// (#167) A layout and its column count: only the strip has two columns.
struct EffectiveLayout {
    LayoutKind kind;
    int columns;

    friend constexpr bool operator==(const EffectiveLayout& a, const EffectiveLayout& b) noexcept {
        return a.kind == b.kind && a.columns == b.columns;
    }
    friend constexpr bool operator!=(const EffectiveLayout& a, const EffectiveLayout& b) noexcept {
        return !(a == b);
    }
};

// (#167, spec 4.5 D5) The L1 entry cap per layout: a two-column strip shows
// up to twice the pages. The one-column value is DocumentView's default
// (static_assert in test_document_view_l1_limits.cpp; this header stays free
// of Win32 and MuPDF, so it does not include DocumentView.hpp).
inline constexpr std::size_t kTwoColumnL1Capacity = 10;
inline constexpr std::size_t kOneColumnL1Capacity = 5;

inline std::size_t l1_capacity_for(const EffectiveLayout& e) noexcept {
    return e.kind == LayoutKind::Strip && e.columns == 2 ? kTwoColumnL1Capacity
                                                          : kOneColumnL1Capacity;
}

// (#167 spec 4.1) Two-page view and continuous scroll are independent: a spread
// tab reads its own preference, and the strip then has two columns. Either strip
// needs a document format that passed the sizing gate (spec 4.4). No view (no
// document, or a tab that failed to open) is always paged.
inline EffectiveLayout effective_layout(bool has_view, bool spread, bool pref_continuous,
                                        bool pref_two_page_continuous,
                                        bool format_ok) noexcept {
    if (!has_view) return {LayoutKind::PagedSingle, 1};
    if (spread) {
        if (pref_two_page_continuous && format_ok) return {LayoutKind::Strip, 2};
        return {LayoutKind::PagedSpread, 1};
    }
    if (pref_continuous && format_ok) return {LayoutKind::Strip, 1};
    return {LayoutKind::PagedSingle, 1};
}

// spec 7.3: the View > Continuous scroll menu item. Enabled when the tab has a
// view and its format passed the sizing gate; checked from the preference of the
// view the tab is in, two-page or single (#167 spec 4.1), so it stays checked (and
// greyed) in a tab that cannot show the strip.
struct ContinuousMenuState {
    bool enabled = false;
    bool checked = false;
};

inline ContinuousMenuState continuous_menu_state(bool has_view, bool format_ok,
                                                 bool spread, bool pref_continuous,
                                                 bool pref_two_page_continuous) noexcept {
    return {has_view && format_ok, spread ? pref_two_page_continuous : pref_continuous};
}

// True when `ext` (a path's extension().native(), dot included) equals `want`
// ignoring ASCII case; `want` is lower-case ASCII.
inline bool extension_is(const std::filesystem::path::string_type& ext, const char* want) {
    std::size_t i = 0;
    for (; want[i] != '\0'; ++i) {
        if (i >= ext.size()) return false;
        const auto c = ext[i];
        const auto lower = (c >= 'A' && c <= 'Z') ? static_cast<decltype(c)>(c - 'A' + 'a') : c;
        if (lower != static_cast<decltype(c)>(want[i])) return false;
    }
    return i == ext.size();
}

// The formats whose page sizes were measured cheap enough for the strip (spec 4.4,
// 7.3), by case-insensitive extension, and a document with at least one page.
// CBZ passes since #176: a page is sized from its image header, read ahead for
// all pages at once (docs/superpowers/specs/2026-10-25-cbz-header-sizing-176-design.md).
// FB2 passes since #169: the book is laid out by the page count Document::open
// takes, so sizing its pages afterwards reads nothing.
// XPS passes since #227: a page is sized from the root of its FixedPage part, its zip entry
// found through a directory bound to MuPDF's
// (docs/superpowers/specs/2026-11-26-xps-header-sizing-227-design.md).
// OpenXPS (.oxps) passes since #246: the same XPS reader and sizer; a 1,004-page
// file from Microsoft XPS Document Writer sized in 27-31 ms cold (MuPDF 1.27.2
// and 1.28.7 builds).
inline bool strip_format_ok(const std::filesystem::path& source, int page_count) {
    if (page_count < 1) return false;
    const std::filesystem::path::string_type ext = source.extension().native();
    return extension_is(ext, ".pdf") || extension_is(ext, ".epub") ||
           extension_is(ext, ".cbz") || extension_is(ext, ".fb2") || extension_is(ext, ".svg") ||
           extension_is(ext, ".xps") || extension_is(ext, ".oxps");
}

// #229 (#235): a file named .fb2 gets one render worker instead of
// RenderEngine::kDefaultWorkers. This decides only the worker count of a view
// that does not share its document: an FB2 that MuPDF opened as FB2 is shared
// and gets one worker from make_document_view whatever its name
// (Document::is_fb2, ui/detail/MakeDocumentView.hpp). What is left for this
// rule is a file of another format named .fb2, which opens as that format,
// keeps documents of its own and only renders more slowly. By extension, the
// same rule as strip_format_ok.
inline bool one_render_worker(const std::filesystem::path& source) {
    return extension_is(source.extension().native(), ".fb2");
}

enum class KickReason {
    Layout,
    Zoom,
    Navigate,
    TabSwitch,
    Restore,
    Restyle,
    Spread,
    Rotate,
};

// What a kick does when the tab's layout is the strip. Callers in a paged layout
// never consult it. reschedule is true for every reason.
struct StripKickActions {
    bool refit = false;
    bool refresh_readout = false;
    bool restore_tab_position = false;
    bool relayout = false;
    bool restyle = false;
    bool reschedule = true;
};

inline StripKickActions strip_kick_actions(KickReason r) noexcept {
    StripKickActions a;
    switch (r) {
        case KickReason::Layout:
            a.refit = true;
            a.refresh_readout = true;
            a.relayout = true;
            break;
        case KickReason::Zoom:
            a.refresh_readout = true;
            a.relayout = true;
            break;
        case KickReason::Navigate:
            break;
        case KickReason::TabSwitch:
            a.refit = true;
            a.refresh_readout = true;
            a.restore_tab_position = true;
            a.relayout = true;
            break;
        case KickReason::Restore:
            // The caller navigates to the saved page.
            a.refit = true;
            a.refresh_readout = true;
            a.relayout = true;
            break;
        case KickReason::Restyle:
            a.restyle = true;
            break;
        case KickReason::Spread:
            // A within-tab layout switch by the Two-Page or Continuous Scroll menu
            // item, into the strip or between its one and two columns (either can
            // also leave the strip, which is the paged branch). apply_effective_layout has
            // already applied the 7.3 carry; restoring the tab's stored position
            // would overwrite it.
            a.refit = true;
            a.refresh_readout = true;
            a.relayout = true;
            break;
        case KickReason::Rotate:
            // (#53) PdfCanvas::rotate has already reset the strip's layout, so
            // strip_kick's built_here branch builds it from the turned page sizes
            // at the refitted zoom and navigates to the view's current page.
            a.refit = true;
            a.refresh_readout = true;
            a.relayout = true;
            break;
    }
    return a;
}

// Switching to the tab that is already current is not a tab switch: it only
// reschedules.
inline KickReason tab_switch_reason(int new_index, int old_index) noexcept {
    return new_index == old_index ? KickReason::Navigate : KickReason::TabSwitch;
}

}  // namespace litepdf::ui
