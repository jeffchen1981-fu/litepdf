// Cross-page selection (#168): the TextSelection range shape, join_text, and
// the range builder (span_ends, materialize_span) in core/SelectionRange.
#include "core/Document.hpp"
#include "core/SelectionRange.hpp"
#include "core/TextSelection.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

using litepdf::core::PageSpan;
using litepdf::core::SelEnd;
using litepdf::core::TextSelection;
using litepdf::core::join_text;

TEST_CASE("SelectionRange join_text of an empty store is empty", "[core][selection][range]") {
    TextSelection s;
    CHECK(join_text(s).empty());
}

TEST_CASE("SelectionRange join_text of one span is that span's text", "[core][selection][range]") {
    TextSelection s;
    s.spans[9].text_utf8 = "only\r\nline two";
    CHECK(join_text(s) == "only\r\nline two");
}

TEST_CASE("SelectionRange join_text joins non-empty spans with one CRLF", "[core][selection][range]") {
    TextSelection s;
    s.spans[4].text_utf8 = "four";
    s.spans[2].text_utf8 = "two";     // inserted out of order on purpose
    s.spans[3].text_utf8 = "three";
    CHECK(join_text(s) == "two\r\nthree\r\nfour");
}

TEST_CASE("SelectionRange join_text skips empty spans between and at the ends", "[core][selection][range]") {
    TextSelection s;
    s.spans[1].text_utf8 = "";
    s.spans[2].text_utf8 = "a";
    s.spans[3].text_utf8 = "";
    s.spans[4].text_utf8 = "b";
    s.spans[5].text_utf8 = "";
    CHECK(join_text(s) == "a\r\nb");
}

TEST_CASE("SelectionRange accessors order the ends and look spans up", "[core][selection][range]") {
    TextSelection s;
    s.anchor = SelEnd{7, {1.0f, 2.0f}};
    s.extent = SelEnd{3, {4.0f, 5.0f}};
    s.spans[5] = PageSpan{};
    CHECK(s.lo_page() == 3);
    CHECK(s.hi_page() == 7);
    CHECK(s.span(5) != nullptr);
    CHECK(s.span(4) == nullptr);
}

// --- span_ends and materialize_span (Task 2) -------------------------------

using litepdf::core::Document;
using litepdf::core::Quad;
using litepdf::core::SelectMode;
using litepdf::core::SelPoint;
using litepdf::core::SpanEnds;
using litepdf::core::materialize_span;
using litepdf::core::span_ends;

namespace {

constexpr const char* kStrip1000 = "tests/fixtures/strip-1000.pdf";
constexpr const char* kSelection = "tests/fixtures/selection.pdf";

// selection.pdf pages (scripts/generate-selection-fixture.py).
constexpr int kTwoColumns = 0;
constexpr int kWideGap    = 1;   // LEFTRUN and RIGHTRUN on one baseline
constexpr int kBlank      = 2;   // no text
constexpr int kWords      = 3;   // alpha beta gamma / delta epsilon

Document open_fixture(const char* path) {
    Document doc;
    REQUIRE_FALSE(doc.open(std::filesystem::path(path)).has_value());
    return doc;
}

// Centre of the single whole-word hit for `word` on `page`
// (test_document_selection.cpp's helper).
SelPoint center_of_word(const Document& doc, std::size_t page, const char* word) {
    Document::SearchFlags flags;
    flags.match_case = true;
    flags.whole_word = true;
    const auto hits = doc.page_hits(page, word, flags);
    REQUIRE(hits.size() == 1);
    const auto& h = hits[0];
    return SelPoint{ (h.ul_x + h.ur_x + h.ll_x + h.lr_x) * 0.25f,
                     (h.ul_y + h.ur_y + h.ll_y + h.lr_y) * 0.25f };
}

struct Bracket { SelPoint first, last; };

Bracket full_range_of(const Document::TextPage& text) {
    Bracket b;
    REQUIRE(text.full_range(b.first, b.last));
    return b;
}

void check_point(SelPoint got, SelPoint want) {
    CHECK(got.x == Catch::Approx(want.x));
    CHECK(got.y == Catch::Approx(want.y));
}

bool same_quads(const std::vector<Quad>& a, const std::vector<Quad>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const Quad& p = a[i];
        const Quad& q = b[i];
        if (p.ul_x != q.ul_x || p.ul_y != q.ul_y || p.ur_x != q.ur_x || p.ur_y != q.ur_y
            || p.ll_x != q.ll_x || p.ll_y != q.ll_y || p.lr_x != q.lr_x || p.lr_y != q.lr_y) {
            return false;
        }
    }
    return true;
}

