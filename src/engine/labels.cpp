// Page labels carried into the documents Extract, Split and Combine make (pdfcraft
// organize/src/labels.rs `collect_page_labels` / `finish_page_labels`), the span check every
// label edit runs before changing anything (`check_spans`), and the ranges moving with the
// pages a delete removes (`drop_deleted_pages`).
#include "engine/organize.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pdfbin::organize {

using mupdf::Error;
using mupdf::guarded;
using pdfbin::ObjRef;

namespace {

constexpr size_t kMaxLabelBytes = 1024;
constexpr size_t kMaxPrefixTotalBytes = 4u << 20;
constexpr size_t kMaxLabelTreeWork = 200000;

[[noreturn]] void invalidLabel(const std::string& reason)
{
    fail("Page labels could not be processed: " + reason);
}

// The number of page `page` in range `r` (pdfcraft LabelRange::number).
uint32_t rangeNumber(const LabelRange& r, int64_t page)
{
    if (r.style == LabelStyle::None)
        return r.first;                                      // /St is ignored when the range has no numbering style
    const int64_t offset = page - r.start;
    if (offset < 0 || offset > UINT32_MAX)
        invalidLabel("a page number is too large");
    const uint64_t sum = static_cast<uint64_t>(r.first) + static_cast<uint64_t>(offset);
    if (sum > UINT32_MAX)
        invalidLabel("a page number overflows");
    return static_cast<uint32_t>(sum);
}

// The label of page `page` in range `r` (pdfcraft LabelRange::label); throws when it would not fit.
std::string rangeLabel(const LabelRange& r, int64_t page)
{
    if (r.prefix.size() > kMaxLabelBytes)
        invalidLabel("a prefix exceeds 1024 UTF-8 bytes");
    const uint32_t number = rangeNumber(r, page);
    std::string out = r.style == LabelStyle::None ? std::string() : Document::formatLabel(r.style, number);
    if (out.size() > kMaxLabelBytes - r.prefix.size())
        invalidLabel("a label exceeds 1024 UTF-8 bytes");
    return r.prefix + out;
}

LabelRange defaultRange()
{
    LabelRange r;
    r.start = 0;
    r.style = LabelStyle::Decimal;
    r.first = 1;
    return r;
}

// Decimal numbering that shows the source page's physical number (`srcPage` is 0-based).
LabelRange sourcePhysicalRange(int dstStart, int srcPage)
{
    LabelRange r;
    r.start = dstStart;
    r.style = LabelStyle::Decimal;
    r.first = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(srcPage) + 1, 1, 0xFFFFFFFFLL));
    return r;
}

// The byte length of the Roman numeral for `n`: n / 1000 copies of m, then the hundreds, tens and
// units, each a table lookup (pdfcraft roman_len).
uint64_t romanLen(uint64_t n)
{
    static const uint64_t units[10] = { 0, 1, 2, 3, 2, 1, 2, 3, 4, 2 };
    auto digit = [&](uint64_t place) { return units[place % 10]; };
    return n / 1000 + digit(n / 100) + digit(n / 10) + digit(n);
}

// The longest Roman numeral among lo..=hi, in bytes (pdfcraft longest_roman).
uint64_t longestRoman(uint64_t lo, uint64_t hi)
{
    const uint64_t first = lo / 1000, last = hi / 1000;
    if (first == last) {
        uint64_t best = 0;
        for (uint64_t n = lo; n <= hi; ++n)
            best = std::max(best, romanLen(n));
        return best;
    }
    uint64_t head = 0, tail = 0;
    for (uint64_t n = lo; n <= first * 1000 + 999; ++n)
        head = std::max(head, romanLen(n));
    for (uint64_t n = last * 1000; n <= hi; ++n)
        tail = std::max(tail, romanLen(n));
    // Each whole thousand between the ends peaks at its thousand plus 12 (for 888); the last is largest.
    const uint64_t middle = last - first >= 2 ? (last - 1) + 12 : 0;
    return std::max({ head, tail, middle });
}

