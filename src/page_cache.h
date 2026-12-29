// PageCache: rendered pages as Direct2D bitmaps, keyed by (page, pixels-per-point), with a
// byte budget so long documents never hold every page. The shell asks for the pages visible
// in the page area each frame.
//
// Large rasters are drawn in tiles (build 45, pdfcraft's model): the page raster is cut into
// kTilePx device-pixel squares and only the tiles in view are rendered/cached, so deep zoom
// never allocates a whole-page pixmap. Rasters at or under the shell's size threshold go
// through get() as before; tile() serves the tiled path. Both share the one LRU.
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
    // Tile grid side in device pixels at the raster's pixels-per-point.
    static constexpr double kTilePx = 512.0;

    explicit PageCache(size_t maxBytes = size_t{512} << 20) : m_maxBytes(maxBytes) {}

    // Returns the bitmap for `page` at `ppp` (pixels per point), rendering it when missing.
    // Returns null when the render fails (the caller draws a placeholder).
    ID2D1Bitmap1* get(ID2D1DeviceContext* dc, Document& doc, int page, double ppp);
    // Returns the bitmap of tile (tx, ty) of `page`'s raster at `ppp` (tiles are kTilePx
    // device pixels square from the page bounds' top-left), and the tile's rect in page
    // points (clipped to the page bounds) in `rect`. Null outside the page or on failure.
    ID2D1Bitmap1* tile(ID2D1DeviceContext* dc, Document& doc, int page, double ppp, int tx, int ty, geom::PageRect& rect);
    void invalidate(int page);          // page changed (rotation, redaction)
    void clear() noexcept { m_entries.clear(); m_order.clear(); m_bytes = 0; }
    size_t byteBudget() const noexcept { return m_maxBytes; }

private:
    struct Key {
        int page = 0;
        int pppMilli = 0;                   // ppp * 1000, so equality is stable
        int tx = -1, ty = -1;               // -1: the whole page (get())
        bool operator<(const Key& o) const noexcept {
            if (page != o.page) return page < o.page;
            if (pppMilli != o.pppMilli) return pppMilli < o.pppMilli;
            if (tx != o.tx) return tx < o.tx;
            return ty < o.ty;
        }
        bool operator==(const Key& o) const noexcept {
            return page == o.page && pppMilli == o.pppMilli && tx == o.tx && ty == o.ty;
        }
    };
    struct Entry {
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        size_t bytes = 0;
    };
    void touch(const Key& key);
    ID2D1Bitmap1* insert(ID2D1DeviceContext* dc, const Key& key, const PageBitmap& bmp);
    void evict();

    size_t m_maxBytes;
    size_t m_bytes = 0;
    std::map<Key, Entry> m_entries;
    std::list<Key> m_order;            // front = most recently used
};

} // namespace pdfbin
