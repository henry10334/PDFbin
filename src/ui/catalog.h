// The tool catalogue of pdfcraft_engine::catalog (TOOL_GROUPS / TOOL_CATEGORIES) as data.
// Each group: id, label, Lucide icon name, hue, availability, and its sections' items.
#pragma once
#include <cstddef>
#include <cstdint>
#include "ui/theme.h"

namespace pdfbin::ui {

enum class Availability : uint8_t { Ready, Planned, Optional };

struct CatalogItem {
    const char* label;
    bool planned = false;        // shown dimmed inside the tool's options
};

struct CatalogSection {
    const char* title;           // nullptr = the group's items without a header
    const CatalogItem* items;
    size_t count;
};

struct ToolGroup {
    const char* id;
    const char* label;
    const char* icon;
    Hue hue;
    Availability availability;
    const char* note;            // "M7", "Optional" … shown when not Ready
    const CatalogSection* sections;
    size_t sectionCount;
};

struct ToolCategory {
    const char* label;
    const char* const* groups;   // group ids
    size_t count;
};

extern const ToolGroup kToolGroups[];
extern const size_t kToolGroupCount;
extern const ToolCategory kToolCategories[];
extern const size_t kToolCategoryCount;

const ToolGroup* toolGroup(const char* id) noexcept;
inline size_t toolGroupIndex(const ToolGroup* g) noexcept { return static_cast<size_t>(g - kToolGroups); }
inline const ToolGroup* toolGroupAt(size_t index) noexcept { return index < kToolGroupCount ? &kToolGroups[index] : nullptr; }

} // namespace pdfbin::ui
