// #258 PR 2: PendingCopy, the pure state machine of a copy that waits (spec 3.5, 3.6, 5.3).
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "ui/PendingCopy.hpp"

using namespace litepdf::ui;

namespace Catch {
template <>
struct StringMaker<CopyStep> {
    static std::string convert(const CopyStep& s) {
        static const char* const names[] = {"BeginWait",      "StartTimer", "ShowDialog",
                                            "UpdateProgress", "WriteClipboard", "StopTimer",
                                            "EnableOwner",    "CloseDialog", "RestoreFocus",
                                            "ShowError"};
        std::string out = names[static_cast<int>(s.action)];
        if (s.action == CopyAction::ShowError) out += "(" + std::to_string(static_cast<int>(s.error)) + ")";
        return out;
    }
};
}  // namespace Catch

namespace {

constexpr std::uint64_t t0 = 1000;
using Steps = CopySteps;

Steps close_tail(bool shown) {
    Steps s{{CopyAction::StopTimer}, {CopyAction::EnableOwner}};
    if (shown) s.push_back({CopyAction::CloseDialog});
    s.push_back({CopyAction::RestoreFocus});
    return s;
}

Steps cat(Steps a, const Steps& b) {
    a.append(b);
    return a;
}

int view_a = 0;
int view_b = 0;
const CopyIdentity id_a{&view_a, 1};

// A started copy on view_a.
struct Started {
    PendingCopy pc;
    Started() { pc.start(id_a, false, {1, 3}, t0); }
};

struct FakeEffects final : CopyEffects {
    PendingCopy* pc = nullptr;
    std::vector<std::string> log;
    bool timer_ok = true;
    bool dialog_ok = true;
    std::optional<CopyError> clipboard_result;
    bool allows_during_write = true;  // recorded: must turn false

    void begin_wait() noexcept override { log.push_back("begin_wait"); }
    bool start_timer() noexcept override { log.push_back("start_timer"); return timer_ok; }
    bool show_dialog() noexcept override { log.push_back("show_dialog"); return dialog_ok; }
    void update_progress(CopyProgress) noexcept override { log.push_back("update_progress"); }
    std::optional<CopyError> write_clipboard() noexcept override {
        log.push_back("write_clipboard");
        if (pc) allows_during_write = pc->allows_command();
        return clipboard_result;
    }
    void stop_timer() noexcept override { log.push_back("stop_timer"); }
    void enable_owner() noexcept override { log.push_back("enable_owner"); }
    void close_dialog() noexcept override { log.push_back("close_dialog"); }
    void restore_focus() noexcept override { log.push_back("restore_focus"); }
    bool has(const std::string& s) const {
        for (const auto& l : log) if (l == s) return true;
        return false;
    }
};

}  // namespace

TEST_CASE("PendingCopy start is refused while printing", "[ui][copy]") {
    PendingCopy pc;
    CHECK(pc.start(id_a, true, {1, 3}, t0).empty());
    CHECK_FALSE(pc.active());
    CHECK(pc.allows_command());
}

TEST_CASE("PendingCopy start begins the wait and refuses commands and accelerators", "[ui][copy]") {
    PendingCopy pc;
    CHECK(pc.start(id_a, false, {1, 3}, t0) == Steps{{CopyAction::BeginWait}, {CopyAction::StartTimer}});
    CHECK(pc.active());
    CHECK_FALSE(pc.allows_command());
    CHECK_FALSE(pc.translates_accelerators());
    CHECK(pc.serial() != 0);
    CHECK(pc.start(id_a, false, {1, 3}, t0).empty());
}

TEST_CASE("PendingCopy completion before 400 ms shows no dialog", "[ui][copy]") {
    Started s;
    CHECK(s.pc.tick(t0 + 399).empty());
    CHECK(s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 399) ==
          cat({{CopyAction::WriteClipboard}}, close_tail(false)));
}

TEST_CASE("PendingCopy completion after 400 ms shows then closes the dialog", "[ui][copy]") {
    Started s;
    CHECK(s.pc.tick(t0 + 400) == Steps{{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}});
    CHECK(s.pc.dialog_shown());
    CHECK(s.pc.tick(t0 + 450).empty());
    CHECK(s.pc.landed(id_a, LandedOutcome::Running, {2, 3}, t0 + 450) ==
          Steps{{CopyAction::UpdateProgress}});
    CHECK(s.pc.progress().landed == 2);
    CHECK(s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 500) ==
          cat({{CopyAction::WriteClipboard}}, close_tail(true)));
}

TEST_CASE("PendingCopy the drain also shows the dialog at 400 ms", "[ui][copy]") {
    Started s;
    CHECK(s.pc.landed(id_a, LandedOutcome::Running, {1, 3}, t0 + 399).empty());
    CHECK(s.pc.landed(id_a, LandedOutcome::Running, {1, 3}, t0 + 500) ==
          Steps{{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}});
}

