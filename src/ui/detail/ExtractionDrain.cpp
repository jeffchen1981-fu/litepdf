#include "ui/detail/ExtractionDrain.hpp"

#include <cstdio>
#include <new>
#include <optional>
#include <utility>

namespace litepdf::ui {

namespace {

// #258 D12 step 2: only a whole selection has an outcome; a drag's (or none) stays Running.
LandedOutcome outcome_of(const std::optional<core::TextSelection>& sel, core::ExtractionEnd end) {
    if (!sel || !sel->whole) return LandedOutcome::Running;
    if (end == core::ExtractionEnd::Failed) return LandedOutcome::Failed;
    if (sel->complete()) {
        for (const auto& [page, span] : sel->spans) {
            (void)page;
            if (!span.text_utf8.empty()) return LandedOutcome::CompleteText;
        }
        return LandedOutcome::CompleteEmpty;
    }
    if (end == core::ExtractionEnd::Completed) {
        // The extractor says every page landed, yet the selection is missing some: a span
        // dropped somewhere between the store and the insert (PR 2 carry-over 1). Copying
        // would put a truncated document on the clipboard, so this ends as a failure.
        std::fprintf(stderr, "litepdf: extraction completed with %zu of %d pages\n",
                     sel->spans.size(), sel->hi_page() - sel->lo_page() + 1);
        return LandedOutcome::Failed;
    }
    return LandedOutcome::Running;
}

}  // namespace

DrainResult drain_extraction(core::DocumentView& view, PendingCopy* pending,
                             std::uint64_t now_ms) {
    DrainResult out;
    // 1. Absorb (never throws: a throw inside is reported as Failed).
    core::DocumentView::AbsorbResult r = view.absorb_extracted();
    out.pages = std::move(r.pages);

    // 2. The outcome.
    const auto& sel = view.selection();
    out.outcome = outcome_of(sel, r.end);

    // 3. Feed the pending copy BEFORE any clear: a clear bumps the generation, and the copy
    // would take its plain cancel branch instead of showing the error (D12).
    bool fed = false;
    if (pending && pending->active()) {
        CopyProgress progress{};
        if (sel) {
            progress.landed = static_cast<int>(sel->spans.size());
            progress.total  = sel->hi_page() - sel->lo_page() + 1;
        }
        // landed() allocates and can throw std::bad_alloc, and absorb_extracted() has already
        // consumed the extractor's one-time terminal end. Letting the throw escape would skip
        // step 4's clear and leave an incomplete selection that nothing extracts. So the feed
        // is dropped (fed stays false) and step 4 runs: a Failed clears the selection, which
        // bumps the generation, and the copy's next drain (the 100 ms timer) takes the
        // backstop close tail.
        try {
            out.steps = pending->landed({&view, view.selection_generation()}, out.outcome,
                                        progress, now_ms);
            fed = true;
        } catch (const std::bad_alloc&) {
            out.steps.clear();
        }
    }

    // 4. Only then clear. Complete-and-empty mirrors commit_live_selection: keeping an empty
    // selection would enable Copy for nothing. Failed leaves an incomplete selection nothing
    // will ever finish.
    if (out.outcome == LandedOutcome::CompleteEmpty || out.outcome == LandedOutcome::Failed) {
        if (out.outcome == LandedOutcome::Failed && !fed) {
            // R6: with no copy waiting, the highlight just vanishes; this line records why.
            std::fprintf(stderr, "litepdf: whole-document text extraction failed\n");
        }
        view.clear_selection();
        out.cleared = true;
    }
    return out;
}

CopyStart begin_copy(const core::DocumentView& view, PendingCopy& pending, bool print_running,
                     std::optional<std::string> live_text, std::uint64_t now_ms) {
    CopyStart out;
    if (print_running) return out;      // D15: every branch, the live drag's included
    if (pending.active()) return out;
    if (live_text) {
        if (live_text->empty()) return out;
        out.decision = CopyDecision::CopyNow;
        out.text     = std::move(*live_text);
        return out;
    }
    const auto& sel = view.selection();
    if (!sel) return out;
    if (sel->complete()) {
        try {
            out.text = core::join_text(*sel);
        } catch (const std::bad_alloc&) {
            out.decision = CopyDecision::Error;
            out.error    = CopyError::NoMemory;
            out.text.clear();
            return out;
        }
        if (out.text.empty()) return out;
        out.decision = CopyDecision::CopyNow;
        return out;
    }
    const CopyProgress progress{static_cast<int>(sel->spans.size()),
                                sel->hi_page() - sel->lo_page() + 1};
    out.steps    = pending.start({&view, view.selection_generation()}, false, progress, now_ms);
    out.decision = CopyDecision::Wait;
    return out;
}

std::vector<ViewDrain> drain_every_view(const std::vector<core::DocumentView*>& views,
                                        PendingCopy* pending, std::uint64_t now_ms) {
    std::vector<ViewDrain> out;
    out.reserve(views.size());
    for (core::DocumentView* v : views) {
        if (!v) continue;
        out.push_back({v, drain_extraction(*v, pending, now_ms)});
    }
    return out;
}

core::SearchSession::OnUpdate make_coalesced_poster(HWND target, UINT msg,
                                                    std::shared_ptr<PostCoalescer> gate) {
    // Runs on a worker thread (or, for a throwing start, on the UI thread).
    return [target, msg, gate = std::move(gate)]() {
        if (!gate->claim()) return;
        if (PostMessageW(target, msg, 0, 0)) return;
        // While our claim held the gate, another view's update may have found it closed and
        // posted nothing, relying on our message. Reopen and post once more. A second failure
        // gives up: the pending copy's timer then drains every view (spec 3.5 backstop).
        gate->post_failed();
        if (gate->claim() && !PostMessageW(target, msg, 0, 0)) gate->post_failed();
    };
}

}  // namespace litepdf::ui
