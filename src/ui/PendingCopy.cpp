#include "ui/PendingCopy.hpp"

#include <utility>

namespace litepdf::ui {

CopySteps PendingCopy::close_tail(bool dialog_shown) noexcept {
    CopySteps steps{{CopyAction::StopTimer}, {CopyAction::EnableOwner}};
    if (dialog_shown) steps.push_back({CopyAction::CloseDialog});
    steps.push_back({CopyAction::RestoreFocus});
    return steps;
}

void PendingCopy::to_closing() noexcept {
    state_ = State::Closing;
    dialog_shown_ = false;
}

CopySteps PendingCopy::start(CopyIdentity id, bool print_running, CopyProgress p,
                             std::uint64_t now_ms) noexcept {
    if (print_running || state_ != State::Idle) return {};
    CopySteps steps{{CopyAction::BeginWait}, {CopyAction::StartTimer}};
    state_ = State::Waiting;  // build, then commit: nothing below can throw
    dialog_shown_ = false;
    ++serial_;
    start_ms_ = now_ms;
    id_ = id;
    progress_ = p;
    return steps;
}

CopySteps PendingCopy::tick(std::uint64_t now_ms) noexcept {
    if (!active() || dialog_shown_ || !due(now_ms)) return {};
    CopySteps steps{{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}};
    dialog_shown_ = true;
    return steps;
}

CopySteps PendingCopy::landed(CopyIdentity from, LandedOutcome o, CopyProgress p,
                              std::uint64_t now_ms) noexcept {
    if (!active() || from.view != id_.view || from.generation < id_.generation) return {};
    if (from.generation > id_.generation) {  // the backstop (spec 3.5)
        CopySteps steps = close_tail(dialog_shown_);
        to_closing();
        return steps;
    }
    // Build, then commit: the returned list is complete before any state changes.
    CopySteps steps;
    bool show_dialog = false;
    bool close = false;
    switch (o) {
    case LandedOutcome::Running:
        if (dialog_shown_) {
            steps = CopySteps{{CopyAction::UpdateProgress}};
        } else if (due(now_ms)) {
            steps = CopySteps{{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}};
            show_dialog = true;
        }
        break;
    case LandedOutcome::CompleteText:
        steps.push_back({CopyAction::WriteClipboard});
        steps.append(close_tail(dialog_shown_));
        close = true;
        break;
    case LandedOutcome::CompleteEmpty:
        steps = close_tail(dialog_shown_);
        close = true;
        break;
    case LandedOutcome::Failed:
        steps.append(close_tail(dialog_shown_));
        steps.push_back({CopyAction::ShowError, CopyError::NoMemory});
        close = true;
        break;
    }
    progress_ = p;
    if (show_dialog) dialog_shown_ = true;
    if (close) to_closing();
    return steps;
}

CopySteps PendingCopy::cancel(std::uint32_t serial) noexcept {
    if (!active() || serial != serial_) return {};
    CopySteps steps = close_tail(dialog_shown_);
    to_closing();
    return steps;
}

CopySteps PendingCopy::interrupted() noexcept {
    if (!active()) return {};
    CopySteps steps = close_tail(dialog_shown_);
    to_closing();
    return steps;
}

CopySteps PendingCopy::setup_failed(bool dialog_failed) noexcept {
    if (!active()) return {};
    // dialog_failed: flagged at emission, but it never came up, so there is nothing to close.
    CopySteps steps = close_tail(dialog_shown_ && !dialog_failed);
    steps.push_back({CopyAction::ShowError, CopyError::CouldNotWait});
    to_closing();
    return steps;
}

void PendingCopy::closed() noexcept {
    if (state_ == State::Closing) state_ = State::Idle;
}

std::optional<CopyError> perform_copy_steps(PendingCopy& pc, CopySteps steps,
                                            CopyEffects& fx) {
    std::optional<CopyError> clipboard_error;
    std::optional<CopyError> step_error;
    bool ended = false;  // the steps ran the close tail's EnableOwner: the copy is over

    // Runs one list; a setup failure runs its own steps and drops the rest of this list.
    auto run = [&](const CopySteps& list, auto&& self) -> void {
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
            case CopyAction::EnableOwner:
                fx.enable_owner();
                ended = true;
                break;
            case CopyAction::CloseDialog: fx.close_dialog(); break;
            case CopyAction::RestoreFocus: fx.restore_focus(); break;
            case CopyAction::ShowError:
                if (!step_error) step_error = s.error;
                break;
            }
        }
    };
    run(steps, run);
    // Only a list that ran the close tail ends the copy. A nested interruption during Closing
    // gets {} from interrupted(); closing here would drop the guard while the outer tail runs.
    if (ended) pc.closed();
    return clipboard_error ? clipboard_error : step_error;
}

}  // namespace litepdf::ui
