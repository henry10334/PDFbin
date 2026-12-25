// Graphics: the window's Direct3D 11 / DXGI swap chain and Direct2D device context, the
// DirectWrite text formats and brushes the interface draws with, and the icon cache.
#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwrite.h>
#include <map>
#include <tuple>
#include <wrl/client.h>
#include "ui/icon.h"
#include "ui/theme.h"

namespace pdfbin::ui {

class Graphics {
public:
    Graphics() = default;
    ~Graphics();
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;

    void createDevice(HWND hwnd);           // once
    void resize(UINT width, UINT height);   // also creates the swap chain the first time
    float dpi() const noexcept { return m_dpi; }
    void setDpi(float dpi) noexcept;

    ID2D1DeviceContext* dc() const noexcept { return m_dc.Get(); }
    ID2D1Factory1* d2d() const noexcept { return m_d2d.Get(); }
    IDWriteFactory* dwrite() const noexcept { return m_dwrite.Get(); }
    IconCache& icons() noexcept { return m_icons; }

    IDWriteTextFormat* textFormat(float size, bool semibold, DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT para);
    ID2D1SolidColorBrush* brush(const Colour& color);   // Colour -> D2D1_COLOR_F at the boundary
    ID2D1StrokeStyle* roundStroke() noexcept { return m_roundStroke.Get(); }
    float measureText(const wchar_t* text, IDWriteTextFormat* format);
    // Vertical lift (DIPs) that centres the glyphs of a paragraph-centred line of `size` pt
    // optically: every format uses a uniform line box with the baseline at its bottom edge (see
    // textFormat), so centring the box leaves the glyphs low next to icons centred geometrically.
    float textCentreLift(float size) const noexcept;
    // Decodes a PNG stored as an RCDATA resource into a Direct2D bitmap.
    ID2D1Bitmap1* pngResource(int resourceId);

    void begin();                           // BeginDraw
    HRESULT end();                          // EndDraw (D2DERR_RECREATE_TARGET = device lost)
    void discardTarget();
    void present();

private:
    void createTarget();

    HWND m_hwnd = nullptr;
    UINT m_width = 0, m_height = 0;
    float m_dpi = 96.0f;

    Microsoft::WRL::ComPtr<ID3D11Device>         m_d3d;
    Microsoft::WRL::ComPtr<IDXGIFactory2>        m_dxgiFactory;
    Microsoft::WRL::ComPtr<IDXGISwapChain1>      m_swapChain;
    Microsoft::WRL::ComPtr<ID2D1Factory1>        m_d2d;
    Microsoft::WRL::ComPtr<ID2D1Device>          m_d2dDevice;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext>   m_dc;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>         m_target;
    Microsoft::WRL::ComPtr<IDWriteFactory>       m_dwrite;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle>     m_roundStroke;
    IconCache                                     m_icons;
    std::map<std::tuple<int, bool, int, int>, Microsoft::WRL::ComPtr<IDWriteTextFormat>> m_formats;
    std::map<uint32_t, Microsoft::WRL::ComPtr<ID2D1SolidColorBrush>> m_brushes;
};

} // namespace pdfbin::ui
