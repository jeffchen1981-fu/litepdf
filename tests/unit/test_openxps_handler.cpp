// LitePDF -- tests for detail::OpenXpsHandler (#246): OpenXPS (.oxps) opens
// as XPS. Spec docs/superpowers/specs/2026-11-30-openxps-handler-246-design.md,
// section 5.2. Fixture tests/fixtures/oxps-sizing.oxps comes from
// scripts/generate-xps-sizing-fixture.py: three OpenXPS pages (400 x 300,
// 816 x 1056, 640 x 480 in 1/96 inch) and one JPG thumbnail, the package's only
// image, so MuPDF's CBZ handler claims it unless OpenXPS is recognised.
//
// MuPDF rules (#178, #179, #146): nothing with a destructor lives in a fz_try,
// no fz_try body is left by return/break/continue, and every fz_catch marks
// its error handled.
#include "core/Document.hpp"
#include "core/RenderEngine.hpp"
#include "core/detail/OpenXpsHandler.hpp"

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
#include <utility>
#include <vector>

using litepdf::core::Document;
using litepdf::core::PageSize;
using litepdf::core::RenderEngine;
using litepdf::core::detail::openxps_handler;
using litepdf::core::detail::register_openxps_handler;
using litepdf::test_kit::TempDir;
using litepdf::test_kit::utf8_of;
namespace fs = std::filesystem;

