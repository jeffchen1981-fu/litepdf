#pragma once

// core::PageCache — per-tab two-tier LRU cache over MuPDF refcounted objects.
// L1 (this task): fz_pixmap, keyed by (page_num, scale). Used for direct blit.
// L2 (Task 9): fz_display_list, keyed by page_num. Zoom-independent.
//
// Header stays MuPDF-free: only forward declarations of fz_* types.

#include <cstddef>
#include <memory>
#include <vector>

// Forward decls (header stays MuPDF-free).
struct fz_pixmap;
struct fz_display_list;
struct fz_context;

namespace litepdf::core {

// (#49) Default L1 byte budget per tab. One top-rung (800%) A4 pixmap on a
// 200% display is ~489 MiB, so this keeps the current page and the next one
// there, and both halves of a spread.
inline constexpr std::size_t kDefaultL1BudgetBytes = std::size_t{1} << 30;

/// Per-tab two-tier LRU cache over MuPDF refcounted objects.
///
/// L1 (this task): fz_pixmap, keyed by (page_num, scale). Used for
/// direct blit. L2 (Task 9): fz_display_list, keyed by page_num.
/// Zoom-independent for fast re-rasterize.
///
/// Refcount contract (CRITICAL):
///   put_pixmap(page, scale, pix): cache TAKES the caller's reference.
///     Caller must NOT drop after calling put; cache drops on
///     eviction and on destruction. put_pixmap with a null pix is a
///     no-op (cache takes nothing; there is nothing to drop).
///   get_pixmap(page, scale): returns nullptr on miss. On hit, cache
///     fz_keep_pixmap's the entry and returns — caller OWNS the
///     returned ref and MUST fz_drop_pixmap when done.
///
/// Thread-safety: all methods take a std::mutex. Safe for concurrent
/// access from multiple worker threads.
///
/// Precondition: the fz_context passed at construction MUST outlive
/// the cache. It is used for all internal keep/drop operations.
/// Refcount ops are atomic across clones of the same root context,
/// so passing any clone is fine.
///
/// (#49) L1 is bounded twice: by `l1_capacity` entries and by
/// `l1_budget_bytes` of pixmap samples. A new entry evicts LRU entries
/// until both hold. The newest entry is always kept, even one larger than
/// the whole budget on its own, so such a page is still cached -- alone; a
/// zero `l1_capacity` still caches nothing. (#167) The entry cap can change
/// after construction (set_l1_capacity): the two-column strip holds 10.
class PageCache {
public:
    PageCache(std::size_t l1_capacity, std::size_t l2_capacity, fz_context* ctx,
              std::size_t l1_budget_bytes = kDefaultL1BudgetBytes);
    ~PageCache();

    PageCache(const PageCache&) = delete;
    PageCache& operator=(const PageCache&) = delete;
    PageCache(PageCache&&) = delete;
    PageCache& operator=(PageCache&&) = delete;

    // L1 — pixmap, keyed by (page_num, scale, invert). The `invert` axis
    // (Phase 8 D8) lets the inverted and non-inverted pixmaps for the
    // same (page, scale) coexist so toggling Ctrl+Shift+I doesn't blow
    // away the cache for the previously-shown polarity. Default `false`
    // matches pre-Phase-8 behavior — callers that don't care about
    // invert can omit the parameter.
    fz_pixmap* get_pixmap(int page_num, float scale, bool invert = false);
    void       put_pixmap(int page_num, float scale, bool invert, fz_pixmap* pix);

    // (#55) Whether L1 holds (page_num, scale, invert). Under the mutex, but
    // unlike get_pixmap it neither refreshes the entry's LRU recency nor keeps
    // the pixmap: a scheduler query must not reorder L1.
    bool l1_contains(int page_num, float scale, bool invert) const;

    // (#167) Changes the L1 entry cap. Shrinking evicts from the LRU tail until
    // at most `n` entries remain; the byte budget and the #159 pin are
    // untouched. Zero caches nothing from then on, as at construction.
    void set_l1_capacity(std::size_t n);

    // L2 — display list, zoom-independent, keyed by page_num.
    // (Phase 8 D8) L2 stays single-key — display lists are polarity-
    // independent, and keying L2 by invert would (a) duplicate identical
    // entries and (b) lose the display-list build savings on toggle.
    // Refcount contract mirrors L1:
    //   put_display_list: cache TAKES caller's ref; drops on evict/replace/destroy.
    //   get_display_list: nullptr on miss; on hit, returns fz_keep_display_list'd
    //     ref (caller owns, must fz_drop_display_list when done).
    fz_display_list* get_display_list(int page_num);
    void             put_display_list(int page_num, fz_display_list* list);

    // Phase 6: read-only display list access for search.
    // Returns a borrowed, non-owning fz_display_list* if page `p` is
    // currently in L2; nullptr otherwise. Does NOT update the LRU
    // recency — search must be a neutral observer, never a cache
    // pollutant (see Phase 6 design D3/D16).
    //
    // Thread-safety: same std::mutex as get_display_list. Safe to call
    // concurrently from search worker threads.
    //
    // Lifetime: the returned pointer is valid only while the cache still
    // holds that page in L2. A concurrent put_display_list that evicts
    // page `p` may drop the last reference. Callers reading the display
    // list with MuPDF routines that yield the lock (e.g., during page
    // parse) must fz_keep_display_list the pointer first to guarantee
    // survival across the call.
    fz_display_list* peek_display_list(int page_num) const;

    // (#159) Drops every L1 entry except `page` and `other_page` (-1 for
    // none) at `scale` and `invert` -- what a tab shows, kept when it goes to
    // the background. L2 is untouched. It also PINS L1 to those keys:
    // until release_l1_pin(), put_pixmap admits only them and drops anything
    // else, so a render that was already running when the tab left cannot
    // refill L1 or evict the kept pages.
    void retain_l1_pages(float scale, bool invert, int page, int other_page = -1);

    // (#159, #55) The same for a set of pages: a continuous-scroll tab keeps
    // every page it shows. An empty set empties L1 and admits nothing until
    // release_l1_pin().
    //
    // Overload trap: a braced list of zero or one int ({}, {page}) converts to
    // int by identity and binds the overload above ({} means page 0). Always
    // pass an explicitly constructed std::vector<int>.
    void retain_l1_pages(float scale, bool invert, const std::vector<int>& pages);
    void release_l1_pin();

    void clear();                 // drops all cached entries (L1 + L2)
    std::size_t l1_size() const;  // for tests
    std::size_t l1_bytes() const; // for tests: pixmap bytes L1 holds (#49)
    std::size_t l2_size() const;  // for tests

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace litepdf::core