TEST_CASE("PendingCopy completed empty closes without writing", "[ui][copy]") {
    Started s;
    CHECK(s.pc.landed(id_a, LandedOutcome::CompleteEmpty, {3, 3}, t0 + 10) == close_tail(false));
    CHECK_FALSE(s.pc.active());
}

TEST_CASE("PendingCopy failed closes then shows the error", "[ui][copy]") {
    Started s;
    CHECK(s.pc.landed(id_a, LandedOutcome::Failed, {1, 3}, t0 + 10) ==
          cat(close_tail(false), {{CopyAction::ShowError, CopyError::NoMemory}}));
}

TEST_CASE("PendingCopy cancel closes and leaves the clipboard alone", "[ui][copy]") {
    Started s;
    const std::uint32_t serial = s.pc.serial();
    CHECK(s.pc.cancel(serial + 1).empty());
    CHECK(s.pc.active());
    CHECK(s.pc.cancel(serial) == close_tail(false));
    CHECK_FALSE(s.pc.active());
    CHECK(s.pc.cancel(serial).empty());  // a late cancel
}

TEST_CASE("PendingCopy a newer generation closes the copy", "[ui][copy]") {
    for (LandedOutcome o : {LandedOutcome::Running, LandedOutcome::CompleteText,
                            LandedOutcome::CompleteEmpty, LandedOutcome::Failed}) {
        Started s;
        CHECK(s.pc.landed({&view_a, 2}, o, {3, 3}, t0 + 10) == close_tail(false));
        CHECK_FALSE(s.pc.active());
    }
}

TEST_CASE("PendingCopy a newer generation while the dialog shows closes the dialog",
          "[ui][copy]") {
    Started s;
    CHECK(s.pc.tick(t0 + 400) == Steps{{CopyAction::ShowDialog}, {CopyAction::UpdateProgress}});
    CHECK(s.pc.dialog_shown());
    CHECK(s.pc.landed({&view_a, 2}, LandedOutcome::Running, {3, 3}, t0 + 450) == close_tail(true));
    CHECK_FALSE(s.pc.active());
}

TEST_CASE("PendingCopy ignores a landed input from another view or an older generation",
          "[ui][copy]") {
    PendingCopy pc;
    pc.start({&view_a, 1}, false, {1, 3}, t0);
    CHECK(pc.landed({&view_b, 1}, LandedOutcome::CompleteText, {3, 3}, t0 + 10).empty());
    CHECK(pc.landed({&view_a, 0}, LandedOutcome::CompleteText, {3, 3}, t0 + 10).empty());
    CHECK(pc.active());
}

TEST_CASE("PendingCopy each interruption cancels the copy", "[ui][copy]") {
    // One function serves every entry point of spec 3.6; the sections name the hooks Task 6 wires.
    const char* hooks[] = {"WM_DESTROY",         "WM_QUERYENDSESSION", "WM_ENDSESSION",
                           "WM_USER_OPEN_OK",    "WM_USER_OPEN_FAILED", "WM_USER_PASSWORD_PROMPT",
                           "WM_DROPFILES",       "tab close"};
    for (const char* hook : hooks) {
        DYNAMIC_SECTION(hook) {
            Started s;
            CHECK(s.pc.interrupted() == close_tail(false));
            CHECK_FALSE(s.pc.active());
            CHECK(s.pc.interrupted().empty());
            s.pc.closed();
            CHECK(s.pc.allows_command());
            CHECK(s.pc.interrupted().empty());
        }
    }
}

TEST_CASE("PendingCopy setup failure closes and reports", "[ui][copy]") {
    Started s;
    CHECK(s.pc.setup_failed() == cat(close_tail(false), {{CopyAction::ShowError, CopyError::CouldNotWait}}));
    CHECK_FALSE(s.pc.active());
    CHECK(s.pc.setup_failed().empty());
}

TEST_CASE("PendingCopy commands stay refused until the close tail has run", "[ui][copy]") {
    SECTION("state") {
        Started s;
        const Steps steps = s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 10);
        CHECK_FALSE(s.pc.active());
        CHECK_FALSE(s.pc.allows_command());
        CHECK_FALSE(s.pc.translates_accelerators());
        CHECK(s.pc.start(id_a, false, {1, 3}, t0 + 20).empty());
        CHECK(s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 20).empty());
        CHECK(s.pc.cancel(1).empty());
        CHECK(s.pc.interrupted().empty());
        s.pc.closed();
        CHECK(s.pc.allows_command());
        CHECK(s.pc.translates_accelerators());
        CHECK_FALSE(steps.empty());
    }
    SECTION("perform") {
        Started s;
        FakeEffects fx;
        fx.pc = &s.pc;
        const Steps steps = s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 10);
        CHECK_FALSE(perform_copy_steps(s.pc, steps, fx).has_value());
        CHECK_FALSE(fx.allows_during_write);
        CHECK(s.pc.allows_command());
    }
}

