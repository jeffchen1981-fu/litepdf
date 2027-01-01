#pragma once

// core::Document — UI-agnostic wrapper around MuPDF's fz_document.
// PIMPL: no MuPDF types leak through this header, so UI code (Phase 3+)
// can include Document.hpp without pulling fitz.h.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/EscrowContext.hpp"
#include "core/TextSelection.hpp"

// Forward-declare fz_context so this header can expose clone_context() without
// pulling in <mupdf/fitz.h>. The PIMPL stays MuPDF-free for public consumers.
// In C++ a bare struct-tag forward declaration is compatible with MuPDF's
// `typedef struct fz_context fz_context;` — the struct tag and typedef name
// can coexist in the same TU without conflict. We use this simpler form so
// Document.hpp stays free of MuPDF headers (PIMPL discipline).
struct fz_context;

namespace litepdf::core {

namespace detail {
struct TextPageAccess;        // core/detail/TextPageAccess.hpp (#98)
struct SharedDocumentAccess;  // core/detail/SharedDocumentAccess.hpp (#229)
struct ChapterPagesAccess;    // core/detail/ChapterPagesAccess.hpp (#232)
}

struct PageSize {
    float width_pt;
    float height_pt;
};

class Document {
public:
    enum class OpenError {
        FileNotFound,
        UnsupportedFormat,
        NeedsPassword,
        BadPassword,
        Corrupted,
        OutOfMemory,
        // The file name has no UTF-8 form (an unpaired UTF-16 surrogate,
        // which NTFS allows). litepdf hands MuPDF a UTF-8 file name
        // (fz_open_document here, and again in the render and search
        // workers), so such a file is refused rather than opened.
        UnconvertiblePath,
        Other
    };

    Document();
    ~Document();

    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;
    Document(Document&&) noexcept;
    Document& operator=(Document&&) noexcept;

    // Returns std::nullopt on success, an OpenError otherwise.
    // If NeedsPassword is returned, call authenticate(password) then retry.
    [[nodiscard]] std::optional<OpenError> open(const std::filesystem::path& path);

    [[nodiscard]] bool is_open() const noexcept;
    void close() noexcept;

    // (#229) True when the document is open and MuPDF opened it as FictionBook2
    // (its FZ_META_FORMAT, read once at open). The content decides, not the
    // file name: FB2 content named .svg is FB2, a PDF named .fb2 is not. A tab
    // whose document is FB2 lends it to its render worker and search session
    // instead of each opening a copy (ui::make_document_view).
    [[nodiscard]] bool is_fb2() const noexcept;

    // (#276) True when the document is open and is a PDF that asks to be read
    // right to left (/ViewerPreferences /Direction /R2L, read once at open). False
    // for every other format.
    [[nodiscard]] bool reads_right_to_left() const noexcept;

    // For encrypted documents. Returns true if password accepted. An accepted
    // document whose pages cannot be counted is closed rather than reported
    // as a wrong password, so check is_open() after a true return (#119).
    // The internal NUL-terminated copy of the password is wiped before
    // this method returns (Phase 8 D3). Callers are still responsible
    // for zeroing the buffer they own; this method only guarantees the
    // copy MuPDF sees is not retained in heap memory.
    [[nodiscard]] bool authenticate(std::string_view password);

    // Metadata
    // Read once while opening and cached, so this never calls into MuPDF and
    // throws only std::logic_error when the document is not open (#119).
    [[nodiscard]] std::size_t page_count() const;
    [[nodiscard]] PageSize page_size(std::size_t index) const;

    // Fills every empty entry of `sizes` with that page's page_size(), all
    // under one hold of the gate (#239): a page_size call per page leaves the
    // gate free between two pages, and a borrowing render worker or search
    // scan (an FB2 tab) can take it there. Entry i is page i. An entry already
    // set is kept as it is. An entry whose page_size() throws, or that lies
    // past the last page, stays empty; any size page_size() returns is stored
    // as it is, usable or not (a CBZ page MuPDF cannot decode). Throws
    // std::logic_error when the document is not open.
    void size_pages(std::vector<std::optional<PageSize>>& sizes) const;

