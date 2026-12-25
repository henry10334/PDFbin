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
