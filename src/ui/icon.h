// Icon geometries, built once from the embedded Lucide markup (icons_data.h).
#pragma once
#include <d2d1.h>
#include <string>
#include <unordered_map>
#include <wrl/client.h>

namespace pdfbin::ui {

class IconCache {
public:
    void init(ID2D1Factory* factory);                  // parse + build every icon
    ID2D1PathGeometry* geometry(const char* name) const noexcept;   // nullptr when unknown
    size_t size() const noexcept { return m_geometries.size(); }

private:
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1PathGeometry>> m_geometries;
};

} // namespace pdfbin::ui
