// PageCache: rendered pages as Direct2D bitmaps, keyed by (page, pixels-per-point), with a
// bounded count so long documents never hold every page. The shell asks for the pages visible
// in the page area each frame.
#pragma once
#include <d2d1_1.h>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <wrl/client.h>
#include "engine/document.h"

namespace pdfbin {

class PageCache {
public:
    explicit PageCache(size_t maxPages = 24) : m_max(maxPages) {}

    // Returns the bitmap for `page` at `ppp` (pixels per point), rendering it when missing.
    // Returns null when the render fails (the caller draws a placeholder).
    ID2D1Bitmap1* get(ID2D1DeviceContext* dc, Document& doc, int page, double ppp);
    void invalidate(int page);          // page changed (rotation, redaction)
    void clear() noexcept { m_entries.clear(); m_order.clear(); }
    size_t maxPages() const noexcept { return m_max; }
    void setMaxPages(size_t n) noexcept { m_max = n; }

private:
    struct Key {
        int page;
        int pppMilli;                   // ppp * 1000, so equality is stable
        bool operator<(const Key& o) const noexcept { return page != o.page ? page < o.page : pppMilli < o.pppMilli; }
    };
    struct Entry {
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        float widthPts = 0, heightPts = 0;   // page size in points as displayed
    };
    void touch(const Key& key);

    size_t m_max;
    std::map<Key, Entry> m_entries;
    std::list<Key> m_order;            // front = most recently used
};

} // namespace pdfbin
