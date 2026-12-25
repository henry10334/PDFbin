// Ui: a small immediate-mode interface layer over Direct2D. Widgets are drawn every frame and
// answer their own input from the frame's Input (mouse position, press/release edges, wheel,
// typed characters). This is the same model the PdfCraft interface is built on (egui).
#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include "core/text/field_edit.h"
#include "ui/graphics.h"
#include "ui/theme.h"

namespace pdfbin::ui {

struct Input {
    float x = -1.0e9f, y = -1.0e9f;   // pointer, DIPs, window-relative
    bool down = false;                 // left button held
    bool pressed = false;              // went down since the last frame
    bool released = false;             // went up since the last frame
    float wheel = 0.0f;                // DIPs scrolled since the last frame (positive = wheel
                                       // rolled forward, away from the user = scroll up)
    float dx = 0.0f, dy = 0.0f;        // pointer motion since the last frame
    std::wstring typed;                // characters since the last frame
    bool enter = false;
    bool escape = false;
    text::FieldKey fieldKey = text::FieldKey::None;   // the editing key a focused text field takes this frame
    bool word = false;                    // Ctrl was held with it: by a word
    bool extend = false;                  // Shift was held with it: the move extends the selection
    void endFrame() noexcept
    {
        pressed = released = false;
        wheel = dx = dy = 0.0f;
        typed.clear();
        enter = escape = false;
        fieldKey = text::FieldKey::None;
        word = extend = false;
    }
};

class Ui {
public:
    Ui(Graphics& graphics, const Theme& theme, Input& input) noexcept
        : m_graphics(graphics), m_theme(theme), m_input(input) {}

    Graphics& graphics() noexcept { return m_graphics; }
    const Theme& theme() const noexcept { return m_theme; }
    Input& input() noexcept { return m_input; }

    // ---- drawing (DIPs) -------------------------------------------------------
    static D2D_RECT_F rect(float x, float y, float w, float h) noexcept
    {
        return D2D1::RectF(x, y, x + w, y + h);
    }
    static float width(const D2D_RECT_F& r) noexcept { return r.right - r.left; }
    static float height(const D2D_RECT_F& r) noexcept { return r.bottom - r.top; }

    void fill(const D2D_RECT_F& r, const Colour& color, float radius = 0.0f);
    void stroke(const D2D_RECT_F& r, const Colour& color, float strokeWidth = 1.0f, float radius = 0.0f);
    void text(const wchar_t* s, const D2D_RECT_F& r, float size, const Colour& color, bool semibold = false,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT para = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
              bool wrap = false);
    void icon(const char* name, const D2D_RECT_F& r, const Colour& color, float size);
    void shadow(const D2D_RECT_F& r, float radius);        // soft shadow under a card / the page
    void pushClip(const D2D_RECT_F& r);
    void popClip();
    // RAII clip: pushes on construction, pops on destruction (also on early returns).
    class ClipGuard {
    public:
        ClipGuard(Ui& ui, const D2D_RECT_F& r) noexcept : m_ui(ui) { m_ui.pushClip(r); }
        ~ClipGuard() { m_ui.popClip(); }
        ClipGuard(const ClipGuard&) = delete;
        ClipGuard& operator=(const ClipGuard&) = delete;
    private:
        Ui& m_ui;
    };

    // ---- input ------------------------------------------------------------------
    bool inside(const D2D_RECT_F& r) const noexcept;
    bool isDragging() const noexcept { return m_active != 0; }

