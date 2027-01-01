// #276: /ViewerPreferences /Direction, read at open and after a password. The read
// can make MuPDF repair a damaged file, which can change its page tree, so these
// tests also pin that it comes before the page count and that every copy of the
// document makes it.
#include "core/Document.hpp"
#include "core/DocumentView.hpp"
#include "core/SearchSession.hpp"
#include "ui/detail/MakeDocumentView.hpp"
#include "app/SearchDispatcher.hpp"

#include <catch2/catch_test_macros.hpp>

#include <mupdf/fitz.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace litepdf::core;

namespace {

struct TempPdf {
    std::filesystem::path path;
    explicit TempPdf(const std::string& bytes) {
        static std::atomic<unsigned> seq{0};
        path = std::filesystem::temp_directory_path() /
               (L"litepdf_test_direction_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                std::to_wstring(seq.fetch_add(1)) + L".pdf");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(out.good());
    }
    ~TempPdf() { std::error_code ec; std::filesystem::remove(path, ec); }
};

using Objects = std::vector<std::pair<int, std::string>>;   // number, body; file order

std::string xref_line(std::size_t offset) {
    char line[24];
    std::snprintf(line, sizeof line, "%010u 00000 n \n", static_cast<unsigned>(offset));
    return line;
}

// A PDF of `objects`, whose numbers run from 1 without a hole; object 1 is the
// catalog. A repeated number is a later copy the xref does not name. `bad_object`'s
// xref offset is wrong by five bytes (0: none), so MuPDF repairs the file when it
// first needs that object.
std::string build_pdf(const Objects& objects, int bad_object = 0) {
    std::string out = "%PDF-1.7\n";
    std::map<int, std::size_t> first;
    for (const auto& [num, body] : objects) {
        first.emplace(num, out.size());
        out += std::to_string(num) + " 0 obj\n" + body + "\nendobj\n";
    }
    const std::size_t xref = out.size();
    const std::string size = std::to_string(first.size() + 1);
    out += "xref\n0 " + size + "\n0000000000 65535 f \n";
    for (const auto& [num, offset] : first) out += xref_line(offset + (num == bad_object ? 5 : 0));
    out += "trailer\n<</Size " + size + "/Root 1 0 R>>\nstartxref\n" + std::to_string(xref) +
           "\n%%EOF\n";
    return out;
}

// Two pages, and `catalog_extra` in the catalog. Object 5 is for an indirect value.
std::string two_pages(const std::string& catalog_extra, const std::string& object5 = "null") {
    return build_pdf({{1, "<</Type/Catalog/Pages 2 0 R" + catalog_extra + ">>"},
                      {2, "<</Type/Pages/Kids[3 0 R 4 0 R]/Count 2>>"},
                      {3, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 300]>>"},
                      {4, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 300]>>"},
                      {5, object5}});
}

bool opens_right_to_left(const std::string& bytes) {
    const TempPdf file(bytes);
    Document doc;
    REQUIRE_FALSE(doc.open(file.path).has_value());
    CHECK(doc.page_count() == 2);
    return doc.reads_right_to_left();
}

// Four pages with the viewer preferences (R2L) behind a wrong xref offset, and a
// later copy of the page tree, which a repair takes. Page 6 alone is 400 pt wide
// and holds the word NEEDLE.
std::string damaged(const std::string& kids, const std::string& later_kids) {
    const auto tree = [](const std::string& k) {
        int n = 0;
        for (char c : k) n += c == 'R';
        return "<</Type/Pages/Kids[" + k + "]/Count " + std::to_string(n) + ">>";
    };
    const std::string page = "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 300]>>";
    const std::string text = "BT /F 24 Tf 40 200 Td (NEEDLE) Tj ET";
    return build_pdf(
        {{1, "<</Type/Catalog/Pages 2 0 R/ViewerPreferences 7 0 R>>"},
         {2, tree(kids)},
         {3, page},
         {4, page},
         {5, page},
         {6, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 400 300]/Contents 8 0 R"
             "/Resources<</Font<</F 9 0 R>>>>>>"},
         {7, "<</Direction/R2L>>"},
         {8, "<</Length " + std::to_string(text.size()) + ">>stream\n" + text + "\nendstream"},
         {9, "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>"},
         {2, tree(later_kids)}},
        7);
}

// The RC4 fixture (password "test", one page) plus an incremental update of
// `objects`, which hold no strings or streams. `bad_object` as in build_pdf;
// `unnamed` is written after them and the xref does not name it.
std::string encrypted_update(const Objects& objects, int bad_object = 0,
                             const std::string& unnamed = "") {
    std::ifstream in("tests/fixtures/encrypted-text.pdf", std::ios::binary);
    REQUIRE(in);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto between = [&bytes](const std::string& from, const std::string& to) {
        const auto a = bytes.rfind(from);
        REQUIRE(a != std::string::npos);
        const auto b = bytes.find(to, a);
        REQUIRE(b != std::string::npos);
        return bytes.substr(a, b - a);
    };
    const std::string id = between("[<", "]") + "]";
    const std::string prev = between("startxref", "%%EOF").substr(10);
    REQUIRE(bytes.find("/Root 5 0 R") != std::string::npos);
    if (bytes.back() != '\n') bytes += '\n';
    std::string table = "xref\n";
    int size = 10;
    for (const auto& [num, body] : objects) {
        table += std::to_string(num) + " 1\n" + xref_line(bytes.size() + (num == bad_object ? 5 : 0));
        bytes += std::to_string(num) + " 0 obj\n" + body + "\nendobj\n";
        size = (std::max)(size, num + 1);
    }
    bytes += unnamed;
    const std::size_t xref = bytes.size();
    return bytes + table + "trailer\n<</Size " + std::to_string(size) +
           "/Root 5 0 R/Encrypt 7 0 R/ID" + id + "/Prev " + prev + ">>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
}

}  // namespace

