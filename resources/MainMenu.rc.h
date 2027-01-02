#pragma once
#define IDM_MAIN_MENU    1

#define IDM_FILE_OPEN    40001
#define IDM_FILE_EXIT    40002
#define IDM_HELP_ABOUT   40003

#define IDM_ZOOM_IN      40010
#define IDM_ZOOM_OUT     40011
#define IDM_ZOOM_FIT_WIDTH 40012   // Ctrl+0 (#254: was IDM_ZOOM_RESET, "Reset Zoom")

#define IDM_VIEW_OUTLINE 40013

// MRU dynamic separator: inserted between MRU entries and Exit when MRU
// is non-empty. Sits in the gap between IDM_VIEW_OUTLINE (40013) and the
// IDM_MRU_* range (40020+) so it has a stable, command-by-ID handle.
#define IDM_MRU_SEPARATOR 40019

// MRU menu items: contiguous range 40020-40029
#define IDM_MRU_1        40020
#define IDM_MRU_2        40021
#define IDM_MRU_3        40022
#define IDM_MRU_4        40023
#define IDM_MRU_5        40024
#define IDM_MRU_6        40025
#define IDM_MRU_7        40026
#define IDM_MRU_8        40027
#define IDM_MRU_9        40028
#define IDM_MRU_10       40029

// Phase 5: tab management. Added as accelerators only — not in the File menu
// popup, to keep the empty-MRU layout from Phase 4 unchanged.
#define IDM_TAB_CLOSE    40030   // Ctrl+W
#define IDM_TAB_NEXT     40031   // Ctrl+Tab
#define IDM_TAB_PREV     40032   // Ctrl+Shift+Tab
// Ctrl+1..9 jump to tab 1..9 (range 40033-40041, 1-indexed in user UI).
#define IDM_TAB_GOTO_1   40033
#define IDM_TAB_GOTO_2   40034
#define IDM_TAB_GOTO_3   40035
#define IDM_TAB_GOTO_4   40036
#define IDM_TAB_GOTO_5   40037
#define IDM_TAB_GOTO_6   40038
#define IDM_TAB_GOTO_7   40039
#define IDM_TAB_GOTO_8   40040
#define IDM_TAB_GOTO_9   40041

// Phase 6: in-doc and cross-tab search. Keyboard-only, not in any menu popup
// (the floating find bar and docked results panel each have their own UI).
#define IDM_FIND              40042   // Ctrl+F
#define IDM_FIND_NEXT         40043   // F3
#define IDM_FIND_PREV         40044   // Shift+F3
#define IDM_CROSS_TAB_FIND    40045   // Ctrl+Shift+F
#define IDM_TOGGLE_RESULTS    40046   // F6
#define IDM_FIND_CLOSE        40047   // ESC when find bar focused (fallback accel)

// Next free ID: 40048. Reserve 40048-40059 for future search commands
// (e.g., IDM_FIND_ALL_HIGHLIGHT, IDM_FIND_CASE_TOGGLE, IDM_FIND_REGEX).

// Phase 7: thumbnail pane.
#define IDM_VIEW_THUMBS 40060   // F4

// Phase 8: Tier 3 completion.
#define IDM_VIEW_INVERT      40061   // Ctrl+Shift+I
#define IDM_VIEW_DUAL_PAGE   40062   // Ctrl+Shift+D

// Phase 8.5: Print support.
#define IDM_FILE_PRINT       40063   // Ctrl+P

// #59: status bar toggle. Takes the first id of the old 40064-40070 reservation.
#define IDM_VIEW_STATUS_BAR  40064   // View > Status Bar (no accelerator)

// #48: go-to-page accelerator. Takes the next id of the same reservation.
#define IDM_VIEW_GOTO_PAGE   40065   // Ctrl+G

// #55: continuous scroll. The next id of the same reservation.
#define IDM_VIEW_CONTINUOUS  40066   // View > Continuous Scroll (no accelerator)

// #53: view rotation. The next two ids of the same reservation.
#define IDM_VIEW_ROTATE_CW   40067   // Ctrl+Shift+=
#define IDM_VIEW_ROTATE_CCW  40068   // Ctrl+Shift+-

// #54: full screen. The first id of the 40069-40070 reservation.
#define IDM_VIEW_FULL_SCREEN 40069   // F11

// #254: fit page. The last id of the Phase 8.x reservation, which is now used up.
#define IDM_ZOOM_FIT_PAGE    40070   // Ctrl+\ (#254)

// #52: text selection. A fresh block, outside the Phase 8.x reservation (40061-40070).
#define IDM_EDIT_COPY        40071   // Ctrl+C
#define IDM_EDIT_SELECT_ALL  40072   // Ctrl+A

// #276: right-to-left two-page view. The next id after that block.
#define IDM_VIEW_RIGHT_TO_LEFT 40073 // View > Right to Left (no accelerator)

// Phase 9: app and document icon resource IDs.
// IDM_* (menu commands) live in 40000+; IDI_* (icons) live in 100+.
// Numeric IDs match the reservation in litepdf.rc.in since Phase 0 bootstrap;
// do NOT renumber — Phase 10 installer references IDI_PDFDOC by numeric
// value (-102) in the DefaultIcon registry key.
#define IDI_APPICON 101
#define IDI_PDFDOC  102
