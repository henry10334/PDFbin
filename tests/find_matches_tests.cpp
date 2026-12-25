// PDFbin - checks of find::FindMatches against craft-libs text/src/find/matches.rs.
#include "core/find/find_matches.h"
#include <cstdio>
#include <string>
#include <vector>

using pdfbin::find::FindMatchRef;
using pdfbin::find::FindMatches;

namespace {

int g_failed = 0, g_checks = 0;

void check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::fprintf(stderr, "FAIL find_matches: %s\n", what);
    }
}

}

int runFindMatchesTests()
{
    // A search from page 2 of a five-page document, pages searched in order.
    FindMatches m;
    m.reset(2);
    check(m.count() == 0 && !m.current(), "nothing until a page reports");
    check(m.step(true) == std::nullopt, "stepping without matches is nothing");
    // Page 2 has no match; page 3 has two: the first at or after the start page becomes current
    // while following, and the app is told to reveal it.
    check(!m.setPage(2, 0, false), "no match on the start page: nothing to reveal");
    check(m.setPage(3, 2, false), "the first match at or after the start page is revealed");
    check(m.current() == FindMatchRef{ 3, 0 }, "current is page 3's first match");
    // A page searched late (page 0) supplies an earlier match only if it is at or after the start
    // page: page 0 is before 2, so the current stays on page 3.
    check(!m.setPage(0, 1, false), "a match before the start page does not move the current one");
    check(m.current() == FindMatchRef{ 3, 0 }, "still page 3's first match");
    // The same page reporting again with the same matches: the current match keeps its identity.
    check(!m.setPage(3, 2, false), "the same matches again change nothing");
    check(m.current() == FindMatchRef{ 3, 0 }, "the current match kept");
    // Stepping ends following: the next match, then wrapping round the document.
    check(m.step(false) == 2, "next: index 2 in document order (page 3's second match, after page 0's)");
    check(m.current() == FindMatchRef{ 3, 1 }, "current is page 3's second match");
    check(m.step(false) == 0, "wraps round to page 0's match");
    check(m.current() == FindMatchRef{ 0, 0 }, "current wrapped");
    check(!m.from().has_value(), "stepping ended following");
    // After following ended, a late page with an earlier match is listed but not revealed, and
    // the current keeps its identity.
    check(!m.setPage(1, 1, false), "not following: nothing revealed");
    check(m.current() == FindMatchRef{ 0, 0 } && m.count() == 4, "current kept, four matches");
    check(m.step(true) == 3, "back from the first wraps to the last (page 3's second)");
    // The limit flag.
    FindMatches l;
    l.reset(0);
    check(!l.limitReached(), "no limit yet");
    l.setPage(0, 512, true);
    check(l.limitReached() && l.current() == FindMatchRef{ 0, 0 }, "a limited page is marked, its first match current");
    l.clear();
    check(l.count() == 0 && !l.current() && !l.limitReached(), "clear");
    // Without a start page (reset(-1)), the first match is current without the view moving.
    FindMatches f;
    f.reset(-1);
    check(!f.setPage(4, 1, false), "no start page: the first match is current without a reveal");
    check(f.current() == FindMatchRef{ 4, 0 }, "the first match current");
    std::printf("find_matches_tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed;
}