TEST_CASE("PendingCopy a nested interruption during the close keeps commands refused",
          "[ui][copy]") {
    int tok = 0;
    PendingCopy pc;
    FakeEffects fake;
    pc.start({&tok, 1}, false, {0, 2}, 0);
    const Steps steps = pc.landed({&tok, 1}, LandedOutcome::CompleteText, {2, 2}, 0);
    // A sent message arrives while the outer close tail is still running.
    perform_copy_steps(pc, pc.interrupted(), fake);
    CHECK_FALSE(pc.allows_command());
    perform_copy_steps(pc, steps, fake);
    CHECK(pc.allows_command());
}

TEST_CASE("PendingCopy perform shows a clipboard failure once and last", "[ui][copy]") {
    Started s;
    FakeEffects fx;
    fx.clipboard_result = CopyError::ClipboardUnavailable;
    const Steps steps = s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 10);
    CHECK(perform_copy_steps(s.pc, steps, fx) == CopyError::ClipboardUnavailable);
    REQUIRE_FALSE(fx.log.empty());
    CHECK(fx.log.back() == "restore_focus");
}

TEST_CASE("PendingCopy perform reports a failed extraction once", "[ui][copy]") {
    Started s;
    FakeEffects fx;
    const Steps steps = s.pc.landed(id_a, LandedOutcome::Failed, {1, 3}, t0 + 10);
    CHECK(perform_copy_steps(s.pc, steps, fx) == CopyError::NoMemory);
    CHECK_FALSE(fx.has("write_clipboard"));
    CHECK(fx.log.back() == "restore_focus");
    CHECK(s.pc.allows_command());
}

TEST_CASE("PendingCopy perform shows a join failure once", "[ui][copy]") {
    // MainWindow's bad_alloc from join_text comes back as write_clipboard()'s NoMemory.
    Started s;
    FakeEffects fx;
    fx.clipboard_result = CopyError::NoMemory;
    const Steps steps = s.pc.landed(id_a, LandedOutcome::CompleteText, {3, 3}, t0 + 10);
    for (const CopyStep& st : steps) CHECK(st.action != CopyAction::ShowError);
    CHECK(perform_copy_steps(s.pc, steps, fx) == CopyError::NoMemory);
}

TEST_CASE("PendingCopy perform turns a failed timer into a setup failure", "[ui][copy]") {
    SECTION("timer") {
        PendingCopy pc;
        FakeEffects fx;
        fx.timer_ok = false;
        const Steps steps = pc.start(id_a, false, {1, 3}, t0);
        CHECK(perform_copy_steps(pc, steps, fx) == CopyError::CouldNotWait);
        CHECK_FALSE(pc.active());
        CHECK(pc.allows_command());
        REQUIRE(fx.has("begin_wait"));
        CHECK(fx.has("enable_owner"));
        CHECK(fx.log.back() == "restore_focus");
        CHECK_FALSE(fx.has("close_dialog"));
    }
    SECTION("dialog") {
        Started s;
        FakeEffects fx;
        fx.dialog_ok = false;
        const Steps steps = s.pc.tick(t0 + 400);
        CHECK(perform_copy_steps(s.pc, steps, fx) == CopyError::CouldNotWait);
        CHECK_FALSE(s.pc.active());
        CHECK(s.pc.allows_command());
        CHECK_FALSE(fx.has("update_progress"));  // the rest of the original steps is dropped
        CHECK_FALSE(fx.has("close_dialog"));     // no dialog came up
        CHECK(fx.has("enable_owner"));
        CHECK(fx.log.back() == "restore_focus");
    }
}

TEST_CASE("PendingCopy step lists are noexcept", "[ui][copy]") {
    PendingCopy pc;
    STATIC_REQUIRE(noexcept(pc.start(id_a, false, CopyProgress{1, 3}, 0)));
    STATIC_REQUIRE(noexcept(pc.tick(0)));
    STATIC_REQUIRE(noexcept(pc.landed(id_a, LandedOutcome::Running, CopyProgress{1, 3}, 0)));
    STATIC_REQUIRE(noexcept(pc.cancel(1)));
    STATIC_REQUIRE(noexcept(pc.interrupted()));
    STATIC_REQUIRE(noexcept(pc.setup_failed()));
    STATIC_REQUIRE(std::is_trivially_copyable_v<CopySteps>);
}
