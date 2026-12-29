// Colours and type of the PdfCraft interface, light and dark. Values are sampled from
// PdfCraft's own screenshots (docs/reference/pdfcraft) and its catalog hues.
#pragma once
#include <cstdint>

namespace pdfbin::ui {

struct Colour {
    float r = 0, g = 0, b = 0, a = 1;
    constexpr Colour withAlpha(float alpha) const noexcept { return Colour{ r, g, b, alpha }; }
};

namespace detail {
    constexpr float channel(uint32_t v) noexcept { return static_cast<float>(v & 0xFFu) / 255.0f; }
}

// 0xRRGGBB -> colour with the given alpha.
constexpr Colour rgb(uint32_t hex, float alpha = 1.0f) noexcept
{
    return Colour{ detail::channel(hex >> 16), detail::channel(hex >> 8), detail::channel(hex), alpha };
}

constexpr bool operator==(const Colour& a, const Colour& b) noexcept { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

// Selectable accent colours (Preferences > Appearance). Each has a deeper light-base
// variant and a brighter dark-base variant, like the original orange pair.
enum class AccentChoice : uint8_t { Orange, Blue, Violet, Teal, Green, Rose };
inline constexpr int kAccentCount = 6;
Colour accentColor(AccentChoice choice, bool darkBase) noexcept;

struct Theme {
    bool dark = false;

    Colour titleBg;        // window title bar
    Colour barBg;          // mode bar
    Colour panelBg;        // side panels and the view rail
    Colour canvasBg;       // the page area behind the pages
    Colour border;         // 1 px separators, field borders
    Colour hover;          // hovered button / row background
    Colour pressed;        // pressed button background
    Colour selectedBg;     // selected icon button background
    Colour fieldBg;        // search field background
    Colour paletteBg;      // the floating tool palette
    Colour tabActiveBg;    // active document tab

    Colour text;
    Colour textSecondary;
    Colour textTertiary;   // placeholders, disabled items
    Colour accent;         // the one brand colour (orange): active-mode underline, primary
                           // buttons, links, check marks, selection outlines
    Colour link;           // "View more" - same as accent
    Colour windowButtonHover;
    Colour windowCloseHover;
    Colour windowCloseText;

    Colour shadow;         // page / palette shadows
    Colour paper;          // the page itself
    Colour searchHit;
    Colour searchHitCurrent;
    Colour selection;      // text selection (Select tool)
    Colour toastBg;
    Colour toastText;
    Colour bannerBg;
    Colour bannerText;
    Colour bannerBorder;
    Colour badgeBg;        // comment count badges
    Colour captionIcon;    // icons in the title bar's right-hand group

    static Theme lightTheme() noexcept;
    static Theme darkTheme() noexcept;
    static Theme blackTheme() noexcept;   // pure-black surfaces for OLED screens

    // Re-tints accent/link and the accent-derived surfaces (selected row, banner) from a preset.
    void setAccent(AccentChoice choice) noexcept;
};

// The catalogue hues of pdfcraft_engine::catalog (RED, PURPLE, BLUE, GREEN, ORANGE, TEAL, PINK).
enum class Hue : uint8_t { Red, Purple, Blue, Green, Orange, Teal, Pink };
Colour hueColor(Hue hue) noexcept;

} // namespace pdfbin::ui
