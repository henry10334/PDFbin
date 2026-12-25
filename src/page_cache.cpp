#include "page_cache.h"
#include <algorithm>

namespace pdfbin {

using Microsoft::WRL::ComPtr;

void PageCache::touch(const Key& key)
{
    for (auto it = m_order.begin(); it != m_order.end(); ++it) {
        if (!(it->page != key.page || it->pppMilli != key.pppMilli)) {
            m_order.splice(m_order.begin(), m_order, it);
            return;
        }
    }
    m_order.push_front(key);
}

void PageCache::invalidate(int page)
{
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (page < 0 || it->first.page == page)
            it = m_entries.erase(it);
        else
            ++it;
    }
    m_order.remove_if([&](const Key& k) { return page < 0 || k.page == page; });
}

ID2D1Bitmap1* PageCache::get(ID2D1DeviceContext* dc, Document& doc, int page, double ppp)
{
    const Key key{ page, static_cast<int>(ppp * 1000.0 + 0.5) };
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        touch(key);
        return it->second.bitmap.Get();
    }
    const PageBitmap bmp = doc.renderPage(page, ppp);
    if (bmp.empty())
        return nullptr;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bitmap;
    const HRESULT hr = dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(bmp.width), static_cast<UINT32>(bmp.height)),
                                        bmp.pixels.data(), static_cast<UINT32>(bmp.stride), &props, &bitmap);
    if (FAILED(hr))
        return nullptr;
    const geom::PageRect bounds = doc.pageBounds(page);
    Entry entry;
    entry.bitmap = bitmap;
    entry.widthPts = bounds.width();
    entry.heightPts = bounds.height();
    m_entries.emplace(key, entry);
    m_order.push_front(key);
    while (m_entries.size() > m_max && !m_order.empty()) {
        const Key victim = m_order.back();
        m_order.pop_back();
        m_entries.erase(victim);
    }
    return bitmap.Get();
}

} // namespace pdfbin
