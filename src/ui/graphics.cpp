#include "ui/graphics.h"
#include "util.h"
#include <wincodec.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>

namespace pdfbin::ui {

namespace {
constexpr FLOAT kPi = 3.14159265358979323846f;   // miter limit of a round join; MSVC has no M_PI without _USE_MATH_DEFINES
} // namespace

using Microsoft::WRL::ComPtr;

Graphics::~Graphics()
{
    m_target.Reset();
    m_swapChain.Reset();
    m_brushes.clear();
    m_formats.clear();
    m_roundStroke.Reset();
    m_dc.Reset();
    m_d2dDevice.Reset();
    m_d2d.Reset();
    m_dxgiFactory.Reset();
    m_d3d.Reset();
    m_dwrite.Reset();
}

void Graphics::createDevice(HWND hwnd)
{
    if (m_d3d)
        return;
    m_hwnd = hwnd;

    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                         D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &m_d3d, &level, nullptr);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                               static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &m_d3d, &level, nullptr);
    }
    util::check(hr, "D3D11CreateDevice");

    ComPtr<IDXGIDevice> dxgiDevice;
    util::check(m_d3d.As(&dxgiDevice), "QueryInterface(IDXGIDevice)");
    ComPtr<IDXGIAdapter> adapter;
    util::check(dxgiDevice->GetAdapter(&adapter), "IDXGIDevice::GetAdapter");
    util::check(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(m_dxgiFactory.GetAddressOf())),
          "IDXGIAdapter::GetParent(IDXGIFactory2)");

    const D2D1_FACTORY_OPTIONS options{};
    util::check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                            reinterpret_cast<void**>(m_d2d.GetAddressOf())),
          "D2D1CreateFactory");
    util::check(m_d2d->CreateDevice(dxgiDevice.Get(), &m_d2dDevice), "ID2D1Factory1::CreateDevice");
    util::check(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_dc), "CreateDeviceContext");
    util::check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf())),
          "DWriteCreateFactory");

    const D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND,
        kPi, D2D1_DASH_STYLE_SOLID, 0.0f);
    util::check(m_d2d->CreateStrokeStyle(&props, nullptr, 0, &m_roundStroke), "CreateStrokeStyle");

    m_dpi = util::dpiForWindow(hwnd);
    m_dc->SetDpi(m_dpi, m_dpi);
    m_icons.init(m_d2d.Get());
}

void Graphics::setDpi(float dpi) noexcept
{
    m_dpi = dpi > 0 ? dpi : 96.0f;
    if (m_dc)
        m_dc->SetDpi(m_dpi, m_dpi);
}

void Graphics::resize(UINT width, UINT height)
{
    if (!m_d3d || width == 0 || height == 0)
        return;
    if (!m_swapChain) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_NONE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        util::check(m_dxgiFactory->CreateSwapChainForHwnd(m_d3d.Get(), m_hwnd, &desc, nullptr, nullptr, &m_swapChain),
              "CreateSwapChainForHwnd");
        m_width = width;
        m_height = height;
    } else if (width != m_width || height != m_height) {
        discardTarget();
        const HRESULT hr = m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) {
            m_swapChain.Reset();
            return resize(width, height);
        }
        m_width = width;
        m_height = height;
    }
    createTarget();
}

void Graphics::createTarget()
{
    if (m_target || !m_swapChain)
        return;
    ComPtr<IDXGISurface> surface;
    util::check(m_swapChain->GetBuffer(0, __uuidof(IDXGISurface), reinterpret_cast<void**>(surface.GetAddressOf())),
          "IDXGISwapChain1::GetBuffer");
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    util::check(m_dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &m_target), "CreateBitmapFromDxgiSurface");
    m_dc->SetTarget(m_target.Get());
}

void Graphics::discardTarget()
{
    if (m_dc)
        m_dc->SetTarget(nullptr);
    m_target.Reset();
}

