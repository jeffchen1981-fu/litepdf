// #274: the find bar's "current / total" text and its edit width.

#include "ui/detail/FindBarMath.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>

using litepdf::core::SearchSession;
using litepdf::ui::find_counter_text;
using litepdf::ui::find_edit_width;

namespace {
SearchSession::Progress at(std::optional<std::size_t> current, std::size_t total,
                           bool complete) {
    return SearchSession::Progress{current, total, complete};
}
}  // namespace

// CHECK on a bool: Catch2 cannot print a std::wstring.
TEST_CASE("FindBarMath: counter shows the current hit and the total", "[ui][find]") {
    CHECK((find_counter_text(at(0, 57, true)) == L"1 / 57"));
    CHECK((find_counter_text(at(56, 57, true)) == L"57 / 57"));
    CHECK((find_counter_text(at(2, 57, false)) == L"3 / 57\u2026"));
}

TEST_CASE("FindBarMath: counter without a current hit shows the total", "[ui][find]") {
    CHECK((find_counter_text(at(std::nullopt, 57, true)) == L"57 hits"));
    CHECK((find_counter_text(at(std::nullopt, 1, true)) == L"1 hit"));
    CHECK((find_counter_text(at(std::nullopt, 57, false)) == L"57 hits\u2026"));
}

TEST_CASE("FindBarMath: counter without hits", "[ui][find]") {
    CHECK((find_counter_text(at(std::nullopt, 0, true)) == L""));
    CHECK((find_counter_text(at(std::nullopt, 0, false)) == L"\u2026"));
}

TEST_CASE("FindBarMath: the edit gives up width on a narrow canvas", "[ui][find]") {
    // full 180, least 120, bar 500 + margin 16 = 516 needed.
    CHECK(find_edit_width(180, 120, 500, 16, 900) == 180);
    CHECK(find_edit_width(180, 120, 500, 16, 516) == 180);
    CHECK(find_edit_width(180, 120, 500, 16, 496) == 160);
    CHECK(find_edit_width(180, 120, 500, 16, 300) == 120);
    CHECK(find_edit_width(180, 120, 500, 16, 0) == 120);
}