namespace {

const fs::path kOxps = "tests/fixtures/oxps-sizing.oxps";
const fs::path kMsXps = "tests/fixtures/xps-sizing.xps";
const fs::path kPdf = "tests/fixtures/annot.pdf";

constexpr char kOxpsRels[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Target=\"FixedDocumentSequence.fdseq\" Id=\"R0\" "
    "Type=\"http://schemas.openxps.org/oxps/v1.0/fixedrepresentation\" />"
    "</Relationships>";

// A context of the test's own: MuPDF's handlers, plus litepdf's OpenXPS
// handler when `with_openxps`.
struct OwnContext {
    fz_context* ctx = nullptr;
    explicit OwnContext(bool with_openxps) {
        ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
        REQUIRE(ctx != nullptr);
        fz_register_document_handlers(ctx);
        if (with_openxps) register_openxps_handler(ctx);
    }
    ~OwnContext() { fz_drop_context(ctx); }
    OwnContext(const OwnContext&) = delete;
    OwnContext& operator=(const OwnContext&) = delete;
};

// fz_open_document + fz_count_pages; -1 when MuPDF throws. `*third` gets the
// bounds of page index 2 when there is one.
int count_pages(fz_context* ctx, const std::string& path, fz_rect* third = nullptr) {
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
        if (third != nullptr && n > 2) {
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
    if (third != nullptr) *third = r;
    return n;
}

void dummy_free(fz_context*, void*) {}

struct Recognized {
    int score = -1;          // -1: MuPDF threw
    bool state_cleared = false;
};

// openxps_handler()->recognize_content on a stream of the file at `path`.
Recognized recognize(fz_context* ctx, const std::string& path) {
    static int sentinel = 0;
    fz_stream* stm = nullptr;
    int score = -1;
    void* state = &sentinel;
    fz_document_recognize_state_free_fn* free_state = dummy_free;
    fz_var(stm);
    fz_var(score);
    fz_var(state);
    fz_var(free_state);
    fz_try(ctx) {
        stm = fz_open_file(ctx, path.c_str());
        score = openxps_handler()->recognize_content(ctx, openxps_handler(), stm, nullptr,
                                                     &state, &free_state);
    }
    fz_always(ctx) { fz_drop_stream(ctx, stm); }
    fz_catch(ctx) {
        fz_report_error(ctx);
        score = -1;
    }
    Recognized out;
    out.score = score;
    out.state_cleared = state == nullptr && free_state == nullptr;
    return out;
}

// Writes a zip of stored entries {name, data} with MuPDF's zip writer.
void write_zip(fz_context* ctx, const fs::path& path,
               const std::vector<std::pair<std::string, std::string>>& entries) {
    const std::string file = utf8_of(path);
    fz_zip_writer* zip = nullptr;
    fz_buffer* buf = nullptr;
    bool ok = false;
    fz_var(zip);
    fz_var(buf);
    fz_var(ok);
    fz_try(ctx) {
        zip = fz_new_zip_writer(ctx, file.c_str());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            buf = fz_new_buffer_from_copied_data(
                ctx, reinterpret_cast<const unsigned char*>(entries[i].second.data()),
                entries[i].second.size());
            fz_write_zip_entry(ctx, zip, entries[i].first.c_str(), buf, 0);
            fz_drop_buffer(ctx, buf);
            buf = nullptr;
        }
        fz_close_zip_writer(ctx, zip);
        ok = true;
    }
    fz_always(ctx) {
        fz_drop_buffer(ctx, buf);
        fz_drop_zip_writer(ctx, zip);
    }
    fz_catch(ctx) { fz_report_error(ctx); }
    REQUIRE(ok);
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

TEST_CASE("OpenXPS: MuPDF alone opens the fixture as one page, the handler as three",
          "[core][xps][oxps]") {
    // Spec 5.2 item 1: without the handler the thumbnail makes it a one-page
    // CBZ (the bug); with it, the XPS reader opens all three pages.
    {
        OwnContext a(false);
        CHECK(count_pages(a.ctx, utf8_of(kOxps)) == 1);
    }
    OwnContext b(true);
    fz_rect third{};
    REQUIRE(count_pages(b.ctx, utf8_of(kOxps), &third) == 3);
    CHECK(third.x1 - third.x0 == 480.0f);
    CHECK(third.y1 - third.y0 == 360.0f);
}

TEST_CASE("OpenXPS: recognize_content scores the OpenXPS rel type only",
          "[core][xps][oxps]") {
    // Spec 5.2 item 9; plan Review Focus 4 (backslash name) and 5 (no rels).
    TempDir dir;
    OwnContext own(true);
    const fs::path no_rels = dir.path / "no-rels.oxps";
    write_zip(own.ctx, no_rels, {{"a.txt", "hello"}});
    const fs::path backslash = dir.path / "backslash.oxps";
    write_zip(own.ctx, backslash, {{"\\_rels\\.rels", kOxpsRels}});

    const Recognized oxps = recognize(own.ctx, utf8_of(kOxps));
    CHECK(oxps.score == 100);
    CHECK(oxps.state_cleared);
    const Recognized ms = recognize(own.ctx, utf8_of(kMsXps));
    CHECK(ms.score == 0);
    CHECK(ms.state_cleared);
    const Recognized pdf = recognize(own.ctx, utf8_of(kPdf));
    CHECK(pdf.score == 0);
    CHECK(pdf.state_cleared);
    const Recognized none = recognize(own.ctx, utf8_of(no_rels));
    CHECK(none.score == 0);
    CHECK(none.state_cleared);
    const Recognized back = recognize(own.ctx, utf8_of(backslash));
    CHECK(back.score == 100);
    CHECK(back.state_cleared);
}

TEST_CASE("OpenXPS: malformed rels throws a syntax error from the recognizer",
          "[core][xps][oxps]") {
    // Spec 5.2 item 9 / section 4: a rels part that is not well-formed XML
    // throws FZ_ERROR_SYNTAX out of the recognizer (MuPDF's caller swallows
    // only FZ_ERROR_FORMAT), and the context is usable afterwards.
    TempDir dir;
    OwnContext own(true);
    const fs::path bad = dir.path / "bad-rels.oxps";
    write_zip(own.ctx, bad,
              {{"_rels/.rels", "<Relationships><Relationship Type=\"x\"></Relationships>"}});
    const std::string path = utf8_of(bad);

    fz_context* ctx = own.ctx;
    fz_stream* stm = nullptr;
    int code = FZ_ERROR_NONE;
    bool returned = false;
    void* state = nullptr;
    fz_document_recognize_state_free_fn* free_state = nullptr;
    fz_var(stm);
    fz_var(code);
    fz_var(returned);
    fz_try(ctx) {
        stm = fz_open_file(ctx, path.c_str());
        (void)openxps_handler()->recognize_content(ctx, openxps_handler(), stm, nullptr,
                                                   &state, &free_state);
        returned = true;
    }
    fz_always(ctx) { fz_drop_stream(ctx, stm); }
    fz_catch(ctx) {
        code = fz_caught(ctx);
        fz_convert_error(ctx, nullptr);
    }
    CHECK_FALSE(returned);
    CHECK(code == FZ_ERROR_SYNTAX);
    CHECK(count_pages(ctx, utf8_of(kOxps)) == 3);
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
    // Spec 5.2 item 4, a regression control: the handler does not override
    // content recognition (CBZ 100 + 25 beats OpenXPS 100 without the extension).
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
    // Plan Review Focus 3: a Traditional Chinese user's documents folder.
    const fs::path dir = fs::temp_directory_path() / fs::path(L"litepdf-oxps-\u6e2c\u8a66");
    std::error_code ec;
    fs::create_directories(dir, ec);
    REQUIRE_FALSE(ec);
    const fs::path path = copy_as(kOxps, dir, fs::path(L"\u6587\u4ef6.oxps"));
    {
        Document doc;
        REQUIRE_FALSE(doc.open(path).has_value());
        CHECK(doc.page_count() == 3);
        CHECK(doc.read_ahead_page_sizes());
    }
    fs::remove_all(dir, ec);
}

TEST_CASE("OpenXPS: a render worker draws the third page", "[core][xps][oxps]") {
    // Spec 5.2 item 7: the workers open the file again on contexts cloned from
    // the document's root; one that opened a one-page CBZ would return no
    // pixmap for page index 2.
    Document doc;
    REQUIRE_FALSE(doc.open(kOxps).has_value());
    RenderEngine engine(doc, 1);

    std::mutex m;
    std::condition_variable cv;
    fz_pixmap* got = nullptr;
    bool done = false;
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