namespace {

// Every text format gets a uniform line box kLineBoxEm em tall with the baseline at its bottom
// edge. DirectWrite centres such a box for DWRITE_PARAGRAPH_ALIGNMENT_CENTER; the visual centre
// of mixed-case text sits about kGlyphCentreEm above the baseline, which is below the box centre
// by (kLineBoxEm - kGlyphCentreEm - kLineBoxEm / 2) em. That is the lift textCentreLift() returns.
constexpr float kLineBoxEm = 1.3f;
constexpr float kGlyphCentreEm = 0.30f;

} // namespace

float Graphics::textCentreLift(float size) const noexcept
{
    return (kLineBoxEm - kGlyphCentreEm - kLineBoxEm * 0.5f) * size;   // 0.35 em
}

IDWriteTextFormat* Graphics::textFormat(float size, bool semibold, DWRITE_TEXT_ALIGNMENT align,
                                        DWRITE_PARAGRAPH_ALIGNMENT para)
{
    const auto key = std::make_tuple(static_cast<int>(size * 2), semibold, static_cast<int>(align), static_cast<int>(para));
    auto it = m_formats.find(key);
    if (it != m_formats.end())
        return it->second.Get();
    ComPtr<IDWriteTextFormat> format;
    const wchar_t* family = L"Segoe UI Variable Text";
    HRESULT hr = m_dwrite->CreateTextFormat(family, nullptr,
                                            semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
    if (FAILED(hr) || !format) {
        family = L"Segoe UI";
        hr = m_dwrite->CreateTextFormat(family, nullptr,
                                        semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
        util::check(hr, "CreateTextFormat");
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetTextAlignment(align);
    format->SetParagraphAlignment(para);
    DWRITE_TRIMMING trimming{};
    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    trimming.delimiter = 0;
    trimming.delimiterCount = 0;
    ComPtr<IDWriteInlineObject> ellipsis;
    m_dwrite->CreateEllipsisTrimmingSign(format.Get(), &ellipsis);
    format->SetTrimming(&trimming, ellipsis.Get());
    format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * kLineBoxEm, size * kLineBoxEm);
    m_formats.emplace(key, format);
    return format.Get();
}

ID2D1SolidColorBrush* Graphics::brush(const Colour& color)
{
    // Key on the quantised colour: brushes are cheap but not free, and the palette is small.
    auto q = [](float v) { return static_cast<uint32_t>(v * 255.0f + 0.5f) & 0xFF; };
    const uint32_t key = (q(color.r) << 24) | (q(color.g) << 16) | (q(color.b) << 8) | q(color.a);
    auto it = m_brushes.find(key);
    if (it != m_brushes.end())
        return it->second.Get();
    ComPtr<ID2D1SolidColorBrush> brush;
    const D2D1_COLOR_F d2d = D2D1::ColorF(color.r, color.g, color.b, color.a);
    if (FAILED(m_dc->CreateSolidColorBrush(&d2d, nullptr, &brush)))
        return nullptr;
    m_brushes.emplace(key, brush);
    return brush.Get();
}

float Graphics::measureText(const wchar_t* text, IDWriteTextFormat* format)
{
    if (!text || !text[0] || !format)
        return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    const UINT32 len = static_cast<UINT32>(wcslen(text));
    if (FAILED(m_dwrite->CreateTextLayout(text, len, format, 1e6f, 1e6f, &layout)))
        return 0.0f;
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    return metrics.widthIncludingTrailingWhitespace;
}

ID2D1Bitmap1* Graphics::pngResource(int resourceId)
{
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!res)
        return nullptr;
    HGLOBAL loaded = LoadResource(module, res);
    const DWORD size = SizeofResource(module, res);
    void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || size == 0)
        return nullptr;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        return nullptr;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(bytes), size));
    if (!stream)
        return nullptr;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)))
        return nullptr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)))
        return nullptr;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)))
        return nullptr;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
        return nullptr;
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(m_dc->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap)))
        return nullptr;
    return bitmap.Detach();
}

void Graphics::begin()
{
    m_dc->BeginDraw();
    m_dc->SetTransform(D2D1::IdentityMatrix());
}

HRESULT Graphics::end()
{
    return m_dc->EndDraw();
}

void Graphics::present()
{
    if (m_swapChain)
        m_swapChain->Present(1, 0);
}

} // namespace pdfbin::ui
