include(FetchContent)

# Catch2 must use the same CRT as the rest of LitePDF (static /MT[d]).
# Without this, Catch2 builds with default /MD and the test exe gets
# LNK2019 unresolved externals (nextafter, _time64, _gmtime64_s).
# CMP0091 (NEW) plus this policy variable propagates MSVC_RUNTIME_LIBRARY
# into FetchContent subprojects.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "" FORCE)

FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.4
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(litepdf_unit_tests
    unit/test_smoke.cpp
)

target_sources(litepdf_unit_tests PRIVATE
    unit/test_document_open.cpp
    unit/test_document_pages.cpp
    unit/test_document_page_size.cpp    # #165
    unit/test_chapter_pages.cpp         # #230
    unit/test_chapter_copies.cpp        # #232
    unit/test_chapter_copies_cost.cpp   # #232 cost oracles
    unit/test_mupdf_outline_patch.cpp   # #229
    unit/test_cbz_page_sizer.cpp        # #176
    unit/test_xps_page_sizer.cpp        # #227
    unit/test_openxps.cpp                # #246
    unit/test_zip_read_ahead.cpp        # #176
    unit/test_document_page_count.cpp   # #119
    unit/test_document_text.cpp
    unit/test_document_password.cpp
    unit/test_document_outline.cpp
    unit/test_document_formats.cpp
    unit/test_document_clone_context.cpp
    unit/test_document_accessors.cpp
    unit/test_document_unicode_path.cpp
    unit/test_document_search.cpp   # Phase 6 Task 3
    unit/test_page_hits_cookie.cpp  # #130 lock-free page_hits helper + cookie
    unit/test_hit_snippet.cpp       # #272 result snippet text
    unit/test_document_error_state.cpp  # #146 caught MuPDF errors marked handled
    unit/test_render_engine_lifecycle.cpp
    unit/test_render_engine_submit.cpp
    unit/test_render_engine_priority.cpp
    unit/test_render_engine_cancel.cpp
    unit/test_render_engine_output.cpp
    unit/test_page_cache_l1.cpp
    unit/test_page_cache_l2.cpp
    unit/test_page_cache_peek.cpp   # Phase 6 Task 1
    unit/test_prefetch_plan.cpp     # #49 L1 byte budget prefetch policy
    unit/test_render_engine_cache.cpp
    unit/test_render_stress.cpp
    unit/test_document_view.cpp
    unit/test_make_document_view.cpp  # #229 one render worker for FB2
    unit/test_mru_list.cpp
    unit/test_tab_list.cpp
    unit/test_search_dispatcher.cpp  # Phase 6 Task 4
    unit/test_search_session.cpp     # Phase 6 Task 5
    unit/test_cross_tab_search.cpp   # Phase 6 Task 11
    unit/test_crosstab_ctrlw_race.cpp  # Phase 6 ship-gate repro
    unit/test_splitter_math.cpp      # Phase 7 Task 4a
    unit/test_vertical_splitter.cpp  # Phase 7 Task 4b
    unit/test_thumbnail_model.cpp      # Phase 7 Task 1
    unit/test_thumb_cache.cpp          # Phase 7 Task 2
    unit/test_thumbnail_renderer.cpp   # Phase 7 Task 3
    unit/test_password_dialog.cpp      # Phase 8 Task 1
    unit/test_password_retry.cpp       # Phase 8 Task 1
    unit/test_render_engine_invert.cpp # Phase 8 Task 3
    unit/test_render_engine_password.cpp # #126
    unit/test_dual_page_layout.cpp     # Phase 8 Task 4
    unit/test_viewport_math.cpp        # PR-A1 Task 1
    unit/test_zoom_math.cpp            # PR-A1 Task 2
    unit/test_print_geometry.cpp       # Phase 8.5 Task 1
    unit/test_print_range_parser.cpp   # Phase 8.5 Task 2
    unit/test_print_abort_flag.cpp     # Phase 8.5 Task 3
    unit/test_cli_render_teardown.cpp  # CLI --render teardown UAF regression
    unit/test_cli_bench_teardown.cpp   # CLI --benchmark iteration teardown + contract
    unit/test_cold_start_math.cpp      # Phase 11.5 Task 1
    unit/test_app_paths.cpp            # Phase 12 Task 1
    unit/test_session_state.cpp        # Phase 12 Task 2
    unit/test_session_store.cpp        # Phase 12 Task 4
    unit/test_run_guard.cpp            # Phase 12 Task 6
    unit/test_search_query.cpp         # search-upgrade Task 1
    unit/test_generation_abort.cpp     # per-generation search abort token
    unit/test_system_fonts.cpp         # cjk-system-font-loader Task 1
    unit/test_cjk_extract_liveness.cpp  # cjk-system-font-loader Task 5
    unit/test_completion_math.cpp      # PR-A2 Task 1
    unit/test_full_screen_math.cpp     # #54 Task 1
    unit/test_thumb_requests.cpp       # #117 stale cancel notices
    unit/test_page_anchor.cpp          # PR-A2 Task 2
    unit/test_scroll_math.cpp          # PR-A2 Task 7
    unit/test_status_bar_math.cpp      # PR-B Task 1
    unit/test_theme_colors.cpp         # #83 / #86 High Contrast palettes
    unit/test_escrow_context.cpp       # #61 escrow lock table + root context
    unit/test_document_selection.cpp   # #52 Task 6
    unit/test_selection_range.cpp      # #168
    unit/test_selection_extractor.cpp  # #258
    unit/test_pending_copy.cpp         # #258
    unit/test_selection_drag.cpp       # #52 Task 8
    unit/test_hit_overlay.cpp          # #135 skip repaints that redraw the same hits
    unit/test_post_coalescer.cpp       # #135 at most one queued search update
    unit/test_find_bar_math.cpp        # #274 find bar counter text, edit width
    unit/test_clipboard_text.cpp       # #52 Task 8
    unit/test_mupdf_root.cpp           # #66 MuPDFRoot::of foreign lock table
    unit/test_cli_bench_selection.cpp  # #73 --bench-selection harness
    unit/test_version.cpp              # #60 build identity
    unit/test_cli_args.cpp             # #100 strict CLI argument parsing
    unit/test_text_prefetch_engine.cpp # #98
    unit/test_text_prefetch_view.cpp   # #98
    unit/test_render_engine_counter.cpp # #55 renders_started
    unit/test_mupdf_error_state.cpp    # #146 rule outside Document
    unit/test_strip_layout.cpp         # #55 PR 1 Task 1
    unit/test_strip_layout_rows.cpp    # #167 PR 1
    unit/test_strip_columns.cpp        # #167 PR 2
    unit/test_strip_scroll.cpp         # #55 PR 1 Task 2
    unit/test_strip_carry.cpp          # #55 PR 1 Task 3
    unit/test_strip_schedule.cpp       # #55 PR 1 Task 4
    unit/test_strip_completion.cpp     # #55 PR 1 Task 5
    unit/test_effective_layout.cpp     # #55 PR 1 Task 6
    unit/test_document_view_strip.cpp  # #55 PR 1 Task 7
    unit/test_view_prefs.cpp           # #55 PR 1 Task 9
    unit/test_strip_fixtures.cpp       # #55 PR 1 Task 10
    unit/test_cli_args_page_sizes.cpp  # #55 PR 1 Task 10
    unit/test_strip_schedule_engine.cpp # #55 PR 1 Task 11
    unit/test_strip_helpers.cpp        # #55 PR 2 Task 1
    unit/test_strip_viewport.cpp       # #55 PR 2 Task 2
    unit/test_document_view_l1_limits.cpp # #55 PR 2 Task 5
    unit/test_strip_viewport_carry_pan.cpp # #55 PR 2 Task 8
    unit/test_strip_viewport_pin.cpp   # #55 PR 2 review, ruling 11
    unit/test_strip_fit_tolerance.cpp  # #55 PR 2 final review, FitWidth float noise
    unit/test_strip_overlay.cpp        # #55 PR 3 Task 1
    unit/test_l1_retain_set.cpp        # #55 PR 3 Task 2
    unit/test_open_error_message.cpp   # #184
    unit/test_dialog_placement.cpp     # #268
    unit/test_canvas_spread_wiring.cpp # #196
    unit/test_canvas_rotation.cpp      # #53
    unit/test_canvas_cross_page_selection.cpp   # #168
    unit/test_canvas_two_column_strip.cpp  # #167 PR 2
    unit/test_canvas_two_column_text.cpp   # #167 PR 3
    unit/test_apply_layout.cpp             # #167 PR 4
    unit/test_canvas_zero_size.cpp     # minimise and restore
    unit/test_canvas_whole_select_all.cpp       # #258 PR 2
    unit/test_document_direction.cpp   # #276
    unit/test_strip_right_to_left.cpp  # #276
    unit/test_canvas_right_to_left.cpp # #276
    unit/test_view_rotation.cpp        # #53 Task 2
    unit/test_priority_gate.cpp        # #229 priority gate
    unit/test_document_gate.cpp        # #229 Document gate
    unit/test_shared_document.cpp      # #229 shared FB2 document
    # The real canvas, for the wiring tests above: they drive it on a hidden
    # window. Compiled here because it is not part of litepdf_core.
    "${CMAKE_SOURCE_DIR}/src/ui/Clipboard.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/ColdStartTimer.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/CopyProgressDlg.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/PdfCanvas.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/PdfCanvasStrip.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/PendingCopy.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/detail/ExtractionDrain.cpp"
    # The CLI helpers under test are compiled straight into the test binary
    # (they are not part of litepdf_core). All are MuPDF-header-free and
    # resolve their fz_* calls through the litepdf::mupdf dependency that
    # litepdf_core propagates to consumers.
    "${CMAKE_SOURCE_DIR}/src/cli/render_to_ppm.cpp"
    "${CMAKE_SOURCE_DIR}/src/cli/bench_iteration.cpp"
    "${CMAKE_SOURCE_DIR}/src/cli/bench_selection.cpp"
    "${CMAKE_SOURCE_DIR}/src/cli/cli_args.cpp"
)
target_link_libraries(litepdf_unit_tests PRIVATE litepdf_core)
# MuPDF's include path, for the tests that reach src/core's internal headers
# (test_mupdf_root.cpp). litepdf_core links MuPDF privately, so its headers do
# not propagate; the libraries are already on the link line through it.
target_link_libraries(litepdf_unit_tests PRIVATE litepdf::mupdf comctl32)
# MainMenu.rc.h, for PdfCanvas.cpp.
target_include_directories(litepdf_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}/resources")