// The longest numeral `style` writes for the numbers lo..=hi (1 <= lo <= hi), in bytes.
uint64_t longestNumeral(LabelStyle style, uint64_t lo, uint64_t hi)
{
    switch (style) {
    case LabelStyle::Decimal: {
        // Decimal and alphabetic numerals only grow with the number, so the last one is longest.
        uint64_t digits = 1;
        while (hi >= 10) {
            hi /= 10;
            ++digits;
        }
        return digits;
    }
    case LabelStyle::UpperAlpha:
    case LabelStyle::LowerAlpha: return hi >= 1 ? (hi - 1) / 26 + 1 : 1;
    case LabelStyle::UpperRoman:
    case LabelStyle::LowerRoman: return longestRoman(lo, hi);
    case LabelStyle::None: return 0;
    }
    return 0;
}

// The source's label ranges, sorted by start, the later of two equal starts winning (pdfcraft
// checked_ranges, read with a work budget); empty when there is none or it can't be read.
std::vector<LabelRange> sourceRanges(fz_context* ctx, pdf_document* src, bool& readable)
{
    std::vector<LabelRange> ranges;
    readable = true;
    // The walk's containers live outside the fz_try: a longjmp past them must not skip a
    // destructor (the discipline in mupdf_raii.h).
    std::vector<pdf_obj*> stack;
    std::set<int> seen;
    std::vector<std::pair<int, LabelRange>> found;
    try {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, src), PDF_NAME(Root));
            pdf_obj* tree = root ? pdf_dict_get(c, root, PDF_NAME(PageLabels)) : nullptr;
            if (!tree)
                return;
            stack.push_back(tree);
            int work = static_cast<int>(kMaxLabelTreeWork);
            while (!stack.empty()) {
                pdf_obj* nodeRef = stack.back();
                stack.pop_back();
                if (pdf_is_indirect(c, nodeRef) && !seen.insert(pdf_to_num(c, nodeRef)).second)
                    continue;
                if (--work < 0)
                    fz_throw(c, FZ_ERROR_LIMIT, "the number tree has too many entries");
                pdf_obj* node = pdf_resolve_indirect(c, nodeRef);
                if (!pdf_is_dict(c, node))
                    continue;
                pdf_obj* nums = pdf_resolve_indirect(c, pdf_dict_gets(c, node, "Nums"));
                if (pdf_is_array(c, nums)) {
                    const int len = pdf_array_len(c, nums);
                    for (int i = 0; i + 1 < len; i += 2) {
                        pdf_obj* startObj = pdf_resolve_indirect(c, pdf_array_get(c, nums, i));
                        if (!pdf_is_int(c, startObj))
                            continue;
                        pdf_obj* spec = pdf_resolve_indirect(c, pdf_array_get(c, nums, i + 1));
                        if (!pdf_is_dict(c, spec))
                            continue;
                        LabelRange r;
                        r.start = pdf_to_int(c, startObj);
                        r.prefix = stringBytes(c, pdf_dict_gets(c, spec, "P"));
                        const std::string s = nameOf(c, spec, "S");
                        r.style = s == "D" ? LabelStyle::Decimal : s == "R" ? LabelStyle::UpperRoman : s == "r" ? LabelStyle::LowerRoman : s == "A" ? LabelStyle::UpperAlpha : s == "a" ? LabelStyle::LowerAlpha : LabelStyle::None;
                        long long first = 1;
                        if (pdf_obj* st = pdf_resolve_indirect(c, pdf_dict_gets(c, spec, "St")); st && pdf_is_int(c, st))
                            first = std::max<long long>(1, pdf_to_int64(c, st));
                        r.first = static_cast<uint32_t>(std::min<long long>(first, 0xFFFFFFFFLL));
                        found.emplace_back(r.start, r);
                    }
                }
                pdf_obj* kids = pdf_resolve_indirect(c, pdf_dict_gets(c, node, "Kids"));
                if (pdf_is_array(c, kids)) {
                    const int len = pdf_array_len(c, kids);
                    if ((work -= len) < 0)
                        fz_throw(c, FZ_ERROR_LIMIT, "the number tree has too many entries");
                    for (int i = len - 1; i >= 0; --i)
                        stack.push_back(pdf_array_get(c, kids, i));
                }
            }
            std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (const auto& [start, r] : found) {
                if (!ranges.empty() && ranges.back().start == start)
                    ranges.back() = r;
                else
                    ranges.push_back(r);
            }
        });
    } catch (const Error&) {
        ranges.clear();
        readable = false;
    }
    return ranges;
}