// Every page of [lo, hi] built by hand, as the canvas will: span_ends, then
// materialize_span, or an empty span when span_ends refuses (D3).
void build_spans(const Document& doc, TextSelection& sel, bool with_text) {
    sel.spans.clear();
    for (int p = sel.lo_page(); p <= sel.hi_page(); ++p) {
        const auto text = doc.text_page(static_cast<std::size_t>(p));
        REQUIRE(text.valid());
        SpanEnds e;
        sel.spans[p] = span_ends(sel, p, text, e)
                           ? materialize_span(text, e, sel.mode, with_text)
                           : PageSpan{};
    }
}

bool ends_with(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

}  // namespace

TEST_CASE("SelectionRange copy never ends in a line break", "[core][selection][range]") {
    // The premise of D6's one-CRLF join. A MuPDF upgrade that changes it must
    // fail here rather than double every page break.
    {
        const Document doc = open_fixture(kStrip1000);
        const auto text = doc.text_page(0);
        REQUIRE(text.valid());
        const Bracket b = full_range_of(text);
        CHECK(text.copy(b.first, b.last) == "Strip page 1 of 1000.");
    }
    const Document doc = open_fixture(kSelection);
    {
        const auto text = doc.text_page(kTwoColumns);
        REQUIRE(text.valid());
        const Bracket b = full_range_of(text);
        const std::string all = text.copy(b.first, b.last);
        REQUIRE_FALSE(all.empty());
        CHECK_FALSE(ends_with(all, "\r\n"));
        CHECK_FALSE(ends_with(all, "\n"));
    }
    {
        const auto text = doc.text_page(kWords);
        REQUIRE(text.valid());
        const Bracket b = full_range_of(text);
        const std::string part = text.copy(b.first, center_of_word(doc, kWords, "beta"));
        REQUIRE_FALSE(part.empty());
        CHECK_FALSE(ends_with(part, "\r\n"));
    }
}

TEST_CASE("SelectionRange span_ends covers same page forward backward and interior",
          "[core][selection][range]") {
    const Document doc = open_fixture(kStrip1000);
    const auto t3 = doc.text_page(3);
    const auto t4 = doc.text_page(4);
    const auto t5 = doc.text_page(5);
    REQUIRE(t3.valid());
    REQUIRE(t4.valid());
    REQUIRE(t5.valid());
    const Bracket b3 = full_range_of(t3);
    const Bracket b4 = full_range_of(t4);
    const Bracket b5 = full_range_of(t5);
    const SelPoint p{50.0f, 40.0f};
    const SelPoint q{120.0f, 60.0f};
    SpanEnds e;

    SECTION("same page") {
        TextSelection sel;
        sel.anchor = {3, p};
        sel.extent = {3, q};
        REQUIRE(span_ends(sel, 3, t3, e));
        check_point(e.a, p);
        check_point(e.b, q);
        // A page outside [lo, hi] has no part.
        CHECK_FALSE(span_ends(sel, 4, t4, e));
        CHECK_FALSE(span_ends(sel, 2, t3, e));
    }
    SECTION("forward") {
        TextSelection sel;
        sel.anchor = {3, p};
        sel.extent = {5, q};
        REQUIRE(span_ends(sel, 3, t3, e));
        check_point(e.a, p);
        check_point(e.b, b3.last);
        REQUIRE(span_ends(sel, 4, t4, e));
        check_point(e.a, b4.first);
        check_point(e.b, b4.last);
        REQUIRE(span_ends(sel, 5, t5, e));
        check_point(e.a, b5.first);
        check_point(e.b, q);
        CHECK_FALSE(span_ends(sel, 6, t5, e));
        CHECK_FALSE(span_ends(sel, 2, t3, e));
    }
    SECTION("backward") {
        TextSelection sel;
        sel.anchor = {5, q};
        sel.extent = {3, p};
        REQUIRE(span_ends(sel, 5, t5, e));
        check_point(e.a, b5.first);
        check_point(e.b, q);
        REQUIRE(span_ends(sel, 4, t4, e));
        check_point(e.a, b4.first);
        check_point(e.b, b4.last);
        REQUIRE(span_ends(sel, 3, t3, e));
        check_point(e.a, p);
        check_point(e.b, b3.last);
    }
}

TEST_CASE("SelectionRange span_ends on a text-less page needs full_range",
          "[core][selection][range]") {
    const Document doc = open_fixture(kSelection);
    const auto blank = doc.text_page(kBlank);
    REQUIRE(blank.valid());
    SpanEnds e;

    TextSelection forward;
    forward.anchor = {kWideGap, {10.0f, 10.0f}};
    forward.extent = {kWords, {10.0f, 10.0f}};
    CHECK_FALSE(span_ends(forward, kBlank, blank, e));

    TextSelection same;
    same.anchor = {kBlank, {100.0f, 100.0f}};
    same.extent = {kBlank, {100.0f, 100.0f}};
    CHECK(span_ends(same, kBlank, blank, e));
}

