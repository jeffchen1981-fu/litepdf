// #272: the snippet a search result carries. The first group runs the real page
// search on tests/fixtures/snippet.pdf (scripts/generate-snippet-fixture.py
// documents each page). The second cuts from a hand-built character map, for text
// the base PDF fonts cannot draw.
#include "core/Document.hpp"
#include "core/detail/HitSnippet.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <thread>
#include <vector>

using namespace litepdf::core;

namespace {

#define ELLIPSIS "\xE2\x80\xA6"   // U+2026

constexpr const char* kFixture = "tests/fixtures/snippet.pdf";

std::vector<std::string> snippets(std::size_t page, const std::string& needle,
                                  Document::SearchFlags flags = {}) {
    Document doc;
    REQUIRE_FALSE(doc.open(kFixture).has_value());
    std::vector<std::string> out;
    for (const auto& h : doc.page_hits(page, needle, flags)) out.push_back(h.snippet_utf8);
    return out;
}

using Strings = std::vector<std::string>;

std::string utf8(char32_t c) {
    char buf[8];
    return std::string(buf, static_cast<std::size_t>(fz_runetochar(buf, static_cast<int>(c))));
}

// Word `i` of fixture page 6: "hit000", "hit001" and so on.
std::string numbered_hit(int i) {
    std::string digits = std::to_string(i);
    return "hit" + std::string(3 - digits.size(), '0') + digits;
}

// The snippet of text[begin..end] (inclusive). A 0 in `text` stands for a map
// entry with no character, as MuPDF makes for a line break.
std::string cut(const std::u32string& text, int begin, int end) {
    std::vector<fz_stext_char> chars(text.size());
    std::vector<fz_stext_position> map(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        chars[i].c = static_cast<int>(text[i]);
        if (text[i] != 0) map[i].ch = &chars[i];
    }
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    REQUIRE(ctx != nullptr);
    fz_buffer* buf = nullptr;
    bool ok = true;
    fz_var(buf);
    fz_var(ok);
    fz_try(ctx) {
        buf = fz_new_buffer(ctx, 64);
        detail::append_hit_snippet(ctx, buf, map.data(), static_cast<int>(map.size()),
                                   begin, end);
    }
    fz_catch(ctx) {
        fz_convert_error(ctx, nullptr);
        ok = false;
    }
    std::string out;
    if (ok) {
        unsigned char* data = nullptr;
        const std::size_t n = fz_buffer_storage(ctx, buf, &data);
        out.assign(reinterpret_cast<const char*>(data), n);
    }
    fz_drop_buffer(ctx, buf);
    fz_drop_context(ctx);
    REQUIRE(ok);
    return out;
}

}  // namespace

TEST_CASE("HitSnippet: a match at the start of the page", "[document][search][snippet]") {
    CHECK(snippets(0, "Alpha") == Strings{"Alpha begins this pa" ELLIPSIS});
}

TEST_CASE("HitSnippet: a match at the end of the page", "[document][search][snippet]") {
    CHECK(snippets(0, "omega") == Strings{ELLIPSIS "y last word is omega"});
}

TEST_CASE("HitSnippet: the page text is shown and not the query", "[document][search][snippet]") {
    CHECK(snippets(0, "ALPHA") == Strings{"Alpha begins this pa" ELLIPSIS});
    CHECK(snippets(0, "o.eg.", {false, false, true}) == Strings{ELLIPSIS "y last word is omega"});
    CHECK(snippets(0, "omega", {false, true, false}) == Strings{ELLIPSIS "y last word is omega"});
}

// One match, two quads: both rows show the whole match, with the line end as a space.
TEST_CASE("HitSnippet: every row of a wrapped match shows the whole match",
          "[document][search][snippet]") {
    const std::string want = ELLIPSIS "text ends with wrapped phrase and then goes" ELLIPSIS;
    CHECK(snippets(1, "wrapped phrase") == Strings{want, want});
    CHECK(snippets(1, "wr\\w+ phr\\w+", {false, false, true}) == Strings{want, want});
}

TEST_CASE("HitSnippet: a word hyphenated over a line end is shown joined",
          "[document][search][snippet]") {
    const std::string want = ELLIPSIS "e ends with an example of a broken wo" ELLIPSIS;
    CHECK(snippets(2, "example") == Strings{want, want});
}

TEST_CASE("HitSnippet: CJK text is cut on whole characters", "[document][search][snippet]") {
    const std::string needle = utf8(0x4E2D) + utf8(0x6587);
    std::string want = ELLIPSIS;
    for (char32_t c = 0x4E05; c <= 0x4E13; ++c) want += utf8(c);
    want += needle;
    for (char32_t c = 0x5200; c <= 0x520E; ++c) want += utf8(c);
    want += ELLIPSIS;
    CHECK(snippets(3, needle) == Strings{want});
}

TEST_CASE("HitSnippet: two matches on one page show their own text",
          "[document][search][snippet]") {
    CHECK(snippets(4, "needle") == Strings{
        ELLIPSIS "ill find a red needle under the bed." ELLIPSIS,
        ELLIPSIS "is also a blue needle in the box."});
}

