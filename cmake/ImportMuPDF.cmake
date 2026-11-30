# Import MuPDF into our CMake graph by invoking msbuild on its upstream VS
# solution (platform/win32/mupdf.sln). The solution's ConfigurationManager
# supplies per-project platform mappings (e.g. bin2coff→Win32 as a host tool)
# that we would otherwise have to replicate. VS 2022 (v143) toolset is forced
# via command-line override.
#
# Exports:
#   target: litepdf::mupdf  (INTERFACE library bundling MuPDF output .libs)

include(ExternalProject)

set(_MUPDF_ROOT        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mupdf")
set(_MUPDF_SLN         "${_MUPDF_ROOT}/platform/win32/mupdf.sln")
set(_MUPDF_OUTPUT_DIR  "${_MUPDF_ROOT}/platform/win32/x64/Release")

# Submodule init guard. ExternalProject's BUILD_BYPRODUCTS are not consulted on
# incremental rebuilds — only stamp files — so a wiped submodule with stale
# stamps silently no-ops MSBuild and link fails downstream with a confusing
# "cannot open libmupdf.lib" error. Fail fast at configure time using the .sln
# as a definitive witness file: it lives in tracked submodule content and is
# absent iff the submodule is uninitialized or has been emptied.
if(NOT EXISTS "${_MUPDF_SLN}")
    message(FATAL_ERROR
        "MuPDF submodule not initialized — '${_MUPDF_SLN}' not found.\n"
        "Run from repo root: git submodule update --init --recursive third_party/mupdf\n"
        "If the submodule was previously initialized, also purge stale ExternalProject stamps:\n"
        "  Remove-Item ${CMAKE_BINARY_DIR}/mupdf_ext-prefix/src/mupdf_ext-stamp/Release/* -Force")
endif()

# Locate MSBuild.exe — ship with VS BuildTools. Use vswhere for discovery.
find_program(_VSWHERE_EXE
    NAMES vswhere.exe
    PATHS
        "$ENV{ProgramFiles\(x86\)}/Microsoft Visual Studio/Installer"
        "$ENV{ProgramFiles}/Microsoft Visual Studio/Installer"
    NO_DEFAULT_PATH)
if(NOT _VSWHERE_EXE)
    message(FATAL_ERROR "vswhere.exe not found — Visual Studio 2022 BuildTools required.")
endif()

execute_process(
    COMMAND "${_VSWHERE_EXE}"
        -latest -products "*"
        -requires Microsoft.Component.MSBuild
        -find "MSBuild/**/Bin/MSBuild.exe"
    OUTPUT_VARIABLE _MSBUILD_EXE
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _MSBUILD_EXE OR NOT EXISTS "${_MSBUILD_EXE}")
    message(FATAL_ERROR "MSBuild.exe not found via vswhere.")
endif()
message(STATUS "MuPDF will be built via: ${_MSBUILD_EXE}")

# Force MuPDF vcxprojs to use /MT (static CRT) so our output exe carries no
# msvcrt / vcruntime redistributable dependency. Upstream's vcxprojs hardcode
# <RuntimeLibrary>MultiThreadedDLL</RuntimeLibrary> (/MD) and msbuild's
# /p:RuntimeLibrary= and /p:ClCompile_RuntimeLibrary= command-line overrides
# do NOT take effect against an explicit project-level property — tested both,
# still produced MD_DynamicRelease .objs and 37 LNK2001 __imp_* errors when
# linking with Catch2 unit test exe.
#
# Patch strategy: in-place rewrite RuntimeLibrary values in all vcxproj files
# under platform/win32. Done at configure time; idempotent (second pass is a
# no-op because the MD form no longer matches). We mirror the v142→v143
# toolset override strategy of rewriting where command-line /p: is refused.
file(GLOB _MUPDF_VCXPROJS "${_MUPDF_ROOT}/platform/win32/*.vcxproj")
foreach(_vcx ${_MUPDF_VCXPROJS})
    file(READ "${_vcx}" _vcx_content)
    string(REPLACE
        "<RuntimeLibrary>MultiThreadedDLL</RuntimeLibrary>"
        "<RuntimeLibrary>MultiThreaded</RuntimeLibrary>"
        _vcx_content "${_vcx_content}")
    string(REPLACE
        "<RuntimeLibrary>MultiThreadedDebugDLL</RuntimeLibrary>"
        "<RuntimeLibrary>MultiThreadedDebug</RuntimeLibrary>"
        _vcx_content "${_vcx_content}")
    file(WRITE "${_vcx}" "${_vcx_content}")
endforeach()

# --- Phase 11.5: prune unused MuPDF features + fonts to shrink the exe ----
# Prepend pruning #defines above config.h's `#ifndef FZ_CONFIG_H` include guard.
# FZ_ENABLE_* are #ifndef / #if-!defined-guarded in config.h so an injected 0
# wins; the TOFU_* macros are tested with bare #ifndef in the font source
# (source/fitz/font-table.h), so an injected #define equally takes effect. Exact
# line numbers vary per MuPDF version — the prune-effective assertion below
# verifies each guard/consult is still live.
#
# Idempotent AND re-appliable: the _PRUNE_VER marker version-stamps the injected
# set. If config.h lacks the CURRENT marker (fresh checkout, OR the define set
# changed — e.g. V10 adds TOFU_CJK to drop the embedded CJK font), restore the
# tracked submodule file to pristine (dropping any older prepend so we never
# stack two), re-prepend the current set, and delete the stamp so it rebuilds.
set(_MUPDF_CONFIG_H "${_MUPDF_ROOT}/include/mupdf/fitz/config.h")
# V9 = the spike-proven durable set (spike findings lever table, 2026-06-09).
# V3-V8 were throwaway experiment rungs on spike/mupdf-1.27 and never landed;
# this is the first durable bump after V2, jumping straight to V9 so the marker
# matches the findings doc the team will reference. TOFU_EMOJI is a no-op in
# 1.27.2 (spike V8 = 0 bytes; no standalone consult, force-defined by TOFU_NOTO)
# but kept for spike-V9 parity — it is deliberately excluded from the assertion.
# V10 adds TOFU_CJK to drop the embedded CJK font (~4.84 MB SourceHanSerif block
# in font-table.h:281). CJK glyphs are now resolved at runtime from Windows system
# fonts via the DirectWrite loader (Task 2), so the embedded fallback is redundant.
# V11 (MuPDF 1.28.7) adds FZ_ENABLE_MD: 1.28 brings a Markdown reader (cmark-gfm)
# that is on by default; litepdf does not open Markdown, so it stays out.
set(_PRUNE_VER "LITEPDF_PRUNE_V11")  # bump when the injected define set changes
set(_prune
    "/* ${_PRUNE_VER} — injected by ImportMuPDF.cmake (do not edit) */\n"
    "#define FZ_ENABLE_JS 0\n"
    "#define FZ_ENABLE_OCR_OUTPUT 0\n"
    "#define FZ_ENABLE_DOCX_OUTPUT 0\n"
    "#define FZ_ENABLE_BARCODE 0\n"
    "#define FZ_ENABLE_BROTLI 0\n"
    "#define FZ_ENABLE_HYPHEN 0\n"
    "#define FZ_ENABLE_HYPHEN_ALL 0\n"
    "#define FZ_ENABLE_OFFICE 0\n"
    "#define FZ_ENABLE_MOBI 0\n"
    "#define FZ_ENABLE_HTML 0\n"
    "#define FZ_ENABLE_TXT 0\n"
    "#define FZ_ENABLE_MD 0\n"
    "#define FZ_ENABLE_IMG 0\n"
    "#define TOFU_SYMBOL\n"
    "#define TOFU_EMOJI\n"
    "#define TOFU_NOTO\n"
    "#define TOFU_CJK_LANG\n"
    "#define TOFU_CJK\n")
string(JOIN "" _prune_str ${_prune})
file(READ "${_MUPDF_CONFIG_H}" _cfg)
if(NOT _cfg MATCHES "${_PRUNE_VER}")
    execute_process(
        COMMAND git -C "${_MUPDF_ROOT}" checkout -- include/mupdf/fitz/config.h
        RESULT_VARIABLE _gitrc)
    if(NOT _gitrc EQUAL 0)
        message(FATAL_ERROR
            "Phase 11.5: failed to restore MuPDF config.h to pristine (git rc=${_gitrc}). "
            "A silent restore failure would stack two prune layers and break the "
            "single-clean-layer / exactly-one-rebuild guarantee. Aborting.")
    endif()
    file(READ "${_MUPDF_CONFIG_H}" _cfg_pristine)
    file(WRITE "${_MUPDF_CONFIG_H}" "${_prune_str}${_cfg_pristine}")
    message(STATUS "MuPDF config.h pruned (${_PRUNE_VER}).")
    # ExternalProject BUILD_ALWAYS OFF re-runs MSBuild only when its stamp is
    # absent — not when config.h changes. Delete the stamp so the prune rebuilds.
    file(REMOVE
        "${CMAKE_BINARY_DIR}/mupdf_ext-prefix/src/mupdf_ext-stamp/Release/mupdf_ext-build")
endif()

# --- Prune-effective assertion (spec section 5; Opus F6 + Codex #5) ----------
# Runs on EVERY configure (outside the marker-guarded prune block) so a renamed
# or removed macro after a future MuPDF bump fails loudly HERE, not as a late,
# ambiguous size regression. Anchored to the actual guard/consult FORM (not a
# bare token) so a substring (FZ_ENABLE_HYPHEN inside FZ_ENABLE_HYPHEN_ALL;
# FZ_ENABLE_HTML inside FZ_ENABLE_HTML_ENGINE) or a comment-only opt-in line
# cannot mask a real removal. CMake regex has no word boundary, so we require a
# non-identifier char after the token.
file(READ "${_MUPDF_CONFIG_H}" _cfg_live)
foreach(_m FZ_ENABLE_JS FZ_ENABLE_OCR_OUTPUT FZ_ENABLE_DOCX_OUTPUT
           FZ_ENABLE_BARCODE FZ_ENABLE_BROTLI FZ_ENABLE_HYPHEN
           FZ_ENABLE_HYPHEN_ALL FZ_ENABLE_OFFICE FZ_ENABLE_MOBI
           FZ_ENABLE_HTML FZ_ENABLE_TXT FZ_ENABLE_MD FZ_ENABLE_IMG)
    # Accept #ifndef X  OR  #if !defined(X)  (BARCODE uses the latter).
    if(NOT _cfg_live MATCHES "ifndef[ \t]+${_m}[^A-Za-z0-9_]"
       AND NOT _cfg_live MATCHES "defined[ \t]*\\([ \t]*${_m}[ \t]*\\)")
        message(FATAL_ERROR
            "Prune drift: no live #ifndef / #if-!defined guard for ${_m} in "
            "MuPDF config.h. Most likely your third_party/mupdf checkout is stale "
            "(run 'git submodule update --init --recursive'); otherwise the macro "
            "was renamed/removed upstream and the injected '#define ${_m} 0' is "
            "now a no-op — re-audit the V9 set against this MuPDF version.")
    endif()
endforeach()
# TOFU_* are consulted (bare #ifndef) in the FONT source, NOT config.h.
# font-table.h is the canonical consult site (font.c also references CJK_LANG).
# TOFU_EMOJI is intentionally NOT asserted: 1.27.2 has no standalone
# '#ifndef TOFU_EMOJI' consult; it is driven by TOFU_NOTO/NOTO_SMALL and
# measured 0 bytes in the spike (V8). It stays injected for spike-V9 parity.
file(READ "${_MUPDF_ROOT}/source/fitz/font-table.h" _ft_src)
foreach(_t TOFU_SYMBOL TOFU_NOTO TOFU_CJK_LANG TOFU_CJK)
    if(NOT _ft_src MATCHES "ifndef[ \t]+${_t}[^A-Za-z0-9_]")
        message(FATAL_ERROR
            "Prune drift: no live '#ifndef ${_t}' consult in "
            "source/fitz/font-table.h. The font-prune consult site moved or was "
            "renamed upstream; the injected '#define ${_t}' is now a no-op.")
    endif()
endforeach()
message(STATUS "MuPDF prune-effective assertion passed (13 FZ_ENABLE_* + 4 TOFU_*; TOFU_EMOJI exempt).")

# --- #229: local source patch, one-pass outline resolve ---------------------
# MuPDF (1.27.2, and still 1.28.7) resolves an HTML-engine document's outline (FB2: one entry per
# section title) with one walk of the whole box tree per entry, after every
# layout: O(N^2) in the titles. third_party/mupdf-patches/ carries the fix
# until upstream has one; its header says what it changes and how to drop it.
#
# Same shape as the prune block: the patched file carries a versioned marker.
# Without the current marker (fresh checkout, or the patch changed and the
# marker was bumped), restore the tracked file to pristine, apply the patch,
# check the marker landed, and delete the stamp so MSBuild rebuilds. A tree
# with no .git (the release source tarball) already carries the marker, so it
# never reaches the git calls. The marker version and the symbol suffix move
# together (src/core/MuPdfPatchNotice.cpp): a library built from another patch
# version then fails litepdf's link instead of linking silently.
set(_LITEPDF_PATCH_VER "LITEPDF_PATCH_HTDOC_OUTLINE_V2")
set(_LITEPDF_PATCH "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mupdf-patches/0001-htdoc-one-pass-outline.patch")
set(_HTML_DOC_C "${_MUPDF_ROOT}/source/html/html-doc.c")
set(_HTML_OUTLINE_C "${_MUPDF_ROOT}/source/html/html-outline.c")
file(READ "${_HTML_DOC_C}" _html_doc)
if(NOT _html_doc MATCHES "${_LITEPDF_PATCH_VER}")
    # Restoring the file discards its working-tree changes. Those are only
    # ours to discard when they are an earlier version of this patch; anything
    # else (someone's own experiment in the shared checkout) stops here.
    if(NOT _html_doc MATCHES "LITEPDF_PATCH_HTDOC_OUTLINE_V")
        execute_process(
            COMMAND git -C "${_MUPDF_ROOT}" diff --quiet -- source/html/html-doc.c
            RESULT_VARIABLE _dirty)
        if(_dirty EQUAL 1)
            message(FATAL_ERROR
                "#229 patch: MuPDF source/html/html-doc.c has local changes that are "
                "not litepdf's patch, and applying the patch would discard them. "
                "Save or revert them (git -C \"${_MUPDF_ROOT}\" diff -- "
                "source/html/html-doc.c), then configure again.")
        endif()
    endif()
    execute_process(
        COMMAND git -C "${_MUPDF_ROOT}" checkout -- source/html/html-doc.c
        RESULT_VARIABLE _gitrc)
    if(NOT _gitrc EQUAL 0)
        message(FATAL_ERROR
            "#229 patch: MuPDF source/html/html-doc.c lacks the ${_LITEPDF_PATCH_VER} "
            "marker and could not be restored to pristine (git rc=${_gitrc}). "
            "A tree without .git (an extracted source tarball) must already carry "
            "the patched file; otherwise run 'git submodule update --init "
            "third_party/mupdf' and configure again.")
    endif()
    execute_process(
        COMMAND git -C "${_MUPDF_ROOT}" apply --whitespace=nowarn "${_LITEPDF_PATCH}"
        RESULT_VARIABLE _gitrc)
    if(NOT _gitrc EQUAL 0)
        message(FATAL_ERROR
            "#229 patch: ${_LITEPDF_PATCH} no longer applies to MuPDF's "
            "source/html/html-doc.c (git rc=${_gitrc}). Most likely MuPDF was "
            "bumped: re-base the patch on the new html-doc.c, or drop it if "
            "upstream now resolves the outline in one pass (see the patch header).")
    endif()
    file(READ "${_HTML_DOC_C}" _html_doc)
    if(NOT _html_doc MATCHES "${_LITEPDF_PATCH_VER}")
        message(FATAL_ERROR
            "#229 patch: git apply succeeded but ${_HTML_DOC_C} still lacks the "
            "${_LITEPDF_PATCH_VER} marker. The patch file and the marker version "
            "in ImportMuPDF.cmake disagree.")
    endif()
    message(STATUS "MuPDF html-doc.c patched (${_LITEPDF_PATCH_VER}).")
    file(REMOVE
        "${CMAKE_BINARY_DIR}/mupdf_ext-prefix/src/mupdf_ext-stamp/Release/mupdf_ext-build")
endif()

# The block above deletes the stamp only in the build directory whose
# configure applied the patch. Worktrees share one MuPDF tree through a
# junction, so another build directory can find the marker already in place
# while its stamp still stands for a library built before the patch. Each
# build directory therefore records the patch version its MuPDF was last
# built for, and a different one deletes its own stamp.
set(_LITEPDF_PATCH_LEVEL_FILE "${CMAKE_BINARY_DIR}/mupdf-patch-level.txt")
set(_litepdf_patch_level "")
if(EXISTS "${_LITEPDF_PATCH_LEVEL_FILE}")
    file(READ "${_LITEPDF_PATCH_LEVEL_FILE}" _litepdf_patch_level)
endif()
if(NOT _litepdf_patch_level STREQUAL _LITEPDF_PATCH_VER)
    file(REMOVE
        "${CMAKE_BINARY_DIR}/mupdf_ext-prefix/src/mupdf_ext-stamp/Release/mupdf_ext-build")
    file(WRITE "${_LITEPDF_PATCH_LEVEL_FILE}" "${_LITEPDF_PATCH_VER}")
endif()

# Every configure: the patch copies find_first_content, find_flow_top and the
# value rules of find_box_target / find_flow_target from html-outline.c, a file
# it does not touch. If a MuPDF bump changes that file, html-doc.c may still
# patch cleanly while the copied rules go stale (1.28 did: find_flow_top).
# Line endings are normalised so CRLF and LF checkouts agree.
set(_HTML_OUTLINE_SHA256_1287 "44ddea18b903c891c62a72983b84397a4a088d23f5a3a047ad4989184c08c68a")
file(READ "${_HTML_OUTLINE_C}" _html_outline)
string(REPLACE "\r\n" "\n" _html_outline "${_html_outline}")
string(SHA256 _html_outline_sha "${_html_outline}")
if(NOT _html_outline_sha STREQUAL _HTML_OUTLINE_SHA256_1287)
    message(FATAL_ERROR
        "#229 patch: MuPDF source/html/html-outline.c changed (SHA-256 "
        "${_html_outline_sha}, recorded ${_HTML_OUTLINE_SHA256_1287}). The patch "
        "in third_party/mupdf-patches/ copies find_first_content, find_flow_top "
        "and the value "
        "rules of find_box_target / find_flow_target from it: re-check those "
        "copies against the new file, then update _HTML_OUTLINE_SHA256_1287 here.")
endif()

# Every configure: XpsPageSizer (#227) reads XPS pages' sizes without loading
# them, and relies on rules in eleven MuPDF files it does not patch: how
# xps-doc.c / xps-zip.c find and name the page parts, how document.c
# dispatches fz_bound_page, how unzip.c and archive.c
# index and open zip entries, how string.c / xml.c / text-decoder.c parse and
# decode, and how filter-basic.c / filter-flate.c end a stream. A MuPDF bump
# that changes one of them can leave the sizer reading different sizes than the
# page loader. Line endings are normalised so CRLF and LF checkouts agree.
set(_LITEPDF_XPS_SIZER_SHA256_1287
    "source/xps/xps-doc.c|c6f808d11c25add1802be3a4918f76980559269857d57a18345aa2c86f663646"
    "source/xps/xps-zip.c|bba197ef1055097c6fec02c496ff50a8a20607ebdfe7b48e39d0606126d4d17f"
    "source/xps/xps-imp.h|c352844cfd6bcbf302be2ef3c80a145be7c5014428247bc374c41c8b6a5c46a6"
    "source/fitz/unzip.c|6025e0d55b270961a37e3bb7076bf0344f9ec62ea8b41506e97711acb1cbd067"
    "source/fitz/archive.c|96a0c4b9111ead2f3d55f86a20ef0dda1520ac97fe4df38ffb36922d4b417e2f"
    "source/fitz/document.c|8ae9f59fb88b7237fde2d13b1cfe1a5dcc74948ec2dc6240fec9ab93cc96d325"
    "source/fitz/string.c|314ad3dbe28bad63fd105f0358bae3b4b1160f867fc1b347d08741ac94c5bb96"
    "source/fitz/xml.c|c0b1e6ce105c87ea1aa4729e33bb6d196f2c53e18674aea1f0c2853ad35fd93d"
    "source/fitz/text-decoder.c|f6a3710abc1a74b1ca6665e19a98a7ea3cd4fd4238283b9493087ecdb825c5a1"
    "source/fitz/filter-basic.c|1276e4162b6906cd9d997a887f42b3491ee5348111a11304fda06974805cdbcf"
    "source/fitz/filter-flate.c|ab35d2539fbd8e4b05f7fe1d5f96eb6ed303bb0943dabe3a84f441ef19e3a436"
)
set(_litepdf_xps_sizer_files "")
foreach(_entry IN LISTS _LITEPDF_XPS_SIZER_SHA256_1287)
    string(REPLACE "|" ";" _entry_parts "${_entry}")
    list(GET _entry_parts 0 _xps_rel)
    list(GET _entry_parts 1 _xps_want)
    set(_xps_file "${_MUPDF_ROOT}/${_xps_rel}")
    file(READ "${_xps_file}" _xps_text)
    string(REPLACE "\r\n" "\n" _xps_text "${_xps_text}")
    string(SHA256 _xps_got "${_xps_text}")
    if(NOT _xps_got STREQUAL _xps_want)
        message(FATAL_ERROR
            "#227 XPS sizer: MuPDF ${_xps_rel} changed (SHA-256 ${_xps_got}, "
            "recorded ${_xps_want}). XpsPageSizer relies on its rules "
            "(docs/superpowers/specs/2026-11-26-xps-header-sizing-227-design.md, "
            "section 3.11): re-check them against the new file, then update the "
            "recorded hash in cmake/ImportMuPDF.cmake.")
    endif()
    list(APPEND _litepdf_xps_sizer_files "${_xps_file}")
endforeach()

# A changed patch, a reverted html-doc.c or a changed html-outline.c or XPS
# sizer file re-runs configure, and with it the apply and the hash checks, on
# the next build.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_LITEPDF_PATCH}" "${_HTML_DOC_C}" "${_HTML_OUTLINE_C}"
    ${_litepdf_xps_sizer_files})