TEST_CASE("SelectionRange same-page span equals the direct snap path",
          "[core][selection][range]") {
    const Document doc = open_fixture(kSelection);
    const auto text = doc.text_page(kWords);
    REQUIRE(text.valid());
    const SelPoint a = center_of_word(doc, kWords, "beta");
    const SelPoint b = center_of_word(doc, kWords, "epsilon");

    for (const SelectMode mode : {SelectMode::Chars, SelectMode::Words, SelectMode::Lines}) {
        CAPTURE(static_cast<int>(mode));
        TextSelection sel;
        sel.anchor = {kWords, a};
        sel.extent = {kWords, b};
        sel.mode   = mode;
        SpanEnds e;
        REQUIRE(span_ends(sel, kWords, text, e));
        const PageSpan got = materialize_span(text, e, mode, true);

        const auto s = text.snap(a, b, mode);
        const auto want_quads = text.highlight(s.a, s.b);
        const auto want_text  = text.copy(s.a, s.b);
        REQUIRE_FALSE(want_text.empty());
        CHECK(same_quads(got.quads, want_quads));
        CHECK(got.text_utf8 == want_text);
    }
}

TEST_CASE("SelectionRange words snap each end on its own page", "[core][selection][range]") {
    const Document doc = open_fixture(kSelection);
    const SelPoint right = center_of_word(doc, kWideGap, "RIGHTRUN");
    const SelPoint beta  = center_of_word(doc, kWords, "beta");

    TextSelection forward;
    forward.anchor = {kWideGap, right};
    forward.extent = {kWords, beta};
    forward.mode   = SelectMode::Words;
    build_spans(doc, forward, true);
    REQUIRE(forward.spans.size() == 3);
    CHECK(forward.span(kWideGap)->text_utf8 == "RIGHTRUN");
    CHECK(forward.span(kBlank)->text_utf8.empty());
    CHECK(forward.span(kBlank)->quads.empty());
    CHECK(forward.span(kWords)->text_utf8 == "alpha beta");
    CHECK(join_text(forward) == "RIGHTRUN\r\nalpha beta");

    TextSelection backward;
    backward.anchor = {kWords, beta};
    backward.extent = {kWideGap, right};
    backward.mode   = SelectMode::Words;
    build_spans(doc, backward, true);
    CHECK(join_text(backward) == "RIGHTRUN\r\nalpha beta");
}

TEST_CASE("SelectionRange with_text false leaves the text empty", "[core][selection][range]") {
    const Document doc = open_fixture(kSelection);
    const auto text = doc.text_page(kWords);
    REQUIRE(text.valid());
    TextSelection sel;
    sel.anchor = {kWords, center_of_word(doc, kWords, "alpha")};
    sel.extent = {kWords, center_of_word(doc, kWords, "gamma")};
    SpanEnds e;
    REQUIRE(span_ends(sel, kWords, text, e));
    const PageSpan span = materialize_span(text, e, SelectMode::Chars, false);
    CHECK_FALSE(span.quads.empty());
    CHECK(span.text_utf8.empty());
}

TEST_CASE("SelectionRange a three-page forward range joins the pages in order",
          "[core][selection][range]") {
    const Document doc = open_fixture(kStrip1000);
    const auto t3 = doc.text_page(3);
    const auto t5 = doc.text_page(5);
    REQUIRE(t3.valid());
    REQUIRE(t5.valid());
    TextSelection sel;
    sel.anchor = {3, full_range_of(t3).first};
    sel.extent = {5, full_range_of(t5).last};
    build_spans(doc, sel, true);
    CHECK(join_text(sel)
          == "Strip page 4 of 1000.\r\nStrip page 5 of 1000.\r\nStrip page 6 of 1000.");
}

