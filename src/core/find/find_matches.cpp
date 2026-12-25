#include "core/find/find_matches.h"
#include <algorithm>

namespace pdfbin::find {

void FindMatches::reset(int from) noexcept
{
    m_entries.clear();
    m_current.reset();
    m_limited.clear();
    m_from = from >= 0 ? std::optional<int>(from) : std::nullopt;
    m_followEnded = false;
}

void FindMatches::clear() noexcept
{
    m_entries.clear();
    m_current.reset();
    m_limited.clear();
    m_from.reset();
    m_followEnded = true;
}

std::optional<int> FindMatches::firstAtOrAfter(int page) const noexcept
{
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].page >= page)
            return static_cast<int>(i);
    }
    if (!m_entries.empty())
        return 0;
    return std::nullopt;
}

bool FindMatches::setPage(int page, int count, bool limitReached)
{
    const std::optional<FindMatchRef> previous = current();
    m_limited.erase(std::remove(m_limited.begin(), m_limited.end(), page), m_limited.end());
    if (limitReached)
        m_limited.push_back(page);
    m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [page](const FindMatchRef& e) { return e.page == page; }), m_entries.end());
    for (int k = 0; k < count; ++k)
        m_entries.push_back(FindMatchRef{ page, k });
    std::stable_sort(m_entries.begin(), m_entries.end(), [](const FindMatchRef& a, const FindMatchRef& b) { return a.page != b.page ? a.page < b.page : a.index < b.index; });
    const bool following = !m_followEnded && m_from.has_value();
    if (m_from.has_value() && !m_followEnded) {
        m_current = firstAtOrAfter(*m_from);
    } else {
        // A match the user picked keeps its identity; without one, the list's first is current
        // without the view moving.
        m_current.reset();
        if (previous) {
            for (size_t i = 0; i < m_entries.size(); ++i) {
                if (m_entries[i] == *previous) {
                    m_current = static_cast<int>(i);
                    break;
                }
            }
        }
        if (!m_current)
            m_current = firstAtOrAfter(0);
    }
    return following && current() != previous;
}

std::optional<int> FindMatches::step(bool back) noexcept
{
    const int n = count();
    if (n == 0)
        return std::nullopt;
    if (m_current) {
        const int c = *m_current;
        m_current = back ? (c + n - 1) % n : (c + 1) % n;
    } else {
        m_current = back ? n - 1 : 0;
    }
    stopFollowing();
    return m_current;
}

std::optional<FindMatchRef> FindMatches::current() const noexcept
{
    if (!m_current || *m_current < 0 || *m_current >= static_cast<int>(m_entries.size()))
        return std::nullopt;
    return m_entries[static_cast<size_t>(*m_current)];
}

} // namespace pdfbin::find
