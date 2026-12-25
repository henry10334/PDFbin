// Shared between shell.cpp / shell_draw.cpp / shell_page.cpp / shell_views.cpp.
#pragma once
#include "shell.h"

namespace pdfbin {

// The tool palette in pdfcraft's All tools mode (state.rs QuickTool, canvas/bars.rs).
extern const QuickToolDef kQuickTools[6];

// Metrics shared by the shell's drawing files (docs/UI_SPEC.md §7).
inline constexpr float kIconBar = 18.0f;      // bars, rail
inline constexpr float kIconList = 20.0f;     // lists, palette
inline constexpr float kRowHeight = 34.0f;
inline constexpr ULONGLONG kToastDurationMs = 3200;

const wchar_t* panelTitle(RightPanelKind kind) noexcept;
const char* panelIcon(RightPanelKind kind) noexcept;
const char* annotationIcon(AnnotationType type) noexcept;
const char* annotationKind(AnnotationType type) noexcept;   // "Note", "Highlight" …
const char* fieldIcon(const std::string& pdfType) noexcept;

} // namespace pdfbin
