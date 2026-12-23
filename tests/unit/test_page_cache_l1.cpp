#include "core/Document.hpp"
#include "core/PageCache.hpp"

#include <catch2/catch_test_macros.hpp>

// Forward-declare the MuPDF C ABI bits we need. The unit-tests target does
// not get MuPDF's include path (litepdf_core links mupdf PRIVATE), so these
// extern-C declarations are sufficient to construct/drop pixmaps in tests.
extern "C" {
struct fz_context;
struct fz_pixmap;
struct fz_colorspace;
struct fz_display_list;
typedef struct { float x0, y0, x1, y1; } fz_rect;  // by value, as in test_page_cache_l2.cpp
fz_display_list* fz_new_display_list(fz_context*, fz_rect mediabox);
fz_pixmap* fz_new_pixmap(fz_context*, fz_colorspace*, int w, int h, void* seps, int alpha);
fz_colorspace* fz_device_rgb(fz_context*);
void fz_drop_pixmap(fz_context*, fz_pixmap*);
void fz_drop_context(fz_context*);
}

TEST_CASE("PageCache L1 stores and retrieves by (page, scale)", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 2, /*l2*/ 0, ctx);

        fz_pixmap* p0 = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, p0);  // cache takes the only ref

        fz_pixmap* got = cache.get_pixmap(0, 1.0f);    // caller gets a new ref
        REQUIRE(got == p0);                            // same underlying pointer
        REQUIRE(cache.get_pixmap(0, 2.0f) == nullptr); // different scale = miss
        REQUIRE(cache.get_pixmap(1, 1.0f) == nullptr); // different page = miss

        fz_drop_pixmap(ctx, got);  // caller drops its ref
        // cache destructor drops its own ref
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 evicts LRU on overflow", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(2, 0, ctx);

        fz_pixmap* a = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        fz_pixmap* b = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        fz_pixmap* c = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);

        cache.put_pixmap(0, 1.0f, /*invert=*/false, a);
        cache.put_pixmap(1, 1.0f, /*invert=*/false, b);
        REQUIRE(cache.l1_size() == 2);
        cache.put_pixmap(2, 1.0f, /*invert=*/false, c);  // evicts page-0 (oldest)
        REQUIRE(cache.l1_size() == 2);

        REQUIRE(cache.get_pixmap(0, 1.0f) == nullptr);  // evicted
        fz_pixmap* got_b = cache.get_pixmap(1, 1.0f);
        REQUIRE(got_b == b);
        fz_drop_pixmap(ctx, got_b);
        fz_pixmap* got_c = cache.get_pixmap(2, 1.0f);
        REQUIRE(got_c == c);
        fz_drop_pixmap(ctx, got_c);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 get-hit promotes to most-recent", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(2, 0, ctx);
        fz_pixmap* a = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        fz_pixmap* b = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        fz_pixmap* c = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);

        cache.put_pixmap(0, 1.0f, /*invert=*/false, a);
        cache.put_pixmap(1, 1.0f, /*invert=*/false, b);
        // Touch page 0 — now page 1 is the LRU.
        fz_pixmap* got_a = cache.get_pixmap(0, 1.0f);
        REQUIRE(got_a);
        fz_drop_pixmap(ctx, got_a);
        cache.put_pixmap(2, 1.0f, /*invert=*/false, c);  // should evict page 1, not page 0

        REQUIRE(cache.get_pixmap(1, 1.0f) == nullptr);  // evicted
        fz_pixmap* still_a = cache.get_pixmap(0, 1.0f);
        REQUIRE(still_a == a);
        fz_drop_pixmap(ctx, still_a);
        fz_pixmap* still_c = cache.get_pixmap(2, 1.0f);
        REQUIRE(still_c == c);
        fz_drop_pixmap(ctx, still_c);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 put with null pixmap is a no-op", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(2, 0, ctx);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, nullptr);
        REQUIRE(cache.l1_size() == 0);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 clear drops everything", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(4, 0, ctx);
        for (int i = 0; i < 4; ++i) {
            fz_pixmap* p = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
            cache.put_pixmap(i, 1.0f, /*invert=*/false, p);
        }
        REQUIRE(cache.l1_size() == 4);
        cache.clear();
        REQUIRE(cache.l1_size() == 0);
    }
    fz_drop_context(ctx);
}

// Phase 8 Task 3 / D8: invert is the third L1 axis. Inverted and
// non-inverted pixmaps for the same (page, scale) coexist as distinct
// entries — toggling Ctrl+Shift+I must neither evict the previous
// polarity nor silently re-serve a stale-polarity pixmap.
TEST_CASE("PageCache L1 keys on invert axis (Phase 8 D8)",
          "[core][cache][l1][invert]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 4, /*l2*/ 0, ctx);
        fz_pixmap* p_normal = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        fz_pixmap* p_invert = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);

        cache.put_pixmap(0, 1.0f, /*invert=*/false, p_normal);
        cache.put_pixmap(0, 1.0f, /*invert=*/true,  p_invert);
        REQUIRE(cache.l1_size() == 2);  // both polarities coexist

        fz_pixmap* g_normal = cache.get_pixmap(0, 1.0f, /*invert=*/false);
        fz_pixmap* g_invert = cache.get_pixmap(0, 1.0f, /*invert=*/true);
        REQUIRE(g_normal == p_normal);
        REQUIRE(g_invert == p_invert);
        REQUIRE(g_normal != g_invert);
        fz_drop_pixmap(ctx, g_normal);
        fz_drop_pixmap(ctx, g_invert);
    }
    fz_drop_context(ctx);
}

