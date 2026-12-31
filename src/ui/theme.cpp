#include "ui/theme.h"

namespace pdfbin::ui {

Theme Theme::lightTheme() noexcept
{
    Theme t;
    t.dark = false;
    t.titleBg         = rgb(0xE9E9EB);
    t.barBg           = rgb(0xFFFFFF);
    t.panelBg         = rgb(0xFFFFFF);
    t.canvasBg        = rgb(0xF1F1F3);
    t.border          = rgb(0xE1E1E4);
    t.hover           = rgb(0xF0F0F2);
    t.pressed         = rgb(0xE4E4E8);
    t.selectedBg      = rgb(0xFBE9DC);
    t.fieldBg         = rgb(0xF3F3F5);
    t.paletteBg       = rgb(0xFFFFFF);
    t.tabActiveBg     = rgb(0xF7F7F8);
    t.text            = rgb(0x15151A);
    t.textSecondary   = rgb(0x6F6F72);
    t.textTertiary    = rgb(0x9A9A9F);
    t.accent          = rgb(0xE8590C);   // orange
    t.link            = t.accent;
    t.windowButtonHover = rgb(0xDCDCE0);
    t.windowCloseHover  = rgb(0xC42B1C);
    t.windowCloseText   = rgb(0xFFFFFF);
    t.shadow          = rgb(0x000000, 0.22f);
    t.paper           = rgb(0xFFFFFF);
    t.searchHit       = rgb(0xFFE566, 0.55f);
    t.searchHitCurrent = rgb(0xFF9F1C, 0.75f);
    t.selection       = rgb(0x3390FF, 0.30f);
    t.toastBg         = rgb(0x2B2B30, 0.96f);
    t.toastText       = rgb(0xFFFFFF);
    t.bannerBg        = rgb(0xFFF1E6);
    t.bannerText      = rgb(0x5A2A0C);
    t.bannerBorder    = rgb(0xF6CBA6);
    t.badgeBg         = rgb(0xEDEDF0);
    t.captionIcon     = rgb(0x3C3C42);
    return t;
}

Theme Theme::darkTheme() noexcept
{
    Theme t;
    t.dark = true;
    t.titleBg         = rgb(0x1B1B1E);
    t.barBg           = rgb(0x26262A);
    t.panelBg         = rgb(0x26262A);
    t.canvasBg        = rgb(0x19191C);
    t.border          = rgb(0x323238);
    t.hover           = rgb(0x303036);
    t.pressed         = rgb(0x3A3A41);
    t.selectedBg      = rgb(0x4A3220);
    t.fieldBg         = rgb(0x1E1E22);
    t.paletteBg       = rgb(0x2E2E33);
    t.tabActiveBg     = rgb(0x303035);
    t.text            = rgb(0xDADADD);
    t.textSecondary   = rgb(0xA0A0A6);
    t.textTertiary    = rgb(0x74747A);
    t.accent          = rgb(0xFF922B);   // orange
    t.link            = t.accent;
    t.windowButtonHover = rgb(0x333338);
    t.windowCloseHover  = rgb(0xC42B1C);
    t.windowCloseText   = rgb(0xFFFFFF);
    t.shadow          = rgb(0x000000, 0.5f);
    t.paper           = rgb(0xFFFFFF);
    t.searchHit       = rgb(0xFFE566, 0.45f);
    t.searchHitCurrent = rgb(0xFF9F1C, 0.7f);
    t.selection       = rgb(0x5AA0FF, 0.35f);
    t.toastBg         = rgb(0x3A3A40, 0.96f);
    t.toastText       = rgb(0xFFFFFF);
    t.bannerBg        = rgb(0x3D2A18);
    t.bannerText      = rgb(0xF8E3D0);
    t.bannerBorder    = rgb(0x7A5230);
    t.badgeBg         = rgb(0x3A3A40);
    t.captionIcon     = rgb(0xD0D0D4);
    return t;
}

Theme Theme::blackTheme() noexcept
{
    // OLED palette: every chrome surface is pure black; only borders, hovers and text
    // separate the layers. Pages (paper) stay white, as in every other theme.
    Theme t;
    t.dark = true;
    t.titleBg         = rgb(0x000000);
    t.barBg           = rgb(0x000000);
    t.panelBg         = rgb(0x000000);
    t.canvasBg        = rgb(0x000000);
    t.border          = rgb(0x2A2A30);
    t.hover           = rgb(0x16161A);
    t.pressed         = rgb(0x1F1F24);
    t.selectedBg      = rgb(0x2A2118);   // placeholder: setAccent tints it from the accent
    t.fieldBg         = rgb(0x0B0B0D);
    t.paletteBg       = rgb(0x050506);
    t.tabActiveBg     = rgb(0x0B0B0D);
    t.text            = rgb(0xE8E8EB);
    t.textSecondary   = rgb(0xA3A3AB);
    t.textTertiary    = rgb(0x6F6F76);
    t.accent          = rgb(0xFF922B);   // placeholder: setAccent applies the chosen preset
    t.link            = t.accent;
    t.windowButtonHover = rgb(0x1A1A1E);
    t.windowCloseHover  = rgb(0xC42B1C);
    t.windowCloseText   = rgb(0xFFFFFF);
    t.shadow          = rgb(0x000000, 0.6f);
    t.paper           = rgb(0xFFFFFF);
    t.searchHit       = rgb(0xFFE566, 0.45f);
    t.searchHitCurrent = rgb(0xFF9F1C, 0.7f);
    t.selection       = rgb(0x5AA0FF, 0.35f);
    t.toastBg         = rgb(0x1A1A1E, 0.96f);
    t.toastText       = rgb(0xFFFFFF);
    t.bannerBg        = rgb(0x2A2118);   // placeholders: setAccent tints from the accent
    t.bannerText      = rgb(0xF8E3D0);
    t.bannerBorder    = rgb(0x7A5230);
    t.badgeBg         = rgb(0x1A1A1E);
    t.captionIcon     = rgb(0xD0D0D4);
    return t;
}

namespace {

Colour mixColour(const Colour& a, const Colour& b, float t) noexcept
{
    return Colour{ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0f };
}

} // namespace

Colour accentColor(AccentChoice choice, bool darkBase) noexcept
{
    switch (choice) {
    case AccentChoice::Orange: return rgb(darkBase ? 0xFF922B : 0xE8590C);   // the original brand orange
    case AccentChoice::Blue:   return rgb(darkBase ? 0x4DABF7 : 0x1971C2);
    case AccentChoice::Violet: return rgb(darkBase ? 0x9775FA : 0x7048E8);
    case AccentChoice::Teal:   return rgb(darkBase ? 0x22B8CF : 0x0C8599);
    case AccentChoice::Green:  return rgb(darkBase ? 0x51CF66 : 0x2F9E44);
    case AccentChoice::Rose:   return rgb(darkBase ? 0xF06595 : 0xD6336C);
    }
    return rgb(darkBase ? 0xFF922B : 0xE8590C);
}

void Theme::setAccent(AccentChoice choice) noexcept
{
    accent = accentColor(choice, dark);
    link = accent;
    // Accent-derived surfaces: the ratios reproduce the hand-tuned orange values of the
    // light/dark factories (selected row, banner) for any chosen accent.
    selectedBg = mixColour(panelBg, accent, dark ? 0.22f : 0.18f);
    bannerBg = mixColour(panelBg, accent, dark ? 0.14f : 0.12f);
    bannerBorder = mixColour(panelBg, accent, dark ? 0.45f : 0.38f);
    bannerText = dark ? mixColour(accent, rgb(0xFFFFFF), 0.60f) : mixColour(accent, rgb(0x000000), 0.50f);
}

Colour hueColor(Hue hue) noexcept
{
    switch (hue) {
    case Hue::Red:    return rgb(0xE03E3E);
    case Hue::Purple: return rgb(0x8E4EE6);
    case Hue::Blue:   return rgb(0x3A6FE8);
    case Hue::Green:  return rgb(0x2D9D5B);
    case Hue::Orange: return rgb(0xE88A1A);
    case Hue::Teal:   return rgb(0x149CA8);
    case Hue::Pink:   return rgb(0xD63B8F);
    }
    return rgb(0x3A6FE8);
}

} // namespace pdfbin::ui
