#pragma once
// ExtractionDrain: the completion step of a whole-document selection (#258 D12), kept out of
// MainWindow so a unit test reaches it (spec 5.2). MainWindow's "spans landed" handler calls
// drain_every_view after releasing the coalescer (D9); PdfCanvas::select_all calls
// drain_extraction once right after its synchronous build (D6).

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <windows.h>

#include "core/DocumentView.hpp"
#include "core/SearchSession.hpp"
#include "ui/PendingCopy.hpp"
#include "ui/detail/PostCoalescer.hpp"

namespace litepdf::ui {

struct DrainResult {
    std::vector<int>      pages;                       // spans inserted by this drain
    LandedOutcome         outcome = LandedOutcome::Running;
    std::vector<CopyStep> steps;                       // from PendingCopy::landed, if fed
    bool                  cleared = false;             // step 4 cleared the selection
};

// #258 D12, in this order: 1. absorb the landed spans; 2. compute the outcome (only for a whole
// selection; Running otherwise); 3. feed an active `pending` with the view's identity and the
// selection's cumulative progress; 4. only then clear the selection on CompleteEmpty or Failed;
// 5. return. The caller performs `steps` after this returns, and shows any error box last.
DrainResult drain_extraction(core::DocumentView& view, PendingCopy* pending, std::uint64_t now_ms);

// #258 D13/D15, spec 3.5: what Ctrl+C does. Pure, so a unit test reaches every branch.
enum class CopyDecision { Nothing, CopyNow, Wait, Error };

struct CopyStart {
    CopyDecision          decision = CopyDecision::Nothing;
    std::string           text;                         // CopyNow
    std::vector<CopyStep> steps;                        // Wait: PendingCopy::start's
    CopyError             error = CopyError::NoMemory;  // Error
};

// In order: print_running -> Nothing (D15, every branch); a copy already waiting -> Nothing; a
// live drag's text (`live_text`, a stale gesture's, which outgrew the committed selection) ->
// CopyNow with it, Nothing if empty; no selection -> Nothing; a complete selection -> its
// joined text (a bad_alloc -> Error), Nothing if empty, else CopyNow; otherwise Wait, with
// `pending.start` called on this view's identity.
CopyStart begin_copy(const core::DocumentView& view, PendingCopy& pending, bool print_running,
                     std::optional<std::string> live_text, std::uint64_t now_ms);

struct ViewDrain {
    core::DocumentView* view;
    DrainResult         result;
};

// #258 D9: the message names no tab, so every view is drained, in order; null entries skipped.
std::vector<ViewDrain> drain_every_view(const std::vector<core::DocumentView*>& views,
                                        PendingCopy* pending, std::uint64_t now_ms);

// The extractor's observer (D9): claim, post `msg` to `target`; on a failed post, post_failed,
// claim and post once more (the search poster's path). Captures `target` and `gate` by value,
// never a window object: worker tasks may outlive the window.
core::SearchSession::OnUpdate make_coalesced_poster(HWND target, UINT msg,
                                                    std::shared_ptr<PostCoalescer> gate);

}  // namespace litepdf::ui
