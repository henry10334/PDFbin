// Host test: the SVG parser handles every embedded Lucide icon, and a few hand-checked shapes.
#include "ui/svg_shapes.h"
#include "ui/icons_data.h"
#include <cmath>
#include <cstdio>
#include <string>

using namespace pdfbin::ui;

namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }
} // namespace

int main()
{
    // Every embedded icon parses and yields geometry.
    int parsed = 0, shapes = 0;
    for (const icons::IconDef& def : icons::kIcons) {
        svg::Icon icon;
        if (svg::parse(def.svg, icon) && !icon.shapes.empty()) {
            ++parsed;
            shapes += static_cast<int>(icon.shapes.size());
        } else {
            std::printf("FAIL: icon %s did not parse\n", def.name);
            ++failures;
        }
    }
    check(parsed == static_cast<int>(icons::kIconCount), "all icons parse");
    std::printf("parsed %d icons, %d figures\n", parsed, shapes);

    // A simple line path.
    svg::Icon line;
    check(svg::parse("<path d=\"M5 12h14\" />", line), "parse H path");
    check(line.shapes.size() == 1 && line.shapes[0].segments.size() == 1, "one line segment");
    if (!line.shapes.empty() && !line.shapes[0].segments.empty()) {
        check(near(line.shapes[0].start.x, 5) && near(line.shapes[0].start.y, 12), "start point");
        check(near(line.shapes[0].segments[0].p1.x, 19) && near(line.shapes[0].segments[0].p1.y, 12), "H end point");
    }

    // Relative commands and implicit repeats.
    svg::Icon rel;
    check(svg::parse("<path d=\"m3 3 6 6 3-3\" />", rel), "parse relative path");
    check(rel.shapes.size() == 1 && rel.shapes[0].segments.size() == 2, "two implicit linetos");
    if (!rel.shapes.empty() && rel.shapes[0].segments.size() == 2) {
        check(near(rel.shapes[0].segments[1].p1.x, 12) && near(rel.shapes[0].segments[1].p1.y, 6), "second relative point");
    }

    // Circle -> two arcs.
    svg::Icon circle;
    check(svg::parse("<circle cx=\"12\" cy=\"12\" r=\"10\" />", circle), "parse circle");
    check(circle.shapes.size() == 1 && circle.shapes[0].segments.size() == 2, "circle is two half arcs");
    if (!circle.shapes.empty() && circle.shapes[0].segments.size() == 2) {
        const auto& a = circle.shapes[0].segments[0];
        check(a.kind == svg::Segment::Kind::Arc && near(a.rx, 10) && near(a.p3.x, 2), "arc radius and end");
    }

    // Rounded rect.
    svg::Icon rr;
    check(svg::parse("<rect width=\"18\" height=\"18\" x=\"3\" y=\"3\" rx=\"2\" />", rr), "parse rect");
    check(rr.shapes.size() == 1 && rr.shapes[0].segments.size() == 8 && rr.shapes[0].closed, "rounded rect has 4 lines + 4 arcs");

    // Polyline.
    svg::Icon poly;
    check(svg::parse("<polyline points=\"4 4 10 10 4 16\" />", poly), "parse polyline");
    check(poly.shapes.size() == 1 && poly.shapes[0].segments.size() == 2, "polyline has two segments");

    // Smooth curves.
    svg::Icon smooth;
    check(svg::parse("<path d=\"M12 3a9 9 0 1 0 0 18 9 9 0 1 0 0-18\" />", smooth), "parse arc path");
    check(smooth.shapes.size() == 1 && smooth.shapes[0].segments.size() == 2, "two arcs in one figure");

    if (failures == 0)
        std::printf("svg_tests: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