TEST_CASE("Document direction: only the name R2L reads right to left", "[document][direction]") {
    CHECK(opens_right_to_left(two_pages("/ViewerPreferences<</Direction/R2L>>")));
    CHECK_FALSE(opens_right_to_left(two_pages("")));
    CHECK_FALSE(opens_right_to_left(two_pages("/ViewerPreferences<<>>")));
    CHECK_FALSE(opens_right_to_left(two_pages("/ViewerPreferences<</Direction/L2R>>")));
    CHECK_FALSE(opens_right_to_left(two_pages("/ViewerPreferences<</Direction(R2L)>>")));
    CHECK_FALSE(opens_right_to_left(two_pages("/ViewerPreferences[/Direction/R2L]")));
}

TEST_CASE("Document direction: indirect objects are followed", "[document][direction]") {
    CHECK(opens_right_to_left(two_pages("/ViewerPreferences 5 0 R", "<</Direction/R2L>>")));
    CHECK(opens_right_to_left(two_pages("/ViewerPreferences<</Direction 5 0 R>>", "/R2L")));
}

TEST_CASE("Document direction: another format reads left to right", "[document][direction]") {
    for (const char* path : {"tests/fixtures/sample.cbz", "tests/fixtures/sample.epub",
                             "tests/fixtures/strip-chapters.fb2"}) {
        CAPTURE(path);
        Document doc;
        REQUIRE_FALSE(doc.open(path).has_value());
        CHECK_FALSE(doc.reads_right_to_left());
    }
}

TEST_CASE("Document direction: reset by close and by the next open", "[document][direction]") {
    const TempPdf file(two_pages("/ViewerPreferences<</Direction/R2L>>"));
    Document doc;
    REQUIRE_FALSE(doc.open(file.path).has_value());
    REQUIRE(doc.reads_right_to_left());
    doc.close();
    CHECK_FALSE(doc.reads_right_to_left());
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    CHECK_FALSE(doc.reads_right_to_left());
}