// Whether writePageLabelRanges can store `r` while it covers r.start..end (`end` exclusive).
bool rangeWritable(const LabelRange& r, int end)
{
    try {
        rangeLabel(r, r.start);
        checkLabelSpans(std::vector<LabelRange>{ r }, end);
        return true;
    } catch (const Error&) {
        return false;
    }
}

// Append `r` to `merged`, leaving it out when it merely continues the previous range (same style
// and prefix, and the previous numbering reaches exactly its first number); `prefixLeft` bounds
// the total prefix bytes (pdfcraft push_merged_range).
void pushMergedRange(std::vector<LabelRange>& merged, size_t& prefixLeft, const LabelRange& r)
{
    bool continues = false;
    if (!merged.empty()) {
        const LabelRange& p = merged.back();
        if (p.style == r.style && p.prefix == r.prefix) {
            if (r.style == LabelStyle::None)
                continues = p.first == r.first;
            else if (r.start > p.start) {
                const uint64_t n = static_cast<uint64_t>(r.start - p.start);
                continues = n <= UINT32_MAX && static_cast<uint64_t>(p.first) + n == r.first;
            }
        }
    }
    if (continues)
        return;
    if (merged.size() + 1 >= kMaxLabelTreeWork)
        invalidLabel("the number tree has too many entries");
    if (r.prefix.size() > prefixLeft)
        invalidLabel("decoded prefixes exceed 4 MiB in total");
    prefixLeft -= r.prefix.size();
    merged.push_back(r);
}

} // namespace

// Whether every effective label of `ranges` (sorted by start) fits and no number overflows, over
// `pages` pages. A range is checked from its largest number, so the work follows the ranges (and
// at most a thousand numbers at each end of a Roman range), not the pages.
void checkLabelSpans(const std::vector<LabelRange>& ranges, int pages)
{
    if (pages <= 0)
        return;
    const int64_t lastPage = pages - 1;
    for (size_t i = 0; i < ranges.size(); ++i) {
        const LabelRange& r = ranges[i];
        // Prefix-only labels have no number to check; a range past the last page is never shown.
        if (r.start > lastPage || r.style == LabelStyle::None)
            continue;
        const int64_t next = i + 1 < ranges.size() ? ranges[i + 1].start : lastPage + 1;
        const int64_t end = std::min(std::max(next - 1, static_cast<int64_t>(0)), lastPage);
        const uint64_t lo = r.first;
        const uint64_t hi = lo + static_cast<uint64_t>(std::max<int64_t>(0, end - r.start));
        const uint64_t prefix = r.prefix.size();
        if (prefix > kMaxLabelBytes)
            invalidLabel("a prefix exceeds 1024 UTF-8 bytes");
        const uint64_t remaining = kMaxLabelBytes - prefix;
        // Numbers past u32::MAX are never formatted, so a label that is too long comes first.
        if (longestNumeral(r.style, lo, std::min(hi, static_cast<uint64_t>(UINT32_MAX))) > remaining)
            invalidLabel("a label exceeds 1024 UTF-8 bytes");
        if (hi > static_cast<uint64_t>(UINT32_MAX))
            invalidLabel("a page number overflows");
    }
}

// After pages `deleted` (0-based, sorted, as they were numbered before the delete) are gone,
// move the label ranges with the pages they label: a range starts as many pages earlier as were
// deleted before it, and keeps its first number, so numbering continues over the gap as in
// Acrobat. A range whose first page went starts on the next page left; one left with no pages
// gives way to the next. A tree that can't be read is left as it is: the delete still goes ahead.
void dropDeletedPages(fz_context* ctx, pdf_document* doc, const std::vector<int>& deleted)
{
    bool readable = false;
    const std::vector<LabelRange> old = sourceRanges(ctx, doc, readable);
    if (!readable)
        return;
    std::vector<LabelRange> ranges;
    for (const LabelRange& r : old) {
        const size_t before = static_cast<size_t>(std::upper_bound(deleted.begin(), deleted.end(), r.start) - deleted.begin());
        const int start = r.start - static_cast<int>(before);
        LabelRange moved = r;
        moved.start = start;
        // The later range is the one on the first page left; ranges stay sorted by start.
        if (!ranges.empty() && ranges.back().start == start)
            ranges.back() = moved;
        else
            ranges.push_back(moved);
    }
    auto same = [](const LabelRange& a, const LabelRange& b) {
        return a.start == b.start && a.style == b.style && a.prefix == b.prefix && a.first == b.first;
    };
    if (ranges.size() == old.size() && std::equal(ranges.begin(), ranges.end(), old.begin(), same))
        return;
    writePageLabelRanges(ctx, doc, ranges);
}

