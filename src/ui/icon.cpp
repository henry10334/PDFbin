#include "ui/icon.h"
#include "ui/icons_data.h"
#include "ui/svg_geometry.h"

namespace pdfbin::ui {

void IconCache::init(ID2D1Factory* factory)
{
    m_geometries.clear();
    for (const icons::IconDef& def : icons::kIcons) {
        svg::Icon icon;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;
        if (svg::parse(def.svg, icon) && svg::build(factory, icon, geometry))
            m_geometries.emplace(def.name, geometry);
    }
}

ID2D1PathGeometry* IconCache::geometry(const char* name) const noexcept
{
    const auto it = m_geometries.find(name);
    return it == m_geometries.end() ? nullptr : it->second.Get();
}

} // namespace pdfbin::ui
