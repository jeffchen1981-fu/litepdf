// LitePDF -- tests for OpenXPS (#246): an .oxps file (Microsoft XPS Document
// Writer's default output) opens as XPS with all its pages. Spec
// docs/superpowers/specs/2026-11-30-openxps-handler-246-design.md, section 5.2.
// Fixture tests/fixtures/oxps-sizing.oxps comes from
// scripts/generate-xps-sizing-fixture.py: three OpenXPS pages (400 x 300,
// 816 x 1056, 640 x 480 in 1/96 inch) and one JPG thumbnail, the package's only
// image, so MuPDF's CBZ handler claims it unless MuPDF recognises OpenXPS.
// MuPDF 1.27.2 did not (a one-page CBZ); 1.28.7 does (upstream 86e35f2a4).
//
// MuPDF rules (#178, #179, #146): nothing with a destructor lives in a fz_try,
// no fz_try body is left by return/break/continue, and every fz_catch marks
// its error handled.
#include "core/Document.hpp"
#include "core/RenderEngine.hpp"

#include "chapter_test_kit.hpp"   // TempDir, utf8_of

#include <catch2/catch_test_macros.hpp>

#include <mupdf/fitz.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>

using litepdf::core::Document;
using litepdf::core::PageSize;
using litepdf::core::RenderEngine;
using litepdf::test_kit::TempDir;
using litepdf::test_kit::utf8_of;
namespace fs = std::filesystem;

namespace {

const fs::path kOxps = "tests/fixtures/oxps-sizing.oxps";
const fs::path kMsXps = "tests/fixtures/xps-sizing.xps";

// fz_open_document + fz_count_pages on a context of the test's own with only
// MuPDF's handlers; -1 when MuPDF throws. `*third` gets the bounds of page
// index 2 when there is one.
int mupdf_count_pages(const std::string& path, fz_rect* third) {
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    REQUIRE(ctx != nullptr);
    fz_register_document_handlers(ctx);
    fz_document* doc = nullptr;
    fz_page* page = nullptr;
    int n = -1;
    fz_rect r = fz_empty_rect;
    fz_var(doc);
    fz_var(page);
    fz_var(n);
    fz_var(r);
    fz_try(ctx) {
        doc = fz_open_document(ctx, path.c_str());
        n = fz_count_pages(ctx, doc);
        if (n > 2) {
            page = fz_load_page(ctx, doc, 2);
            r = fz_bound_page(ctx, page);
        }
    }
    fz_always(ctx) {
        fz_drop_page(ctx, page);
        fz_drop_document(ctx, doc);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);
        n = -1;
    }
    fz_drop_context(ctx);
    *third = r;
    return n;
}

// The fixture's page sizes in points: the roots' 1/96-inch values x 72/96.
const PageSize kOxpsSizes[] = {{300.0f, 225.0f}, {612.0f, 792.0f}, {480.0f, 360.0f}};

bool same_bits(const PageSize& a, const PageSize& b) {
    return std::memcmp(&a.width_pt, &b.width_pt, sizeof(float)) == 0 &&
           std::memcmp(&a.height_pt, &b.height_pt, sizeof(float)) == 0;
}

// Copies `from` into `dir` under `name`.
fs::path copy_as(const fs::path& from, const fs::path& dir, const fs::path& name) {
    const fs::path to = dir / name;
    std::error_code ec;
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    REQUIRE_FALSE(ec);
    return to;
}

// Opens `path` in `doc` and checks the fixture's three pages and their sizes,
// and that the XPS sizer takes the file (spec 5.2 item 2).
void check_opens_as_fixture(Document& doc, const fs::path& path) {
    REQUIRE_FALSE(doc.open(path).has_value());
    REQUIRE(doc.page_count() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        CHECK(same_bits(doc.page_size(i), kOxpsSizes[i]));
    }
    CHECK(doc.read_ahead_page_sizes());
}

}  // namespace

TEST_CASE("OpenXPS: MuPDF itself opens the fixture as XPS with three pages",
          "[core][xps][oxps]") {
    // Spec 5.2 item 1, as amended for MuPDF 1.28.7: MuPDF's own XPS
    // recognizer knows the OpenXPS start-part type, so the thumbnail no longer
    // makes the package a one-page CBZ. A MuPDF bump that loses that fails here.
    fz_rect third{};
    REQUIRE(mupdf_count_pages(utf8_of(kOxps), &third) == 3);
    CHECK(third.x1 - third.x0 == 480.0f);
    CHECK(third.y1 - third.y0 == 360.0f);
}

TEST_CASE("OpenXPS: Document opens the .oxps fixture with its three pages",
          "[core][xps][oxps]") {
    // Spec 5.2 item 2. read_ahead_page_sizes reaches the XPS sizer only when
    // is_xps_path accepts .oxps.
    Document doc;
    check_opens_as_fixture(doc, kOxps);
}