// #49: L1 is bounded by the bytes it holds as well as by its entry count. A
// 10x10 RGB pixmap without alpha is stride 30 x height 10 = 300 bytes.
namespace {
fz_pixmap* rgb_pixmap(fz_context* ctx, int w, int h) {
    return fz_new_pixmap(ctx, fz_device_rgb(ctx), w, h, nullptr, 0);
}
}  // namespace

TEST_CASE("PageCache L1 byte budget evicts LRU until the new entry fits (#49)",
          "[core][cache][l1][budget]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        // Room for five entries by count, but only two 300-byte ones by bytes.
        litepdf::core::PageCache cache(/*l1*/ 5, /*l2*/ 0, ctx, /*budget*/ 700);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 2);
        REQUIRE(cache.l1_bytes() == 600);

        cache.put_pixmap(2, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 2);
        REQUIRE(cache.l1_bytes() == 600);
        REQUIRE(cache.get_pixmap(0, 1.0f) == nullptr);  // the oldest went

        fz_pixmap* got1 = cache.get_pixmap(1, 1.0f);
        fz_pixmap* got2 = cache.get_pixmap(2, 1.0f);
        REQUIRE(got1);
        REQUIRE(got2);
        fz_drop_pixmap(ctx, got1);
        fz_drop_pixmap(ctx, got2);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 admits an entry larger than the whole budget, alone (#49)",
          "[core][cache][l1][budget]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 5, /*l2*/ 0, ctx, /*budget*/ 400);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 1);

        // 20x10 = 600 bytes, over the 400-byte budget on its own: it is kept
        // and everything else goes.
        fz_pixmap* big = rgb_pixmap(ctx, 20, 10);
        cache.put_pixmap(1, 1.0f, /*invert=*/false, big);
        REQUIRE(cache.l1_size() == 1);
        REQUIRE(cache.l1_bytes() == 600);
        REQUIRE(cache.get_pixmap(0, 1.0f) == nullptr);
        fz_pixmap* got = cache.get_pixmap(1, 1.0f);
        REQUIRE(got == big);
        fz_drop_pixmap(ctx, got);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 same-key replace re-counts bytes and evicts others (#49)",
          "[core][cache][l1][budget]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 5, /*l2*/ 0, ctx, /*budget*/ 800);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_bytes() == 600);

        // Replace page 1 with a 600-byte pixmap: 300 + 600 > 800, so page 0
        // (now the LRU) goes and the count reflects the new pixmap, not the old.
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 20, 10));
        REQUIRE(cache.l1_size() == 1);
        REQUIRE(cache.l1_bytes() == 600);
        REQUIRE(cache.get_pixmap(0, 1.0f) == nullptr);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 byte count follows eviction by count and clear (#49)",
          "[core][cache][l1][budget]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        // Default budget: only the count cap bites at these sizes.
        litepdf::core::PageCache cache(/*l1*/ 2, /*l2*/ 0, ctx);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 20, 10));
        cache.put_pixmap(2, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 2);
        REQUIRE(cache.l1_bytes() == 900);  // page 0's 300 bytes left with it

        cache.clear();
        REQUIRE(cache.l1_size() == 0);
        REQUIRE(cache.l1_bytes() == 0);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 with a zero count cap still caches nothing (#49)",
          "[core][cache][l1][budget]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        // The always-admit-the-newest rule must not override a zero count cap.
        litepdf::core::PageCache cache(/*l1*/ 0, /*l2*/ 0, ctx, /*budget*/ 1000);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 0);
        REQUIRE(cache.l1_bytes() == 0);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 retain keeps only the given pages at one scale and polarity (#159)",
          "[core][cache][l1][retain]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 8, /*l2*/ 0, ctx);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(2, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 2.0f, /*invert=*/false, rgb_pixmap(ctx, 20, 10));
        cache.put_pixmap(1, 1.0f, /*invert=*/true,  rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 5);

        cache.retain_l1_pages(1.0f, /*invert=*/false, 1);
        REQUIRE(cache.l1_size() == 1);
        REQUIRE(cache.l1_bytes() == 300);
        // The same page at another scale or polarity is not what is shown.
        REQUIRE(cache.get_pixmap(1, 2.0f) == nullptr);
        REQUIRE(cache.get_pixmap(1, 1.0f, true) == nullptr);
        REQUIRE(cache.get_pixmap(0, 1.0f) == nullptr);
        REQUIRE(cache.get_pixmap(2, 1.0f) == nullptr);
        fz_pixmap* kept = cache.get_pixmap(1, 1.0f);
        REQUIRE(kept);
        fz_drop_pixmap(ctx, kept);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 retain keeps both halves of a spread (#159)",
          "[core][cache][l1][retain]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 8, /*l2*/ 0, ctx);
        for (int p = 0; p < 5; ++p) {
            cache.put_pixmap(p, 1.5f, /*invert=*/true, rgb_pixmap(ctx, 10, 10));
        }
        cache.retain_l1_pages(1.5f, /*invert=*/true, 3, 4);
        REQUIRE(cache.l1_size() == 2);
        REQUIRE(cache.l1_bytes() == 600);
        fz_pixmap* left  = cache.get_pixmap(3, 1.5f, true);
        fz_pixmap* right = cache.get_pixmap(4, 1.5f, true);
        REQUIRE(left);
        REQUIRE(right);
        fz_drop_pixmap(ctx, left);
        fz_drop_pixmap(ctx, right);

        // A page that is not cached keeps nothing in its place, and the cache
        // admits entries again once the pin is released.
        cache.retain_l1_pages(1.5f, /*invert=*/true, 7);
        REQUIRE(cache.l1_size() == 0);
        REQUIRE(cache.l1_bytes() == 0);
        cache.release_l1_pin();
        cache.put_pixmap(0, 1.5f, /*invert=*/true, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 1);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 retain leaves L2 alone (#159)", "[core][cache][l1][retain]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(/*l1*/ 4, /*l2*/ 4, ctx);
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        const fz_rect mb{0.0f, 0.0f, 0.0f, 0.0f};
        cache.put_display_list(0, fz_new_display_list(ctx, mb));
        cache.put_display_list(1, fz_new_display_list(ctx, mb));
        cache.retain_l1_pages(1.0f, /*invert=*/false, 5);
        REQUIRE(cache.l1_size() == 0);
        REQUIRE(cache.l2_size() == 2);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 retain pins L1 to the kept keys until released (#159)",
          "[core][cache][l1][retain]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        // Room for two 300-byte pixmaps by bytes.
        litepdf::core::PageCache cache(/*l1*/ 8, /*l2*/ 0, ctx, /*budget*/ 700);
        cache.put_pixmap(1, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.retain_l1_pages(1.0f, /*invert=*/false, 1, 2);

        // A render that was already running when the tab went to the
        // background lands now: it is not admitted, so it can neither refill
        // the tab nor evict the kept page.
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(3, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        cache.put_pixmap(1, 2.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 1);
        REQUIRE(cache.l1_bytes() == 300);
        // A kept key is admitted.
        cache.put_pixmap(2, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 2);

        cache.release_l1_pin();
        cache.put_pixmap(0, 1.0f, /*invert=*/false, rgb_pixmap(ctx, 10, 10));
        REQUIRE(cache.l1_size() == 2);  // admitted; the budget evicted the LRU
        fz_pixmap* got = cache.get_pixmap(0, 1.0f);
        REQUIRE(got);
        fz_drop_pixmap(ctx, got);
    }
    fz_drop_context(ctx);
}

// (#167) set_l1_capacity: the two-column strip raises the entry cap to 10 and
// a switch back lowers it to 5 with pages still cached (spec 4.5, D5).
namespace {
void put_pages(litepdf::core::PageCache& cache, fz_context* ctx, int first, int last) {
    for (int p = first; p <= last; ++p) {
        fz_pixmap* pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), 10, 10, nullptr, 0);
        cache.put_pixmap(p, 1.0f, /*invert=*/false, pix);
    }
}
}  // namespace

TEST_CASE("PageCache L1 set_l1_capacity shrinks from the LRU tail (#167)", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(5, 0, ctx);
        put_pages(cache, ctx, 0, 4);
        fz_pixmap* got = cache.get_pixmap(0, 1.0f);  // promotes page 0
        REQUIRE(got);
        fz_drop_pixmap(ctx, got);

        cache.set_l1_capacity(2);
        CHECK(cache.l1_size() == 2);
        CHECK(cache.l1_contains(0, 1.0f, false));
        CHECK(cache.l1_contains(4, 1.0f, false));
        CHECK_FALSE(cache.l1_contains(1, 1.0f, false));
        CHECK_FALSE(cache.l1_contains(2, 1.0f, false));
        CHECK_FALSE(cache.l1_contains(3, 1.0f, false));
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 set_l1_capacity grows (#167)", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(2, 0, ctx);
        cache.set_l1_capacity(4);
        put_pages(cache, ctx, 0, 3);
        CHECK(cache.l1_size() == 4);
    }
    fz_drop_context(ctx);
}

TEST_CASE("PageCache L1 set_l1_capacity zero caches nothing (#167)", "[core][cache][l1]") {
    litepdf::core::Document doc;
    REQUIRE_FALSE(doc.open("tests/fixtures/simple.pdf").has_value());
    fz_context* ctx = doc.clone_context();
    REQUIRE(ctx);
    {
        litepdf::core::PageCache cache(5, 0, ctx);
        put_pages(cache, ctx, 0, 1);
        cache.set_l1_capacity(0);
        CHECK(cache.l1_size() == 0);
        put_pages(cache, ctx, 2, 2);
        CHECK(cache.l1_size() == 0);
    }
    fz_drop_context(ctx);
}
