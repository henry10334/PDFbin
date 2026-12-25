#include "ui/svg_geometry.h"

namespace pdfbin::ui::svg {

using Microsoft::WRL::ComPtr;

bool build(ID2D1Factory* factory, const Icon& icon, ComPtr<ID2D1PathGeometry>& out) noexcept
{
    try {
        ComPtr<ID2D1PathGeometry> geometry;
        if (FAILED(factory->CreatePathGeometry(&geometry)))
            return false;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geometry->Open(&sink)))
            return false;
        sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
        for (const Shape& shape : icon.shapes) {
            if (shape.segments.empty())
                continue;
            sink->BeginFigure(D2D1::Point2F(shape.start.x, shape.start.y), D2D1_FIGURE_BEGIN_HOLLOW);
            for (const Segment& seg : shape.segments) {
                switch (seg.kind) {
                case Segment::Kind::Line: {
                    const D2D1_POINT_2F p = D2D1::Point2F(seg.p1.x, seg.p1.y);
                    sink->AddLines(&p, 1);
                    break;
                }
                case Segment::Kind::Quadratic: {
                    const D2D1_QUADRATIC_BEZIER_SEGMENT q = D2D1::QuadraticBezierSegment(
                        D2D1::Point2F(seg.p1.x, seg.p1.y), D2D1::Point2F(seg.p2.x, seg.p2.y));
                    sink->AddQuadraticBeziers(&q, 1);
                    break;
                }
                case Segment::Kind::Cubic: {
                    const D2D1_BEZIER_SEGMENT b = D2D1::BezierSegment(D2D1::Point2F(seg.p1.x, seg.p1.y),
                                                                      D2D1::Point2F(seg.p2.x, seg.p2.y),
                                                                      D2D1::Point2F(seg.p3.x, seg.p3.y));
                    sink->AddBeziers(&b, 1);
                    break;
                }
                case Segment::Kind::Arc: {
                    D2D1_ARC_SEGMENT a;
                    a.point = D2D1::Point2F(seg.p3.x, seg.p3.y);
                    a.size = D2D1::SizeF(seg.rx, seg.ry);
                    a.rotationAngle = seg.rotation;
                    a.sweepDirection = seg.sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE
                                                 : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
                    a.arcSize = seg.largeArc ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL;
                    sink->AddArc(&a);
                    break;
                }
                }
            }
            sink->EndFigure(shape.closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        }
        if (FAILED(sink->Close()))
            return false;
        out = geometry;
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace pdfbin::ui::svg
