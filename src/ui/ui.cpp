#include "ui/ui.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pdfbin::ui {

uint64_t Ui::hash(const char* s) noexcept
{
    uint64_t h = 1469598103934665603ull;
    while (*s) {
        h ^= static_cast<uint8_t>(*s++);
        h *= 1099511628211ull;
    }
    return h;
}

// ---- drawing -----------------------------------------------------------------------

void Ui::fill(const D2D_RECT_F& r, const Colour& color, float radius)
{
    ID2D1SolidColorBrush* brush = m_graphics.brush(color);
    if (!brush)
        return;
    if (radius > 0.0f) {
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
        m_graphics.dc()->FillRoundedRectangle(&rr, brush);
    } else {
        m_graphics.dc()->FillRectangle(&r, brush);
    }
}

void Ui::stroke(const D2D_RECT_F& r, const Colour& color, float strokeWidth, float radius)
{
    ID2D1SolidColorBrush* brush = m_graphics.brush(color);
    if (!brush)
        return;
    if (radius > 0.0f) {
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
        m_graphics.dc()->DrawRoundedRectangle(&rr, brush, strokeWidth);
    } else {
        m_graphics.dc()->DrawRectangle(&r, brush, strokeWidth);
    }
}

void Ui::text(const wchar_t* s, const D2D_RECT_F& r, float size, const Colour& color, bool semibold,
              DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT para, bool wrap)
{
    if (!s || !s[0])
        return;
    ID2D1SolidColorBrush* brush = m_graphics.brush(color);
    if (!brush)
        return;
    IDWriteTextFormat* format = m_graphics.textFormat(size, semibold, align, para);
    if (wrap)
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    D2D_RECT_F layout = r;
    if (para == DWRITE_PARAGRAPH_ALIGNMENT_CENTER) {
        // Optical centring: the line box reaches further above the baseline than below it, so a
        // centred line box leaves the glyphs low next to icons that are centred geometrically.
        // Lift the layout box by the amount derived from the format's line metrics.
        const float lift = m_graphics.textCentreLift(size);
        layout.top -= lift;
        layout.bottom -= lift;
    }
    m_graphics.dc()->DrawTextW(s, static_cast<UINT32>(wcslen(s)), format, &layout, brush,
                               D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
    if (wrap)
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

void Ui::icon(const char* name, const D2D_RECT_F& r, const Colour& color, float size)
{
    ID2D1PathGeometry* geometry = m_graphics.icons().geometry(name);
    ID2D1SolidColorBrush* brush = m_graphics.brush(color);
    if (!geometry || !brush)
        return;
    ID2D1DeviceContext* dc = m_graphics.dc();
    D2D1_MATRIX_3X2_F previous = D2D1::IdentityMatrix();
    dc->GetTransform(&previous);
    const float scale = size / 24.0f;
    const float ox = r.left + (width(r) - size) * 0.5f;
    const float oy = r.top + (height(r) - size) * 0.5f;
    dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(ox, oy));
    dc->DrawGeometry(geometry, brush, 2.0f, m_graphics.roundStroke());
    dc->SetTransform(previous);
}

void Ui::shadow(const D2D_RECT_F& r, float radius)
{
    // One hairline ring 1 px outside the element: enough to lift a card, a popup or the page off
    // the canvas, without a blurred multi-layer glow.
    const D2D_RECT_F s = D2D1::RectF(r.left - 1.0f, r.top - 1.0f, r.right + 1.0f, r.bottom + 1.0f);
    stroke(s, m_theme.shadow, 1.0f, radius + 1.0f);
}

void Ui::pushClip(const D2D_RECT_F& r)
{
    m_graphics.dc()->PushAxisAlignedClip(&r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    ++m_clipDepth;
}

void Ui::popClip()
{
    if (m_clipDepth > 0) {
        m_graphics.dc()->PopAxisAlignedClip();
        --m_clipDepth;
    }
}

// ---- input ---------------------------------------------------------------------------

bool Ui::inside(const D2D_RECT_F& r) const noexcept
{
    return m_input.x >= r.left && m_input.x < r.right && m_input.y >= r.top && m_input.y < r.bottom;
}

bool Ui::interactive(const D2D_RECT_F& r) const noexcept
{
    if (!inside(r))
        return false;
    if (!m_gated)
        return true;
    for (const D2D_RECT_F& g : m_gate) {
        if (g.right <= g.left || g.bottom <= g.top)
            continue;                                     // empty slot
        if (r.left >= g.left - 0.5f && r.right <= g.right + 0.5f && r.top >= g.top - 0.5f && r.bottom <= g.bottom + 0.5f)
            return true;
    }
    return false;
}

bool Ui::clicked(const char* id, const D2D_RECT_F& r)
{
    const uint64_t h = hash(id);
    if (m_input.pressed && interactive(r)) {
        m_active = h;            // the first widget under the pointer takes the press
        m_input.pressed = false;
    }
    if (m_input.released && m_active == h) {
        m_active = 0;
        m_input.released = false;
        return inside(r);
    }
    return false;
}

bool Ui::pressedOn(const char* id, const D2D_RECT_F& r)
{
    (void)id;
    if (m_input.pressed && interactive(r)) {
        m_input.pressed = false;          // the page area takes the press: no later widget sees it
        return true;
    }
    return false;
}

bool Ui::held(const char* id, const D2D_RECT_F& r) const noexcept
{
    return m_active == hash(id) && m_input.down && interactive(r);
}

float Ui::wheelNotchesOver(const D2D_RECT_F& r) noexcept
{
    if (m_input.wheel != 0.0f && interactive(r) && m_active == 0) {
        const float w = m_input.wheel;
        m_input.wheel = 0.0f;
        return w;
    }
    return 0.0f;
}

float Ui::wheelOver(const D2D_RECT_F& r) noexcept
{
    return wheelNotchesOver(r) * 48.0f;
}

// ---- widgets ---------------------------------------------------------------------------

bool Ui::iconButton(const char* id, const char* iconName, const D2D_RECT_F& r, const Colour& color,
                    bool selected, float iconSize, float radius)
{
    const uint64_t h = hash(id);
    const bool isHeld = m_active == h && m_input.down;
    const bool isHover = interactive(r) && (m_active == 0 || isHeld);
    if (selected)
        fill(r, m_theme.selectedBg, radius);
    else if (isHeld)
        fill(r, m_theme.pressed, radius);
    else if (isHover)
        fill(r, m_theme.hover, radius);
    icon(iconName, r, selected ? m_theme.text : color, iconSize);
    return clicked(id, r);
}

bool Ui::textButton(const char* id, const wchar_t* label, const D2D_RECT_F& r, float size, bool outlined)
{
    const uint64_t h = hash(id);
    const bool isHeld = m_active == h && m_input.down;
    const bool isHover = interactive(r) && (m_active == 0 || isHeld);
    if (outlined) {
        if (isHeld)
            fill(r, m_theme.pressed, 6.0f);
        else if (isHover)
            fill(r, m_theme.hover, 6.0f);
        stroke(r, m_theme.border, 1.0f, 6.0f);
    } else if (isHeld) {
        fill(r, m_theme.pressed, 6.0f);
    } else if (isHover) {
        fill(r, m_theme.hover, 6.0f);
    }
    text(label, r, size, m_theme.text, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    return clicked(id, r);
}

bool Ui::listRow(const char* id, const D2D_RECT_F& r, bool selected)
{
    const uint64_t h = hash(id);
    const bool isHeld = m_active == h && m_input.down;
    if (selected)
        fill(r, m_theme.selectedBg, 6.0f);
    else if (isHeld)
        fill(r, m_theme.pressed, 6.0f);
    else if (interactive(r) && (m_active == 0 || isHeld))
        fill(r, m_theme.hover, 6.0f);
    return clicked(id, r);
}

namespace {

// The text on the clipboard (CF_UNICODETEXT); empty when there is none or it cannot be read.
std::wstring clipboardText(HWND window)
{
    std::wstring out;
    if (!window || !OpenClipboard(window))
        return out;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        if (const HGLOBAL memory = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(memory))) {
                out.assign(text);
                GlobalUnlock(memory);
            }
        }
    }
    CloseClipboard();
    return out;
}

void copyToClipboard(HWND window, const std::wstring& text)
{
    if (!window || text.empty())
        return;
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory)
        return;
    if (void* p = GlobalLock(memory)) {
        std::memcpy(p, text.c_str(), bytes);
        GlobalUnlock(memory);
    }
    if (OpenClipboard(window)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, memory);     // the clipboard owns the memory now
        CloseClipboard();
    } else {
        GlobalFree(memory);
    }
}

} // namespace

