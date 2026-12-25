// Resource identifiers for PDFbin.
//
// The shell draws every piece of chrome itself on a single Direct2D canvas
// (docs/UI_SPEC.md), so there is no menu, dialog or status-bar resource: the only
// resource is the application icon. Command identifiers live in `src/ui/menus.h`
// (`ui::CommandId`); keyboard accelerators are translated in `Shell::handleKey`.
#pragma once

// Resources
#define IDI_PDFBIN            101
