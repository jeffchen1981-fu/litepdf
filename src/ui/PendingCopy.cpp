#include "ui/PendingCopy.hpp"

#include <utility>

namespace litepdf::ui {

std::vector<CopyStep> PendingCopy::end_copy() {
    std::vector<CopyStep> steps{{CopyAction::StopTimer}, {CopyAction::EnableOwner}};
    if (dialog_shown_) steps.push_back({CopyAction::CloseDialog});
    steps.push_back({CopyAction::RestoreFocus});
    state_ = State::Closing;
    dialog_shown_ = false;
    return steps;
}

std::vector<CopyStep> PendingCopy::start(CopyIdentity id, bool print_running, CopyProgress p,
                                         std::uint64_t now_ms) {
    if (print_running || state_ != State::Idle) return {};
    state_ = State::Waiting;
    dialog_shown_ = false;
    ++serial_;
    start_ms_ = now_ms;
    id_ = id;
    progress_ = p;
    return {{CopyAction::BeginWait}, {CopyAction::StartTimer}};
}

std::vector<CopyStep> PendingCopy::tick(std::uint64_t now_ms) {
    if (!active() || dialog_shown_ || !due(now_ms)) return {};
    dialog_shown_ = true;
    return {{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}};
}

std::vector<CopyStep> PendingCopy::landed(CopyIdentity from, LandedOutcome o, CopyProgress p,
                                          std::uint64_t now_ms) {
    if (!active() || from.view != id_.view || from.generation < id_.generation) return {};
    if (from.generation > id_.generation) return end_copy();  // the backstop (spec 3.5)
    progress_ = p;
    switch (o) {
    case LandedOutcome::Running: {
        if (dialog_shown_) return {{CopyAction::UpdateProgress}};
        if (!due(now_ms)) return {};
        dialog_shown_ = true;
        return {{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}};
    }
    case LandedOutcome::CompleteText: {
        std::vector<CopyStep> steps{{CopyAction::WriteClipboard}};
        for (const CopyStep& s : end_copy()) steps.push_back(s);
        return steps;
    }
    case LandedOutcome::CompleteEmpty:
        return end_copy();
    case LandedOutcome::Failed: {
        std::vector<CopyStep> steps = end_copy();
        steps.push_back({CopyAction::ShowError, CopyError::NoMemory});
        return steps;
    }
    }
    return {};
}

std::vector<CopyStep> PendingCopy::cancel(std::uint32_t serial) {
    if (!active() || serial != serial_) return {};
    return end_copy();
}

std::vector<CopyStep> PendingCopy::interrupted() {
    if (!active()) return {};
    return end_copy();
}

std::vector<CopyStep> PendingCopy::setup_failed(bool dialog_failed) {
    if (!active()) return {};
    if (dialog_failed) dialog_shown_ = false;  // flagged at emission; it never came up
    std::vector<CopyStep> steps = end_copy();
    steps.push_back({CopyAction::ShowError, CopyError::CouldNotWait});
    return steps;
}

void PendingCopy::closed() noexcept {
    if (state_ == State::Closing) state_ = State::Idle;
}

std::optional<CopyError> perform_copy_steps(PendingCopy& pc, std::vector<CopyStep> steps,
                                            CopyEffects& fx) {
    std::optional<CopyError> clipboard_error;
    std::optional<CopyError> step_error;

    // Runs one list; a setup failure runs its own steps and drops the rest of this list.
    auto run = [&](const std::vector<CopyStep>& list, auto&& self) -> void {
        for (const CopyStep& s : list) {
            switch (s.action) {
            case CopyAction::BeginWait: fx.begin_wait(); break;
            case CopyAction::StartTimer:
                if (!fx.start_timer()) {
                    self(pc.setup_failed(false), self);
                    return;
                }
                break;
            case CopyAction::ShowDialog:
                if (!fx.show_dialog()) {
                    self(pc.setup_failed(true), self);
                    return;
                }
                break;
            case CopyAction::UpdateProgress: fx.update_progress(pc.progress()); break;
            case CopyAction::WriteClipboard: {
                std::optional<CopyError> e = fx.write_clipboard();
                if (e && !clipboard_error) clipboard_error = e;
                break;
            }
            case CopyAction::StopTimer: fx.stop_timer(); break;
            case CopyAction::EnableOwner: fx.enable_owner(); break;
            case CopyAction::CloseDialog: fx.close_dialog(); break;
            case CopyAction::RestoreFocus: fx.restore_focus(); break;
            case CopyAction::ShowError:
                if (!step_error) step_error = s.error;
                break;
            }
        }
    };
    run(steps, run);
    pc.closed();  // no-op unless the copy is Closing
    return clipboard_error ? clipboard_error : step_error;
}

}  // namespace litepdf::ui
