// Direct2D side of the icon renderer: svg::Icon -> ID2D1PathGeometry (stroke-only figures).
#pragma once
#include <d2d1.h>
#include <wrl/client.h>
#include "ui/svg_shapes.h"

namespace pdfbin::ui::svg {

// Builds a geometry for the icon; every figure is hollow (stroked when drawn).
bool build(ID2D1Factory* factory, const Icon& icon, Microsoft::WRL::ComPtr<ID2D1PathGeometry>& out) noexcept;

} // namespace pdfbin::ui::svg