// Append the label ranges that `pages` (0-based indices in `src`) carry when placed at `dstStart`
// in an output document. Sets `hasLabels` when `src` has /PageLabels.
void collectPageLabels(fz_context* ctx, pdf_document* src, const std::vector<int>& pages, int dstStart, std::vector<LabelRange>& out, bool& hasLabels)
{
    if (pages.empty())
        return;
    bool readable = false;
    std::vector<LabelRange> srcRanges = sourceRanges(ctx, src, readable);
    if (!srcRanges.empty())
        hasLabels = true;
    for (LabelRange& r : srcRanges) {
        // An empty prefix-only range shows each page's physical number in the source.
        if (r.style == LabelStyle::None && r.prefix.empty()) {
            r.style = LabelStyle::Decimal;
            r.first = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(r.start) + 1, 1, 0xFFFFFFFFLL));
        }
    }
    if (srcRanges.empty() || srcRanges.front().start > 0)
        srcRanges.insert(srcRanges.begin(), defaultRange());
    size_t prefixTotal = 0;
    for (const LabelRange& r : out)
        prefixTotal += r.prefix.size();
    size_t prefixLeft = prefixTotal > kMaxPrefixTotalBytes ? 0 : kMaxPrefixTotalBytes - prefixTotal;
    size_t i = 0;
    while (i < pages.size()) {
        const int srcStart = pages[i];
        size_t len = 1;
        while (i + len < pages.size() && srcStart + static_cast<int>(len) == pages[i + len])
            ++len;
        const int runDst = dstStart + static_cast<int>(i);
        const int srcEnd = srcStart + static_cast<int>(len);
        const int runEnd = runDst + static_cast<int>(len);
        // The range srcStart falls in: the last one starting at or before it.
        size_t idx = 0;
        for (size_t k = 0; k < srcRanges.size() && srcRanges[k].start <= srcStart; ++k)
            idx = k;
        auto spanEnd = [&](bool hasFollowing, int following) -> int {
            if (hasFollowing && following > srcStart && following < srcEnd)
                return runDst + (following - srcStart);
            return runEnd;
        };
        {
            const LabelRange& firstRange = srcRanges[idx];
            LabelRange mapped;
            try {
                mapped.start = runDst;
                mapped.style = firstRange.style;
                mapped.prefix = firstRange.prefix;
                mapped.first = rangeNumber(firstRange, srcStart);
            } catch (const Error&) {
                mapped = sourcePhysicalRange(runDst, srcStart);
            }
            const bool hasNext = idx + 1 < srcRanges.size();
            if (!rangeWritable(mapped, spanEnd(hasNext, hasNext ? srcRanges[idx + 1].start : 0)))
                mapped = sourcePhysicalRange(runDst, srcStart);
            pushMergedRange(out, prefixLeft, mapped);
        }
        for (size_t n = idx + 1; n < srcRanges.size(); ++n) {
            const LabelRange& r = srcRanges[n];
            if (r.start >= srcEnd)
                break;
            const int delta = r.start - srcStart;
            if (delta < 0)
                continue;
            const int start = runDst + delta;
            LabelRange inner;
            inner.start = start;
            inner.style = r.style;
            inner.prefix = r.prefix;
            inner.first = r.first;
            const bool innerHasNext = n + 1 < srcRanges.size();
            if (!rangeWritable(inner, spanEnd(innerHasNext, innerHasNext ? srcRanges[n + 1].start : 0)))
                inner = sourcePhysicalRange(start, r.start);
            pushMergedRange(out, prefixLeft, inner);
        }
        i += len;
    }
}

// Write collected page label ranges to `dst` when at least one source carried /PageLabels.
void finishPageLabels(fz_context* ctx, pdf_document* dst, const std::vector<LabelRange>& ranges, bool hasLabels)
{
    if (hasLabels && !ranges.empty())
        writePageLabelRanges(ctx, dst, ranges);
}

} // namespace pdfbin::organize