TEST_CASE("OpenXPS: renamed .xps opens the same way", "[core][xps][oxps]") {
    // Spec 5.2 item 3: the bug's second form (a one-page CBZ before #246).
    TempDir dir;
    const fs::path path = copy_as(kOxps, dir.path, "renamed.xps");
    Document doc;
    check_opens_as_fixture(doc, path);
}

TEST_CASE("OpenXPS: renamed .cbz stays a one-page CBZ", "[core][xps][oxps]") {
    // Spec 5.2 item 4, a regression control: MuPDF picks the handler by
    // content and extension together (CBZ 100 + 25 beats XPS's 100 for the
    // OpenXPS content when the extension is .cbz), so .oxps support does not
    // take over files named otherwise.
    TempDir dir;
    const fs::path path = copy_as(kOxps, dir.path, "renamed.cbz");
    Document doc;
    REQUIRE_FALSE(doc.open(path).has_value());
    CHECK(doc.page_count() == 1);
}

TEST_CASE("OpenXPS: a Microsoft-type XPS is unchanged, also named .oxps",
          "[core][xps][oxps]") {
    // Spec 5.2 item 5 and plan Review Focus 2: Word's "XPS Document" type
    // saved with an .oxps name opens through MuPDF's own XPS handler.
    TempDir dir;
    const fs::path as_oxps = copy_as(kMsXps, dir.path, "ms.oxps");
    Document xps;
    REQUIRE_FALSE(xps.open(kMsXps).has_value());
    Document oxps;
    REQUIRE_FALSE(oxps.open(as_oxps).has_value());
    CHECK(xps.page_count() == 16);
    CHECK(oxps.page_count() == 16);
    CHECK(same_bits(xps.page_size(0), oxps.page_size(0)));
}

TEST_CASE("OpenXPS: upper-case extension and the zip check", "[core][xps][oxps]") {
    // Spec 5.2 item 8. The allowlist is case-insensitive; the zip-magic check
    // covers .oxps (without it, bytes that are no zip would pass the allowlist
    // as if they were XML and fail later in MuPDF with another error).
    TempDir dir;
    const fs::path upper = copy_as(kOxps, dir.path, "X.OXPS");
    Document doc;
    REQUIRE_FALSE(doc.open(upper).has_value());
    CHECK(doc.page_count() == 3);

    const fs::path bad = dir.path / "bad.oxps";
    {
        std::ofstream f(bad, std::ios::binary);
        f << "%PDF-1.4\n";
    }
    Document refused;
    const auto err = refused.open(bad);
    REQUIRE(err.has_value());
    CHECK(*err == Document::OpenError::UnsupportedFormat);
}

TEST_CASE("OpenXPS: a CJK folder", "[core][xps][oxps]") {
    // Plan Review Focus 3: a Traditional Chinese user's documents folder. The
    // CJK folder sits inside this run's own TempDir, which removes it after
    // the document (declared later) has closed the file.
    TempDir tmp;
    const fs::path dir = tmp.path / fs::path(L"litepdf-oxps-\u6e2c\u8a66");
    std::error_code ec;
    fs::create_directories(dir, ec);
    REQUIRE_FALSE(ec);
    const fs::path path = copy_as(kOxps, dir, fs::path(L"\u6587\u4ef6.oxps"));
    Document doc;
    REQUIRE_FALSE(doc.open(path).has_value());
    CHECK(doc.page_count() == 3);
    CHECK(doc.read_ahead_page_sizes());
}

TEST_CASE("OpenXPS: a render worker draws the third page", "[core][xps][oxps]") {
    // Spec 5.2 item 7: the workers open the file again on contexts cloned from
    // the document's root; one that opened a one-page CBZ would return no
    // pixmap for page index 2.
    Document doc;
    REQUIRE_FALSE(doc.open(kOxps).has_value());

    // Declared before the engine, so a timed-out REQUIRE destroys the engine
    // (stopping its worker) before the state its callback writes.
    std::mutex m;
    std::condition_variable cv;
    fz_pixmap* got = nullptr;
    bool done = false;
    RenderEngine engine(doc, 1);
    engine.submit({2, 0, 1.0f, [&](fz_pixmap* p, fz_context* /*ctx*/) {
        std::lock_guard<std::mutex> g(m);
        got = p;
        done = true;
        cv.notify_all();
    }});
    {
        std::unique_lock<std::mutex> lk(m);
        REQUIRE(cv.wait_for(lk, std::chrono::seconds(5), [&] { return done; }));
    }
    REQUIRE(got != nullptr);
    fz_context* test_ctx = doc.clone_context();
    REQUIRE(test_ctx != nullptr);
    const int w = fz_pixmap_width(test_ctx, got);
    const int h = fz_pixmap_height(test_ctx, got);
    CHECK(w > h);   // the 480 x 360 page
    fz_drop_pixmap(test_ctx, got);
    fz_drop_context(test_ctx);
}