    // A hint that every page's size is about to be read. For a CBZ it reads
    // every page entry's first bytes into the file cache at once, so the
    // per-page header reads that follow do not wait one at a time (#176); it
    // does that once per opened document; for an XPS it binds the direct route
    // to MuPDF's zip directory and reads every page part's first bytes ahead
    // (#227); nothing for other formats. True when this call did it.
    bool read_ahead_page_sizes() const;

    // Returns the plain text of page `index`, with newlines preserved.
    [[nodiscard]] std::string page_text(std::size_t index) const;

    // Outline: flat list of entries with indent depth, title, and target page.
    struct OutlineEntry {
        int depth;
        std::string title;
        std::size_t page_index;  // 0-based; kNoPage if not a page link
    };
    static constexpr std::size_t kNoPage = static_cast<std::size_t>(-1);
    [[nodiscard]] std::vector<OutlineEntry> outline() const;

    // ------------------------------------------------------------------
    // Search (Phase 6)
    // ------------------------------------------------------------------
    // Stateless per-page search. core::SearchSession drives the cursor/cache
    // and epoch-based cancellation on top of the same per-page search (see
    // page_hits below).
    //
    // Search options. On MuPDF 1.28.7 all three are honored via the
    // incremental fz_search matcher; see SearchQuery.hpp for the
    // flag->needle/options translation.
    struct SearchFlags {
        bool match_case = false;
        bool whole_word = false;
        bool regex      = false;
    };

    // One search hit on a page. Coordinates are in PDF user space (points),
    // same convention as page_size(). The quad corners are stored as plain
    // floats to keep this header MuPDF-free.
    struct PageHit {
        float ul_x = 0, ul_y = 0;  // upper-left
        float ur_x = 0, ur_y = 0;  // upper-right
        float ll_x = 0, ll_y = 0;  // lower-left
        float lr_x = 0, lr_y = 0;  // lower-right
        // The matched page text with some text around it, on one line, for the
        // results panel (#272; detail/HitSnippet.hpp has the rules). A match that
        // wraps gives one hit per line, and each carries the whole match.
        std::string snippet_utf8;
    };

    // Returns all hits for `needle_utf8` on `page`. Empty needle → empty
    // result (matches MuPDF's own behavior in fz_search_stext_page).
    //
    // @param page        0-based page index.
    // @param needle_utf8 UTF-8 query. Empty returns {}.
    // @param flags       Case sensitivity, whole-word, and regex. ALL honored
    //                    on MuPDF 1.28.7 via the incremental fz_search matcher
    //                    (see SearchQuery.hpp for the flag->needle/options
    //                    translation). An invalid regex throws inside MuPDF,
    //                    is caught, and yields an empty result — callers
    //                    pre-validate via query_compiles().
    //
    // Not cancellable. The body is detail::page_hits_on (core/detail/
    // PageHitsAccess.hpp), which a search scan calls with a cookie on its own
    // context, and on its own document (#130) or, for an FB2 tab, on this
    // Document's under the gate (#229).
    //
    // Thread-safety: SAFE to call concurrently from multiple threads on
    // the same Document instance. The Document's gate (a Foreground hold)
    // serialises this method with every other user of this Document's context
    // and document, a borrowing render worker or search scan included (#229)
    // -- MuPDF's fz_try/fz_catch uses a per-ctx error stack that is not
    // thread-safe, so this serialization is mandatory.
    [[nodiscard]] std::vector<PageHit> page_hits(
        std::size_t page,
        std::string_view needle_utf8,
        SearchFlags flags) const;

    // One-shot validity check: compiles the regex/whole-word needle under
    // `flags`. Returns false iff the pattern fails to compile. Empty needle or
    // a pure-literal query → true (no compile needed). Returns true when no
    // document is open (can't validate; the UI only calls this with an active
    // doc). Cheap: no page is loaded/searched.
    [[nodiscard]] bool query_compiles(std::string_view needle_utf8, SearchFlags flags) const;

