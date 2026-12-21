#pragma once
// PendingCopy: the pure state machine of a Copy that has to wait for background text
// extraction (#258 D14, spec 3.5 / 3.6). No Win32 here: MainWindow turns each CopyStep into one
// call through a CopyEffects implementation, and every rule is a unit test.

#include <cstdint>
#include <optional>
#include <vector>

namespace litepdf::ui {

// The progress dialog appears when the copy is still incomplete after this long (spec 3.5).
inline constexpr std::uint64_t kCopyDialogDelayMs = 400;

enum class CopyError { NoMemory, ClipboardUnavailable, CouldNotWait };

enum class CopyAction {
    BeginWait,       // save focus, clear focus, disable the owner
    StartTimer,
    ShowDialog,
    UpdateProgress,
    WriteClipboard,
    StopTimer,
    EnableOwner,     // before CloseDialog: PrintProgressDlg::close's order
    CloseDialog,
    RestoreFocus,
    ShowError,       // never an effect call: perform_copy_steps returns the error instead
};

struct CopyStep {
    CopyAction action;
    CopyError error = CopyError::NoMemory;  // meaningful for ShowError only
    friend bool operator==(const CopyStep& a, const CopyStep& b) noexcept {
        return a.action == b.action && a.error == b.error;
    }
};

// Compare-only token (never dereferenced after a pump) plus the selection generation (D14).
struct CopyIdentity {
    const void* view = nullptr;
    std::uint64_t generation = 0;
};

enum class LandedOutcome { Running, CompleteText, CompleteEmpty, Failed };

struct CopyProgress {
    int landed = 0;
    int total = 0;
};

class PendingCopy {
public:
    // Waiting only.
    bool active() const noexcept { return state_ == State::Waiting; }
    // Idle only: Closing still refuses, because EmptyClipboard and EnableWindow send messages
    // and a sent message can re-enter.
    bool allows_command() const noexcept { return state_ == State::Idle; }
    bool translates_accelerators() const noexcept { return state_ == State::Idle; }
    bool dialog_shown() const noexcept { return dialog_shown_; }
    // The live copy's serial; 0 when no copy is waiting.
    std::uint32_t serial() const noexcept { return active() ? serial_ : 0; }
    CopyIdentity identity() const noexcept { return id_; }
    CopyProgress progress() const noexcept { return progress_; }

    std::vector<CopyStep> start(CopyIdentity id, bool print_running, CopyProgress p,
                                std::uint64_t now_ms);
    std::vector<CopyStep> tick(std::uint64_t now_ms);
    std::vector<CopyStep> landed(CopyIdentity from, LandedOutcome o, CopyProgress p,
                                 std::uint64_t now_ms);
    std::vector<CopyStep> cancel(std::uint32_t serial);
    std::vector<CopyStep> interrupted();
    // `dialog_failed`: the failure was show_dialog itself, so there is no dialog to close.
    std::vector<CopyStep> setup_failed(bool dialog_failed = false);
    // Closing -> Idle. perform_copy_steps calls it after the last step.
    void closed() noexcept;

private:
    enum class State { Idle, Waiting, Closing };
    // Every method builds its whole returned vector first, then changes state ("build, then
    // commit"): a bad_alloc leaves the object as it was, never Waiting/Closing without steps.
    static std::vector<CopyStep> close_tail(bool dialog_shown);  // touches no state
    void to_closing() noexcept;                                  // Waiting -> Closing
    bool due(std::uint64_t now_ms) const noexcept {
        return now_ms >= start_ms_ && now_ms - start_ms_ >= kCopyDialogDelayMs;
    }

    State state_ = State::Idle;
    bool dialog_shown_ = false;
    std::uint32_t serial_ = 0;
    std::uint64_t start_ms_ = 0;
    CopyIdentity id_{};
    CopyProgress progress_{};
};

struct CopyEffects {  // MainWindow implements it; tests fake it
    // Every member is noexcept: a throw between begin_wait and enable_owner would leave the
    // owner disabled. An implementation catches its own failures and reports them by result.
    virtual ~CopyEffects() = default;
    virtual void begin_wait() noexcept = 0;   // save GetFocus, SetFocus(nullptr), disable owner
    virtual bool start_timer() noexcept = 0;  // false: could not
    virtual bool show_dialog() noexcept = 0;  // false: could not (allocation included)
    virtual void update_progress(CopyProgress p) noexcept = 0;
    virtual std::optional<CopyError> write_clipboard() noexcept = 0;
    virtual void stop_timer() noexcept = 0;
    virtual void enable_owner() noexcept = 0;
    virtual void close_dialog() noexcept = 0;
    virtual void restore_focus() noexcept = 0;
};

// Runs `steps` in order. A start_timer or show_dialog that fails feeds setup_failed(), runs its
// steps, and drops the rest of the original steps. After the last step, a copy left Closing is
// closed() (so commands stay refused through WriteClipboard and the close tail); a list that did
// not end the copy (a nested interruption's empty list during Closing) leaves the state alone.
// Never shows a
// box: returns the one error to show, which the caller shows LAST (D12 step 5): a write_clipboard
// error, else a ShowError step's (including setup failure's CouldNotWait).
std::optional<CopyError> perform_copy_steps(PendingCopy& pc, std::vector<CopyStep> steps,
                                            CopyEffects& fx);

}  // namespace litepdf::ui
