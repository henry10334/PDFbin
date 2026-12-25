// PDFbin - the matches of a search across a document's pages, in document order, and the current
// one. Port of pdfcraft craft-libs crates/text/src/find/matches.rs (`FindMatches`): pages report
// their matches as they are searched (`setPage`). Until the user steps or moves the view, the
// current match follows the page the search started from (Acrobat): a page searched late may still
// supply an earlier match.
#pragma once
#include <optional>
#include <vector>

namespace pdfbin::find {

// A match's place: its page and its index among that page's matches, in order.
struct FindMatchRef {
    int page = 0;
    int index = 0;
    bool operator==(const FindMatchRef&) const = default;
};

class FindMatches {
public:
    // A new search from the page `from` (the page shown when it started; -1 = none).
    void reset(int from) noexcept;
    // No matches, no current match, following ended.
    void clear() noexcept;

    // Replaces `page`'s matches with `count` of them (`limitReached`: the page had more than the
    // search's limit, so the count is a lower bound). The current match stays on the same page
    // and index when it is still there; while following, it becomes the first match at or after
    // the search's start page. Returns whether the current match changed while following (the
    // app scrolls to it then; a match the user moved away from is listed, never revealed).
    bool setPage(int page, int count, bool limitReached);

    // The first match at or after `page`, or the first match when none follows (a search wraps
    // round the document): its index in document order.
    std::optional<int> firstAtOrAfter(int page) const noexcept;

    // The next (with `back` the previous) match, wrapping round; the user's choice, so following
    // ends. None without matches. Returns the match's index in document order.
    std::optional<int> step(bool back) noexcept;

    // The user moved the view (page box, thumbnails, outline, scrolling): following ends, and a
    // page searched later no longer moves the current match.
    void stopFollowing() noexcept { m_from.reset(); m_followEnded = true; }

    int count() const noexcept { return static_cast<int>(m_entries.size()); }
    std::optional<int> currentIndex() const noexcept { return m_current; }
    // The current match's place, if one is chosen.
    std::optional<FindMatchRef> current() const noexcept;
    // Whether a page had more matches than the limit, so the count is a lower bound.
    bool limitReached() const noexcept { return !m_limited.empty(); }
    // The page the search started from, while it follows.
    std::optional<int> from() const noexcept { return m_followEnded ? std::nullopt : m_from; }

private:
    std::vector<FindMatchRef> m_entries;        // document order: by page, then index
    std::optional<int> m_current;               // index into m_entries
    std::optional<int> m_from;                  // the start page while following
    bool m_followEnded = true;
    std::vector<int> m_limited;
};

} // namespace pdfbin::find