    // Returns a freshly cloned fz_context* suitable for use on another
    // thread. MuPDF contexts are not thread-safe; RenderEngine's worker
    // threads each get their own clone via this method.
    //
    // Returns nullptr if:
    //  - Document is not yet open (no source fz_document to associate), OR
    //  - fz_clone_context itself fails (e.g., out-of-memory).
    // Caller MUST tolerate nullptr and treat it as a recoverable error
    // (not just "not opened" — OOM is possible too).
    //
    // Caller owns the returned pointer and MUST release it with
    // fz_drop_context() when done.
    //
    // A bare clone must NOT outlive this Document: its lock callbacks point into
    // the Document's lock table, and freeing it tears down colour profiles that
    // MuPDF frees through the context this Document was built on. A context that
    // has to survive the Document -- anything posted across a thread or held
    // across a tab close -- must be a core::EscrowContext
    // (core/EscrowContext.hpp), which keeps both the lock table and that root
    // context alive.
    //
    // Thread-safety: safe to call from multiple threads simultaneously.
    // fz_clone_context internally acquires FZ_LOCK_ALLOC when bumping
    // shared-context refcounts, and the lock table installed by the
    // Impl ctor uses std::mutex under the hood. The Document (and its
    // underlying fz_context) must not be destroyed while any call is
    // in progress.
    [[nodiscard]] fz_context* clone_context() const;

    // An EscrowContext cloned from this Document's context: the context a
    // search session scans on, whether it opened its own document on it (#130)
    // or borrows this Document's (#229). Unlike a bare clone_context(), it may
    // outlive this Document.
    //
    // Empty if the Document is not open or the clone fails (out of memory).
    // Takes no gate: the clone locks through the family's lock table, as
    // clone_context() does.
    [[nodiscard]] EscrowContext clone_escrow_context() const;

    // Returns the path that was last successfully passed to open(). If the
    // document is not open (or was never opened), returns a reference to an
    // empty path. Render workers and search sessions that do not share this
    // Document's document (DocumentShare::Own) open the file again by this
    // path on their own context, so two pages can interpret in parallel;
    // shared ones (an FB2, #229) never read it. A non-empty path always has a
    // UTF-8 form: open() refuses one that does not (UnconvertiblePath), so the
    // workers' own u8string() cannot fail on the name.
    [[nodiscard]] const std::filesystem::path& source_path() const noexcept;

    // ------------------------------------------------------------------
    // Synchronous render escape hatch (Phase 8.5)
    // ------------------------------------------------------------------
    // Renders a page to a BGRA pixmap on this Document's internal
    // fz_context, invokes the callback with the pixel data, then drops
    // the pixmap. Used by PrintJob (UI-thread, synchronous, modal) so
    // that authentication state on encrypted PDFs and layout state on
    // reflowable formats (ePub, CBZ) are preserved -- a cloned context
    // would lose both.
    //
    // Caller MUST consume `bgra` only inside the callback; the pointer
    // is invalidated when the callback returns. Pixel order is BGRA
    // (4 bytes per pixel) top-down (row 0 = top of page).
    //
    // scale_x_px_per_pt, scale_y_px_per_pt: feed directly into fz_scale().
    // rotate_90: if true, the matrix prepends a 90 degree pre-rotation
    // (auto-rotate logic, computed by the caller).
    //
    // Returns false if page_idx is out of range, document is not open,
    // or rendering fails. On false, callback is not invoked.
    //
    // Thread-safety: SAFE concurrently with other Document methods on
    // the same instance. The render holds the Document's gate (Foreground,
    // ~50-300ms at print DPI); a borrowing render worker or search scan waits
    // for it, workers and scans on their own documents do not. The gate is
    // RELEASED before `callback` runs (#229): PrintJob's callback runs its
    // abort_proc, which dispatches every queued message on the UI thread, and a
    // dispatched call into this Document, or a tab close that joins a worker
    // waiting for the gate, must not find it held. The callback may even
    // destroy this Document: nothing after it touches the Document, and the
    // pixmap is dropped through an escrow context of its own.
    [[nodiscard]] bool with_rendered_page(
        std::size_t page_idx,
        float scale_x_px_per_pt,
        float scale_y_px_per_pt,
        bool  rotate_90,
        const std::function<void(int width_px,
                                 int height_px,
                                 const std::uint8_t* bgra_top_down)>& callback) const;