TEST_CASE("SelectionRange a text-less anchor page has no part of a cross-page range",
          "[core][selection][range]") {
    const Document doc = open_fixture(kSelection);
    const auto blank = doc.text_page(kBlank);
    const auto words = doc.text_page(kWords);
    REQUIRE(blank.valid());
    REQUIRE(words.valid());
    SpanEnds e;

    TextSelection forward;
    forward.anchor = {kBlank, {100.0f, 100.0f}};
    forward.extent = {kWords, center_of_word(doc, kWords, "beta")};
    CHECK_FALSE(span_ends(forward, kBlank, blank, e));
    REQUIRE(span_ends(forward, kWords, words, e));
    check_point(e.a, full_range_of(words).first);
    check_point(e.b, forward.extent.pt);
    build_spans(doc, forward, true);
    REQUIRE(forward.span(kBlank) != nullptr);
    CHECK(forward.span(kBlank)->quads.empty());
    CHECK(forward.span(kBlank)->text_utf8.empty());
    const std::string words_text = forward.spans.at(kWords).text_utf8;
    CHECK_FALSE(words_text.empty());
    CHECK(join_text(forward) == words_text);

    TextSelection backward;
    backward.anchor = {kBlank, {100.0f, 100.0f}};
    backward.extent = {kWideGap, center_of_word(doc, kWideGap, "RIGHTRUN")};
    CHECK_FALSE(span_ends(backward, kBlank, blank, e));
    build_spans(doc, backward, true);
    CHECK(join_text(backward) == backward.spans.at(kWideGap).text_utf8);
    CHECK_FALSE(join_text(backward).empty());
}

// --- whole selections (#258 D2, D5) ----------------------------------------

namespace {
constexpr const char* kSearch   = "tests/fixtures/search.pdf";      // 7 pages, all with text
constexpr const char* kPageSize = "tests/fixtures/page-size.pdf";   // 2 pages, no text
}  // namespace

TEST_CASE("SelectionRange whole gives every page in range its full bracket",
          "[core][selection][range]") {
    const Document doc = open_fixture(kSearch);
    TextSelection sel;
    sel.anchor.page = 0;
    sel.extent.page = 2;
    sel.whole = true;
    for (int p = 0; p <= 2; ++p) {
        const auto text = doc.text_page(static_cast<std::size_t>(p));
        REQUIRE(text.valid());
        SpanEnds e;
        REQUIRE(span_ends(sel, p, text, e));
        const Bracket want = full_range_of(text);
        check_point(e.a, want.first);
        check_point(e.b, want.last);
    }

    // One page: the full bracket, not the default points.
    TextSelection one;
    one.anchor.page = 1;
    one.extent.page = 1;
    one.whole = true;
    const auto t1 = doc.text_page(1);
    REQUIRE(t1.valid());
    SpanEnds e;
    REQUIRE(span_ends(one, 1, t1, e));
    const Bracket want = full_range_of(t1);
    check_point(e.a, want.first);
    check_point(e.b, want.last);
}

TEST_CASE("SelectionRange whole on a text-less page has no part", "[core][selection][range]") {
    const Document doc = open_fixture(kPageSize);
    const auto text = doc.text_page(0);
    REQUIRE(text.valid());
    TextSelection sel;
    sel.anchor.page = 0;
    sel.extent.page = 1;
    sel.whole = true;
    SpanEnds e;
    CHECK_FALSE(span_ends(sel, 0, text, e));
}

TEST_CASE("SelectionRange whole is checked before the same-page case", "[core][selection][range]") {
    const Document doc = open_fixture(kSearch);
    const auto text = doc.text_page(0);
    REQUIRE(text.valid());
    TextSelection sel;
    sel.anchor = {0, {1.0f, 1.0f}};
    sel.extent = {0, {2.0f, 2.0f}};
    sel.whole = true;
    SpanEnds e;
    REQUIRE(span_ends(sel, 0, text, e));
    const Bracket want = full_range_of(text);
    check_point(e.a, want.first);
    check_point(e.b, want.last);
}

TEST_CASE("SelectionRange complete counts every page in range", "[core][selection][range]") {
    TextSelection s;
    s.anchor.page = 0;
    s.extent.page = 2;
    s.whole = true;
    CHECK_FALSE(s.complete());
    s.spans[0];
    s.spans[2];
    CHECK_FALSE(s.complete());
    s.spans[1];
    CHECK(s.complete());
    TextSelection empty;   // pages -1
    CHECK_FALSE(empty.complete());
}

TEST_CASE("SelectionRange a whole range joins its pages in order", "[core][selection][range]") {
    const Document doc = open_fixture(kSearch);
    TextSelection sel;
    sel.anchor.page = 0;
    sel.extent.page = 2;
    sel.whole = true;
    std::vector<std::string> texts(3);
    for (const int p : {2, 0, 1}) {   // landing order is not page order
        const auto text = doc.text_page(static_cast<std::size_t>(p));
        REQUIRE(text.valid());
        SpanEnds e;
        REQUIRE(span_ends(sel, p, text, e));
        sel.spans[p] = materialize_span(text, e, SelectMode::Chars, true);
        texts[static_cast<std::size_t>(p)] = sel.spans[p].text_utf8;
        CHECK_FALSE(texts[static_cast<std::size_t>(p)].empty());
    }
    CHECK(sel.complete());
    CHECK(join_text(sel) == texts[0] + "\r\n" + texts[1] + "\r\n" + texts[2]);
}