TEST_CASE("Document direction: an encrypted file answers once the password is accepted",
          "[document][direction][password]") {
    const TempPdf file(encrypted_update(
        {{5, "<</Type/Catalog/Pages 8 0 R/ViewerPreferences<</Direction/R2L>>>>"}}));

    Document doc;
    const auto err = doc.open(file.path);
    REQUIRE(err.has_value());
    REQUIRE(*err == Document::OpenError::NeedsPassword);
    CHECK_FALSE(doc.reads_right_to_left());
    REQUIRE_FALSE(doc.authenticate("wrong"));
    CHECK_FALSE(doc.reads_right_to_left());
    REQUIRE(doc.authenticate("test"));
    REQUIRE(doc.is_open());
    CHECK(doc.reads_right_to_left());
    CHECK(doc.page_count() == 1);
}

TEST_CASE("Document direction: an encrypted file the read repairs is counted after the repair",
          "[document][direction][password]") {
    // The viewer preferences sit behind a wrong offset, and a later copy of the
    // page tree, which the xref does not name, has a second page.
    const TempPdf file(encrypted_update(
        {{5, "<</Type/Catalog/Pages 8 0 R/ViewerPreferences 10 0 R>>"},
         {10, "<</Direction/R2L>>"},
         {11, "<</Type/Page/Parent 8 0 R/MediaBox[0 0 200 300]>>"}},
        10, "8 0 obj\n<</Type/Pages/Kids[4 0 R 11 0 R]/Count 2>>\nendobj\n"));
    Document doc;
    const auto err = doc.open(file.path);
    REQUIRE(err.has_value());
    REQUIRE(*err == Document::OpenError::NeedsPassword);
    REQUIRE(doc.authenticate("test"));
    REQUIRE(doc.is_open());
    CHECK(doc.reads_right_to_left());
    CHECK(doc.page_count() == 2);
}

TEST_CASE("Document direction: a file the read repairs is counted after the repair",
          "[document][direction]") {
    SECTION("the repaired tree is shorter") {
        const TempPdf file(damaged("3 0 R 4 0 R 5 0 R 6 0 R", "3 0 R 4 0 R"));
        Document doc;
        REQUIRE_FALSE(doc.open(file.path).has_value());
        CHECK(doc.reads_right_to_left());
        CHECK(doc.page_count() == 2);
    }
    SECTION("the repaired tree is longer") {
        const TempPdf file(damaged("3 0 R 4 0 R", "3 0 R 4 0 R 5 0 R 6 0 R"));
        Document doc;
        REQUIRE_FALSE(doc.open(file.path).has_value());
        CHECK(doc.reads_right_to_left());
        CHECK(doc.page_count() == 4);
    }
}

TEST_CASE("Document direction: the render and search copies see the repaired pages too",
          "[document][direction]") {
    // Page 0 is the 400 pt page with the word only in the repaired tree.
    const TempPdf file(damaged("3 0 R 4 0 R", "6 0 R 3 0 R"));
    Document doc;
    REQUIRE_FALSE(doc.open(file.path).has_value());
    REQUIRE(doc.page_size(0).width_pt == 400.0f);

    litepdf::app::InlineDispatcher disp;
    auto view = litepdf::ui::make_document_view(std::move(doc), disp);
    REQUIRE(view);
    CHECK(view->right_to_left());
    view->set_zoom_pct(1.0f);
    view->set_viewport(1000.0f, 800.0f, 96.0f);

    // Shared, so a render that lands after the wait below gave up still has it.
    auto width = std::make_shared<std::promise<int>>();
    auto got = width->get_future();
    view->request_render(0, [width](fz_pixmap* p, fz_context* ctx) {
        width->set_value(p ? fz_pixmap_width(ctx, p) : -1);
        fz_drop_pixmap(ctx, p);
    });
    REQUIRE(got.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
    CHECK(got.get() == 400);

    view->search().set_query(L"NEEDLE", SearchSession::Flags{});
    CHECK(view->search().hit_count() == 1);
}
