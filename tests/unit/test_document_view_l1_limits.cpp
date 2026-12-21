// #55 PR 2 Task 5: DocumentView reports the L1 limits it was constructed with,
// so the strip scheduler reads them from the view instead of hard-coding them
// (spec 5.2: "l1_capacity - |V| entries free and l1_budget - bytes(V) bytes free").

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <utility>

#include "app/SearchDispatcher.hpp"
#include "core/Document.hpp"
#include "core/DocumentView.hpp"
#include "core/PageCache.hpp"
#include "ui/detail/EffectiveLayout.hpp"

using litepdf::app::InlineDispatcher;
using litepdf::core::Document;
using litepdf::core::DocumentView;

namespace {
constexpr const char* kFixture = "tests/fixtures/selection.pdf";
}  // namespace

TEST_CASE("DocumentView: l1 limits report the constructor values", "[core][view][strip]") {
    InlineDispatcher disp;

    SECTION("explicit capacity and budget") {
        Document doc;
        REQUIRE_FALSE(doc.open(kFixture).has_value());
        const std::size_t budget = std::size_t{64} << 20;
        DocumentView view(std::move(doc), disp, std::nullopt,
                          /*workers*/ 1, /*l1*/ 3, /*l2*/ 10, budget);
        CHECK(view.l1_capacity() == 3);
        CHECK(view.l1_budget_bytes() == budget);
    }

    SECTION("defaults") {
        Document doc;
        REQUIRE_FALSE(doc.open(kFixture).has_value());
        DocumentView view(std::move(doc), disp);
        CHECK(view.l1_capacity() == 5);
        CHECK(view.l1_budget_bytes() == litepdf::core::kDefaultL1BudgetBytes);
    }
}

// (#167) EffectiveLayout.hpp stays free of Win32, so it names its own one-column
// cap; this ties it to the view's default.
static_assert(litepdf::ui::kOneColumnL1Capacity == DocumentView::kDefaultL1Capacity,
              "l1_capacity_for's one-column cap must match DocumentView's default");

TEST_CASE("DocumentView: set_l1_capacity changes the reported cap", "[core][view][strip]") {
    InlineDispatcher disp;
    Document doc;
    REQUIRE_FALSE(doc.open(kFixture).has_value());
    DocumentView view(std::move(doc), disp);
    view.set_l1_capacity(10);
    CHECK(view.l1_capacity() == 10);
    view.set_l1_capacity(5);
    CHECK(view.l1_capacity() == 5);
}