    // ------------------------------------------------------------------
    // Text selection (#52)
    // ------------------------------------------------------------------
    // One page's extracted text, independent of this Document's lifetime.
    //
    // The handle owns a ref on the page's fz_stext_page and its OWN
    // core::EscrowContext -- a cloned context that also keeps the MuPDF lock
    // table alive. Both are required: closing a tab destroys the Document
    // before anything tells the canvas (TabList::remove runs before
    // PdfCanvas::set_view), so a handle bound to the Document's context would
    // be dropped through a freed context, and a bare clone through a freed lock
    // table (spec §3.3, #61).
    //
    // Coordinates are MuPDF page space; see SelPoint in core/TextSelection.hpp.
    //
    // Thread-safety: only acquiring a handle (Document::text_page) takes the
    // Document's gate. Every method below is lock-free: it reads an immutable
    // structure the handle holds a ref to, and copy() allocates on the handle's
    // own escrow, whose error stack is its own (spec §3.2).
    //
    // A handle is single-threaded, though: full_range() memoises the page's
    // first and last edges into the handle (warmed at acquisition, so a drag
    // never pays for the walk), and highlight() records that it has logged its
    // quad cap; two threads calling either on the same handle would race on
    // those writes. The rule covers every handle that shares one Impl (share()):
    // they are used on one thread at a time. In practice that is the UI thread,
    // because the render worker gives up its only handle when it posts it.
    class TextPage {
    public:
        TextPage() noexcept;
        ~TextPage();
        TextPage(TextPage&&) noexcept;
        TextPage& operator=(TextPage&&) noexcept;
        TextPage(const TextPage&)            = delete;
        TextPage& operator=(const TextPage&) = delete;

        [[nodiscard]] bool valid() const noexcept;
        [[nodiscard]] int  page()  const noexcept;   // -1 when empty

        // A second handle on the same page object (#98). The stext page and its
        // escrow context are released when the LAST share goes. Copying stays
        // deleted so a share is always explicit. Empty from an empty handle.
        [[nodiscard]] TextPage share() const noexcept;

        // Snapped COPIES. Deliberately returns rather than taking in-out
        // references: fz_snap_selection reorders its in-out points, and writing
        // that back over a raw anchor walks every backward drag (spec §2).
        // Words / Lines: the ends come back in reading order (a before b).
        // Chars: the inputs come back unchanged -- MuPDF's own viewer passes raw
        // points through in that mode, and nothing is gained by snapping.
        struct Snapped { SelPoint a, b; };
        [[nodiscard]] Snapped snap(SelPoint a, SelPoint b, SelectMode mode) const noexcept;

        // Merged per-line highlight quads for the text between a and b.
        [[nodiscard]] std::vector<Quad> highlight(SelPoint a, SelPoint b) const;

        // Two points bracketing every character on the page, for Select All
        // through the ordinary highlight()/copy() path (spec §3.4): the LEADING
        // edge of the first character and the TRAILING edge of the last, each
        // at mid-height. False on a page with no text, or on an empty handle.
        [[nodiscard]] bool full_range(SelPoint& first, SelPoint& last) const noexcept;

        // UTF-8 text between a and b, CRLF line endings. Empty on an empty
        // handle or an allocation failure; never throws a MuPDF error.
        [[nodiscard]] std::string copy(SelPoint a, SelPoint b) const;

    private:
        friend struct detail::TextPageAccess;
        struct Impl;
        std::shared_ptr<Impl> impl_;
    };

    // A handle on page `page`'s text. Empty if the document is not open (an
    // encrypted one counts as not open until authenticate succeeds), `page` is
    // out of range, or extraction or the context clone fails. Callers MUST
    // tolerate an empty handle -- a drag that cannot acquire one simply does not
    // start.
    //
    // The build itself is detail::TextPageAccess::build (core/detail/
    // TextPageAccess.hpp), shared with the render worker's prefetch (#98).
    //
    // noexcept, and it takes the Document's gate (Foreground): a caller that
    // already holds the gate on this thread gets an empty handle rather than the
    // std::terminate a throw out of a noexcept function would be (#70). Do not
    // rely on that -- the empty handle is silent. Nothing may call this under
    // the gate.
    [[nodiscard]] TextPage text_page(std::size_t page) const noexcept;

private:
    friend struct detail::SharedDocumentAccess;
    friend struct detail::ChapterPagesAccess;
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // page_size's work, for a caller that already holds the gate.
    PageSize page_size_held(std::size_t index) const;
};

} // namespace litepdf::core
