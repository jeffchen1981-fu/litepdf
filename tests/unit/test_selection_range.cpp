// Cross-page selection (#168): the TextSelection range shape, join_text, and
// the range builder (span_ends, materialize_span) in core/SelectionRange.
#include "core/TextSelection.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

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
