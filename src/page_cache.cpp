#include "page_cache.h"
#include <algorithm>

namespace pdfbin {

using Microsoft::WRL::ComPtr;

void PageCache::touch(const Key& key)
{
    for (auto it = m_order.begin(); it != m_order.end(); ++it) {
        if (*it == key) {
            m_order.splice(m_order.begin(), m_order, it);
            return;
        }
    }
    m_order.push_front(key);
}

void PageCache::invalidate(int page)
{
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (page < 0 || it->first.page == page) {
            m_bytes -= it->second.bytes;
            it = m_entries.erase(it);
        } else {
            ++it;
        }
    }
    m_order.remove_if([&](const Key& k) { return page < 0 || k.page == page; });
}

void PageCache::evict()
{
    while (m_bytes > m_maxBytes && m_order.size() > 1) {
        const Key victim = m_order.back();
        m_order.pop_back();
        if (auto it = m_entries.find(victim); it != m_entries.end()) {
            m_bytes -= it->second.bytes;
            m_entries.erase(it);
        }
    }
}

ID2D1Bitmap1* PageCache::insert(ID2D1DeviceContext* dc, const Key& key, const PageBitmap& bmp)
{
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bitmap;
    const HRESULT hr = dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(bmp.width), static_cast<UINT32>(bmp.height)),
                                        bmp.pixels.data(), static_cast<UINT32>(bmp.stride), &props, &bitmap);
    if (FAILED(hr))
        return nullptr;
    Entry entry;
    entry.bitmap = bitmap;
    entry.bytes = static_cast<size_t>(bmp.stride) * static_cast<size_t>(bmp.height);
    m_entries.emplace(key, entry);
    m_bytes += entry.bytes;
    m_order.push_front(key);
    evict();
    return bitmap.Get();
}

ID2D1Bitmap1* PageCache::get(ID2D1DeviceContext* dc, Document& doc, int page, double ppp)
{
    const Key key{ page, static_cast<int>(ppp * 1000.0 + 0.5), -1, -1 };
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        touch(key);
        return it->second.bitmap.Get();
    }
    const PageBitmap bmp = doc.renderPage(page, ppp);
    if (bmp.empty())
        return nullptr;
    return insert(dc, key, bmp);
}

ID2D1Bitmap1* PageCache::tile(ID2D1DeviceContext* dc, Document& doc, int page, double ppp, int tx, int ty, geom::PageRect& rect)
{
    if (tx < 0 || ty < 0 || ppp <= 0)
        return nullptr;
    const geom::PageRect bounds = doc.pageBounds(page);
    if (bounds.width() <= 0 || bounds.height() <= 0)
        return nullptr;
    const float ts = static_cast<float>(kTilePx / ppp);   // tile side in points at this raster
    rect = geom::PageRect{ bounds.x0 + tx * ts, bounds.y0 + ty * ts,
                           std::min(bounds.x0 + (tx + 1) * ts, bounds.x1),
                           std::min(bounds.y0 + (ty + 1) * ts, bounds.y1) };
    if (rect.width() <= 0 || rect.height() <= 0)
        return nullptr;
    const Key key{ page, static_cast<int>(ppp * 1000.0 + 0.5), tx, ty };
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        touch(key);
        return it->second.bitmap.Get();
    }
    const PageBitmap bmp = doc.renderRegion(page, rect, ppp);
    if (bmp.empty())
        return nullptr;
    return insert(dc, key, bmp);
}

} // namespace pdfbin