# #103: a build from a git checkout must carry a build id. Decided here, at
# configure time and apart from cmake/CollectBuildFacts.cmake, so a collector
# that blanks every fact cannot also switch the check off. A source archive has
# no .git and is exempt: its build id is legitimately empty. A checkout git
# cannot answer for (no commit yet, or refused by the safe.directory ownership
# check) goes red by design: that binary ships with no id, which CI's
# check-version-sync.ps1 -ExpectDev also rejects. With no git at all no fact
# can exist, so the check is off, as version_script_selftest is.
if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
    if(GIT_FOUND)
        target_compile_definitions(litepdf_unit_tests PRIVATE LITEPDF_TEST_EXPECT_BUILD_ID=1)
    else()
        message(WARNING "git not found; the build id check in test_version.cpp is off.")
    endif()
endif()

litepdf_apply_flags(litepdf_unit_tests)

target_link_libraries(litepdf_unit_tests PRIVATE
    Catch2::Catch2WithMain
)

include(Catch)
# Per-test TIMEOUT: a lifetime regression can deadlock instead of failing (a
# failed REQUIRE unwinds through a lock table that is already freed, see
# test_escrow_context.cpp), and ctest's default of 1500 s would stall CI.
catch_discover_tests(litepdf_unit_tests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    PROPERTIES TIMEOUT 120)