bool Ui::textField(const char* id, const D2D_RECT_F& r, std::wstring& value, const wchar_t* placeholder, float leading)
{
    const uint64_t h = hash(id);
    FieldState& st = m_fields[h];
    text::FieldEdit& edit = st.edit;
    edit.clampTo(value);                       // the owner may rewrite the value between frames
    IDWriteTextFormat* format = m_graphics.textFormat(12.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    const float textLeft = r.left + 10.0f + leading;
    // The width of the first `n` characters, and the x of that character boundary on screen (the
    // text is laid out from `textLeft`, scrolled left by `st.scroll`).
    const auto widthOf = [&](size_t n) -> float {
        if (n == 0)
            return 0.0f;
        if (n >= value.size())
            return m_graphics.measureText(value.c_str(), format);
        const std::wstring prefix = value.substr(0, n);
        return m_graphics.measureText(prefix.c_str(), format);
    };
    const auto edgeX = [&](size_t n) -> float { return textLeft - st.scroll + widthOf(n); };
    // The character boundary nearest to window x (the edges' x grows with n: a binary search).
    const auto caretAt = [&](float x) -> size_t {
        size_t lo = 0, hi = value.size();
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (edgeX(mid) < x)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo > 0 && std::fabs(edgeX(lo - 1) - x) <= std::fabs(edgeX(lo) - x))
            --lo;
        return lo;
    };

    if (m_input.pressed) {
        if (interactive(r)) {
            m_active = h;
            m_input.pressed = false;
            if (m_focused != h) {
                m_focused = h;
                m_focusSelectAll = false;
            }
            edit.moveTo(caretAt(m_input.x), false);      // a click places the caret
            edit.typing = false;
        } else if (m_focused == h) {
            m_focused = 0;                              // clicking elsewhere leaves the field
            edit.typing = false;
        }
    }
    if (m_input.released && m_active == h) {
        m_active = 0;
        m_input.released = false;
    }
    const bool focused = m_focused == h;
    if (focused)
        m_focusSeen = true;
    if (focused && m_active == h && m_input.down)
        edit.moveTo(caretAt(m_input.x), true);          // a drag selects, from the caret pressed

    bool enter = false;
    if (focused) {
        if (m_focusSelectAll) {                         // its surface opened on the field: everything selected
            edit.selectAll(value);
            m_focusSelectAll = false;
        }
        // The editing model (text::FieldEdit, craft-libs `apply`): the key, then the typing.
        std::wstring typed;
        for (wchar_t c : m_input.typed)
            if (c >= 0x20)
                typed.push_back(c);
        std::wstring copied;
        if (m_input.fieldKey != text::FieldKey::None)
            edit.apply(std::wstring(), m_input.fieldKey, m_input.word, m_input.extend, value, &copied, clipboardText(m_window));
        if (!typed.empty())
            edit.apply(typed, text::FieldKey::None, false, false, value, nullptr, std::wstring());
        if (!copied.empty())
            copyToClipboard(m_window, copied);
        enter = m_input.enter;
        if (m_input.escape)
            m_focused = 0;
    }

    fill(r, m_theme.fieldBg, 8.0f);
    stroke(r, focused ? m_theme.textSecondary : m_theme.border, 1.0f, 8.0f);
    const D2D_RECT_F textRect = D2D1::RectF(textLeft, r.top, r.right - 10.0f, r.bottom);
    const float visible = width(textRect);
    const float textWidth = widthOf(value.size());
    const float caretW = widthOf(edit.caret);           // the caret's distance from the text's start
    // The text scrolls inside the field to keep the caret in view.
    if (caretW - st.scroll > visible - 2.0f)
        st.scroll = caretW - visible + 2.0f;
    if (caretW - st.scroll < 0.0f)
        st.scroll = caretW;
    st.scroll = std::clamp(st.scroll, 0.0f, std::max(0.0f, textWidth - visible + 2.0f));
    if (value.empty() && !focused) {
        text(placeholder, textRect, 12.0f, m_theme.textTertiary);
    } else {
        const auto [lo, hi] = edit.range();
        if (focused && hi > lo)                          // the selection, behind the text
            fill(Ui::rect(edgeX(lo), r.top + 5.0f, std::max(1.0f, widthOf(hi) - widthOf(lo)), height(r) - 10.0f), m_theme.selection);
        {
            ClipGuard clip(*this, textRect);             // the text may be wider than the field: scrolled, clipped
            text(value.c_str(), Ui::rect(textLeft - st.scroll, r.top, textWidth + 4.0f, height(r)), 12.0f, m_theme.text);
        }
        const bool blink = (GetTickCount64() / 500) % 2 == 0;
        if (focused && blink) {                          // the caret
            const float cx = edgeX(edit.caret);
            if (cx >= textRect.left - 0.5f && cx < textRect.right - 1.0f)
                fill(D2D1::RectF(cx, r.top + 7.0f, cx + 1.0f, r.bottom - 7.0f), m_theme.text);
        }
    }
    return enter;
}

float Ui::beginScroll(const D2D_RECT_F& r, float contentHeight, float& scroll)
{
    if (contentHeight > height(r))
        scroll -= wheelOver(r);
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, contentHeight - height(r)));
    pushClip(r);
    return scroll;
}

void Ui::endScroll(const D2D_RECT_F& r, float contentHeight, float scroll)
{
    const float visible = height(r);
    if (contentHeight > visible) {
        const float track = visible - 8.0f;
        const float thumb = std::max(24.0f, track * visible / contentHeight);
        const float y = r.top + 4.0f + (track - thumb) * (scroll / (contentHeight - visible));
        Colour c = m_theme.textTertiary;
        c.a = 0.45f;
        fill(D2D1::RectF(r.right - 8.0f, y, r.right - 4.0f, y + thumb), c, 2.0f);
    }
    popClip();
}

} // namespace pdfbin::ui