// MuPDF searches U+2026 as three dots: three matches on one page character.
TEST_CASE("HitSnippet: matches that share one character all carry their text",
          "[document][search][snippet]") {
    const std::string want = "Wait" ELLIPSIS " done";
    CHECK(snippets(5, ".") == Strings{want, want, want});
}

// #273: a page used to keep its first 256 rows and drop the rest.
TEST_CASE("HitSnippet: a page with more than 256 matches gives every match",
          "[document][search][snippet]") {
    const Strings got = snippets(6, "hit");
    REQUIRE(got.size() == 360);
    for (int i = 0; i < 360; ++i) {
        CAPTURE(i);
        const std::string& row = got[static_cast<std::size_t>(i)];
        if (i < 3 || i > 357) {   // near a page end less text is cut
            CHECK(row.find(numbered_hit(i)) != std::string::npos);
            continue;
        }
        CHECK(row == ELLIPSIS + numbered_hit(i - 2) + " " + numbered_hit(i - 1) + " "
                         + numbered_hit(i) + " " + numbered_hit(i + 1) + " "
                         + numbered_hit(i + 2).substr(0, 4) + ELLIPSIS);
    }
}

// A digit, then the next word: 359 matches, and the 29 that wrap have two rows.
TEST_CASE("HitSnippet: wrapped matches past 256 rows keep both rows",
          "[document][search][snippet]") {
    const Strings got = snippets(6, "[0-9] hit", {false, false, true});
    REQUIRE(got.size() == 359 + 29);
    std::size_t row = 0;
    for (int i = 0; i < 359; ++i) {
        CAPTURE(i);
        const std::string want = numbered_hit(i) + " " + numbered_hit(i + 1);
        const int rows = i % 12 == 11 ? 2 : 1;
        for (int r = 0; r < rows; ++r) {
            CHECK(got[row++].find(want) != std::string::npos);
        }
    }
}

// The regex recurses once per character after the open quote. MuPDF gives up at
// its depth limit, which the thread's stack must be large enough to reach, and
// the matches found before that are kept.
TEST_CASE("HitSnippet: a regex that fails late on a page keeps its matches",
          "[document][search][snippet]") {
    std::size_t rows = 0;
    std::thread worker([&] {   // as in the app: a search runs on a worker
        Document doc;
        if (doc.open(kFixture).has_value()) return;
        rows = doc.page_hits(7, "\"[^\"]*\"", {false, false, true}).size();
    });
    worker.join();
    CHECK(rows == 300);
}

TEST_CASE("HitSnippet: characters outside the BMP stay whole", "[search][snippet]") {
    // U+20000.. is CJK Extension B: a surrogate pair each in UTF-16.
    std::u32string text;
    for (char32_t i = 0; i < 40; ++i) text += static_cast<char32_t>(0x20000 + i);
    std::string want = ELLIPSIS;
    for (char32_t i = 5; i <= 35; ++i) want += utf8(0x20000 + i);
    want += ELLIPSIS;
    CHECK(cut(text, 20, 20) == want);
}

TEST_CASE("HitSnippet: a cut keeps a combining mark with its base", "[search][snippet]") {
    // Before: the 15th character back is the mark, so the cut moves past it.
    CHECK(cut(U"ae\u0301bcdefghijklmnoX", 17, 17) == ELLIPSIS "bcdefghijklmnoX");
    // After: the mark right behind the 15th character comes along.
    CHECK(cut(U"Xabcdefghijklmne\u0301z", 0, 0) == "Xabcdefghijklmne\xCC\x81" ELLIPSIS);
}

TEST_CASE("HitSnippet: blanks and controls become one space", "[search][snippet]") {
    const std::u32string text{U'a', 0, U' ', U'\t', U'b', U'\u3000', U'X', U'\n', 0x01, U'c', 0, 0};
    CHECK(cut(text, 6, 6) == "a b X c");
    // A long gap counts as one character of context, so the text behind it shows.
    CHECK(cut(U"left" + std::u32string(40, U' ') + U"X", 44, 44) == "left X");
    CHECK(cut(U"X" + std::u32string(40, U' ') + U"right", 0, 0) == "X right");
}

TEST_CASE("HitSnippet: a very long match is cut at the end", "[search][snippet]") {
    const std::u32string text(500, U'm');
    CHECK(cut(text, 0, 499)
          == std::string(static_cast<std::size_t>(detail::kSnippetMaxMatch), 'm') + ELLIPSIS);
}

TEST_CASE("HitSnippet: a long blank run does not use up the match limit",
          "[search][snippet]") {
    const std::u32string text = std::u32string(200, U' ') + U"needle and more";
    CHECK(cut(text, 0, 205) == "needle and more");
}

TEST_CASE("HitSnippet: a lone surrogate becomes the replacement character",
          "[search][snippet]") {
    std::u32string text = U"aXb";
    text[0] = static_cast<char32_t>(0xD800);
    CHECK(cut(text, 1, 1) == "\xEF\xBF\xBD" "Xb");
}