    // Input gate: while a dialog or a popup is open, only widgets lying inside these rectangles
    // take input; everything else is still drawn but inert (its clicks would otherwise be taken
    // by whatever lies under the overlay, because widgets are drawn back to front). An empty
    // rectangle gates nothing. Call once per frame before drawing.
    void setGate(const D2D_RECT_F& a, const D2D_RECT_F& b = {}, const D2D_RECT_F& c = {}) noexcept
    {
        m_gate[0] = a; m_gate[1] = b; m_gate[2] = c; m_gated = true;
    }
    void clearGate() noexcept { m_gated = false; }
    // The pointer is over r and the gate (if any) lets r take input.
    bool interactive(const D2D_RECT_F& r) const noexcept;
    // True on the frame the button is released over `r` after going down inside it.
    bool clicked(const char* id, const D2D_RECT_F& r);
    // True on the frame the button goes down inside `r` (and nothing drawn earlier took the press):
    // for drags that a caller tracks itself. Takes the press like `clicked`, but leaves the active
    // widget alone (no pressed look, `hover` stays live).
    bool pressedOn(const char* id, const D2D_RECT_F& r);
    // True while the button is held after going down inside `r` (for drags and pressed looks).
    bool held(const char* id, const D2D_RECT_F& r) const noexcept;
    bool hover(const D2D_RECT_F& r) const noexcept { return interactive(r) && m_active == 0; }
    float wheelOver(const D2D_RECT_F& r) noexcept;         // consumes the wheel when hovered: DIPs, 48 a notch (lists)
    float wheelNotchesOver(const D2D_RECT_F& r) noexcept;  // consumes the wheel when hovered: notches, down positive

    // ---- widgets ----------------------------------------------------------------
    bool iconButton(const char* id, const char* iconName, const D2D_RECT_F& r, const Colour& color,
                    bool selected = false, float iconSize = 18.0f, float radius = 6.0f);
    bool textButton(const char* id, const wchar_t* label, const D2D_RECT_F& r, float size = 12.0f, bool outlined = false);
    bool listRow(const char* id, const D2D_RECT_F& r, bool selected = false);   // background only
    // A single-line edit field (craft-libs `TextField` over its text part): the caret and the
    // selection, the editing keys of `Input::fieldKey` (Select All, Copy, Cut, Paste, Undo, Redo,
    // Delete, Backspace and the moves, by a word with Ctrl, extending with Shift), the typed text
    // replacing the selection, a click placing the caret and a drag selecting. `leading` reserves
    // room before the text (an icon). Returns true on Enter. Escape blurs. A field focused by
    // `focus` - its surface opened on it - selects everything, so typing replaces it (pdfcraft
    // `FocusOrigin::Open`); a click places the caret. A field that was not drawn this frame loses
    // the focus (its surface closed).
    bool textField(const char* id, const D2D_RECT_F& r, std::wstring& value, const wchar_t* placeholder, float leading = 0.0f);
    bool isFocused(const char* id) const noexcept { return m_focused == hash(id); }
    bool hasFocus() const noexcept { return m_focused != 0; }
    void focus(const char* id) noexcept { m_focused = hash(id); m_focusSelectAll = true; }
    void blur() noexcept { m_focused = 0; }
    // The window the fields copy to and paste from.
    void setWindow(HWND window) noexcept { m_window = window; }
    // The frame is drawn: a focused text field that was not drawn lost its surface (the palette,
    // the find bar or the dialog holding it closed) and the focus with it.
    void endFrame() noexcept { if (!m_focusSeen) m_focused = 0; m_focusSeen = false; }
    // Scroll areas: returns the scroll offset and clips to r; endScroll draws the scrollbar.
    float beginScroll(const D2D_RECT_F& r, float contentHeight, float& scroll);
    void endScroll(const D2D_RECT_F& r, float contentHeight, float scroll);

    static uint64_t hash(const char* s) noexcept;

private:
    // A text field's state across frames: its editing model (the selection, the history) and how
    // far its text is scrolled to the left (DIPs) to keep the caret in view.
    struct FieldState {
        text::FieldEdit edit;
        float scroll = 0.0f;
    };
    Graphics& m_graphics;
    const Theme& m_theme;
    Input& m_input;
    uint64_t m_active = 0;        // widget that owns the current press
    D2D_RECT_F m_gate[3]{};        // input gate rectangles (see setGate)
    bool m_gated = false;
    uint64_t m_focused = 0;       // text field that receives typing
    bool m_focusSelectAll = false;
    bool m_focusSeen = false;     // the focused field was drawn this frame
    std::unordered_map<uint64_t, FieldState> m_fields;
    HWND m_window = nullptr;      // the clipboard's owner
    int m_clipDepth = 0;
};

} // namespace pdfbin::ui