# ExternalProject builds MuPDF's sln. We target libmupdf; MSBuild
# automatically chases its ProjectReferences (libthirdparty, libresources,
# libmuthreads) and the sln-level config maps bin2coff → Release|Win32.
ExternalProject_Add(mupdf_ext
    SOURCE_DIR        "${_MUPDF_ROOT}"
    CONFIGURE_COMMAND ""
    BUILD_COMMAND     "${_MSBUILD_EXE}" "${_MUPDF_SLN}"
                      /t:libmupdf
                      /p:Configuration=Release
                      /p:Platform=x64
                      /p:PlatformToolset=v143
                      /m /nologo /verbosity:minimal
    INSTALL_COMMAND   ""
    BUILD_ALWAYS      OFF
    BUILD_IN_SOURCE   1
    BUILD_BYPRODUCTS
        "${_MUPDF_OUTPUT_DIR}/libmupdf.lib"
        "${_MUPDF_OUTPUT_DIR}/libthirdparty.lib"
        "${_MUPDF_OUTPUT_DIR}/libresources.lib"
)

# INTERFACE target that our code links against. Headers + 3 output .libs
# (libmuthreads.vcxproj is not a ProjectReference of libmupdf — MuPDF uses
# Win32 threading APIs directly; threading helper lib is opt-in and unused)
# + a handful of Windows system libs MuPDF may reference.
add_library(litepdf_mupdf INTERFACE)
add_dependencies(litepdf_mupdf mupdf_ext)

target_include_directories(litepdf_mupdf INTERFACE
    "${_MUPDF_ROOT}/include")

target_link_libraries(litepdf_mupdf INTERFACE
    "${_MUPDF_OUTPUT_DIR}/libmupdf.lib"
    "${_MUPDF_OUTPUT_DIR}/libthirdparty.lib"
    "${_MUPDF_OUTPUT_DIR}/libresources.lib"
    ws2_32 advapi32 gdi32 user32 crypt32)

add_library(litepdf::mupdf ALIAS litepdf_mupdf)
