// Tests for the ported pdfcraft-geom and pdfcraft-model code. Each test mirrors the Rust test
// of the same name. Build with the geom_tests project, or on any host:
//   g++ -std=c++20 -I src tests/geom_tests.cpp src/core/geom/geom.cpp src/core/model/page_attributes.cpp
#include "core/geom/geom.h"
#include "core/model/page_attributes.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

using namespace pdfbin;

int runSettingsTests();      // tests/settings_tests.cpp: core::Settings / core::AppSettings
int runTextPageTests();       // tests/text_page_tests.cpp: text::PageText (pdfcraft text.rs)
int runPageLayoutTests();     // tests/page_layout_tests.cpp: layout::* (craft-libs layout.rs / view.rs)
int runFindMatchesTests();    // tests/find_matches_tests.cpp: find::FindMatches (craft-libs find/matches.rs)
int runPlaceTests();          // tests/place_tests.cpp: geom::place (craft-libs behavior/overlay.rs)
int runFieldEditTests();
int runSvgTests();           // tests/svg_tests.cpp: ui::svg icon parsing (all embedded icons)      // tests/field_edit_tests.cpp: text::FieldEdit (craft-libs text_adapter.rs / intent.rs)

namespace {

int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

const double kNaN = std::numeric_limits<double>::quiet_NaN();
const double kInf = std::numeric_limits<double>::infinity();

// ---- geom::lib.rs ---------------------------------------------------------------

void rectNormalises()
{
    const geom::PageRect r = geom::PageRect::make(10.0f, 20.0f, 0.0f, 5.0f);
    CHECK(r.x0 == 0.0f && r.y0 == 5.0f);
    CHECK(r.width() == 10.0f && r.height() == 15.0f);
}

void rotationNormalisesNegativeAndLargeValues()
{
    CHECK(geom::rotationFromDegrees(-90) == geom::Rotation::R270);
    CHECK(geom::rotationFromDegrees(450) == geom::Rotation::R90);
    CHECK(geom::rotationFromDegrees(45) == geom::Rotation::R0);
    CHECK(geom::rotationFromDegrees(-360) == geom::Rotation::R0);
    CHECK(geom::swapsAxes(geom::Rotation::R90));
    CHECK(geom::swapsAxes(geom::Rotation::R270));
    CHECK(!geom::swapsAxes(geom::Rotation::R180));
    CHECK(geom::rotationDegrees(geom::Rotation::R270) == 270);
}

// ---- geom::perspective.rs -------------------------------------------------------

using geom::Homography;
using geom::Point;
using Quad = std::array<Point, 4>;

bool close(const Point& a, const Point& b)
{
    return std::abs(a[0] - b[0]) < 1e-6 && std::abs(a[1] - b[1]) < 1e-6;
}

void mapsEachCornerOntoItsTarget()
{
    const Quad from = { Point{ 12.0, 30.0 }, Point{ 410.0, 5.0 }, Point{ 430.0, 610.0 }, Point{ -4.0, 590.0 } };
    const Quad to   = { Point{ 0.0, 0.0 }, Point{ 400.0, 0.0 }, Point{ 400.0, 600.0 }, Point{ 0.0, 600.0 } };
    const auto h = Homography::fromPoints(from, to);
    CHECK(h.has_value());
    for (size_t i = 0; i < 4; ++i) {
        const auto r = h->apply(from[i]);
        CHECK(r.has_value() && close(*r, to[i]));
    }
}

void aRectangleOntoItselfIsTheIdentity()
{
    const Quad r = { Point{ 0.0, 0.0 }, Point{ 10.0, 0.0 }, Point{ 10.0, 20.0 }, Point{ 0.0, 20.0 } };
    const auto h = Homography::fromPoints(r, r);
    CHECK(h.has_value());
    const auto p = h->apply(Point{ 3.0, 7.0 });
    CHECK(p.has_value() && close(*p, Point{ 3.0, 7.0 }));

    const Quad narrow = { Point{ 0.0, 0.0 }, Point{ 1e10, 0.0 }, Point{ 1e10, 1.0 }, Point{ 0.0, 1.0 } };
    const auto hn = Homography::fromPoints(narrow, narrow);
    CHECK(hn.has_value());
    const auto q = hn->apply(Point{ 5e9, 0.5 });
    CHECK(q.has_value() && close(*q, Point{ 5e9, 0.5 }));
}

void theInverseTakesPointsBack()
{
    const Quad from = { Point{ 50.0, 40.0 }, Point{ 300.0, 70.0 }, Point{ 320.0, 400.0 }, Point{ 30.0, 380.0 } };
    const Quad to   = { Point{ 0.0, 0.0 }, Point{ 200.0, 0.0 }, Point{ 200.0, 300.0 }, Point{ 0.0, 300.0 } };
    const auto h = Homography::fromPoints(from, to);
    const auto back = Homography::fromPoints(to, from);
    CHECK(h.has_value() && back.has_value());
    const Point p = { 120.0, 210.0 };
    const auto fwd = h->apply(p);
    const auto rt = fwd ? back->apply(*fwd) : std::nullopt;
    CHECK(rt.has_value() && close(*rt, p));
}

void collinearOrNonFinitePointsHaveNoTransform()
{
    const Quad to = { Point{ 0.0, 0.0 }, Point{ 1.0, 0.0 }, Point{ 1.0, 1.0 }, Point{ 0.0, 1.0 } };
    CHECK(!Homography::fromPoints(Quad{ Point{ 0.0, 0.0 }, Point{ 1.0, 1.0 }, Point{ 2.0, 2.0 }, Point{ 3.0, 3.0 } }, to).has_value());
    CHECK(!Homography::fromPoints(to, Quad{ Point{ 0.0, 0.0 }, Point{ 1.0, 1.0 }, Point{ 2.75, 2.75 }, Point{ 3.0, 3.0 } }).has_value());
    CHECK(!Homography::fromPoints(to, Quad{ Point{ 0.0, 0.0 }, Point{ 1.0, 0.0 }, Point{ 2.0, 0.0 }, Point{ 0.0, 1.0 } }).has_value());
    CHECK(!Homography::fromPoints(Quad{ Point{ 0.0, 0.0 }, Point{ 0.0, 0.0 }, Point{ 0.0, 0.0 }, Point{ 0.0, 0.0 } }, to).has_value());
    CHECK(!Homography::fromPoints(Quad{ Point{ kNaN, 0.0 }, Point{ 1.0, 0.0 }, Point{ 1.0, 1.0 }, Point{ 0.0, 1.0 } }, to).has_value());
    CHECK(!Homography::fromPoints(Quad{ Point{ kInf, 0.0 }, Point{ 1.0, 0.0 }, Point{ 1.0, 1.0 }, Point{ 0.0, 1.0 } }, to).has_value());
}

void cornersComeBackInReadingOrderWhateverTheInputOrder()
{
    const Point tl = { 10.0, 12.0 }, tr = { 200.0, 5.0 }, br = { 210.0, 300.0 }, bl = { 0.0, 290.0 };
    const Quad expected = { tl, tr, br, bl };
    const Quad permutations[] = {
        Quad{ br, tl, bl, tr }, Quad{ bl, br, tr, tl }, Quad{ tr, br, bl, tl },
        Quad{ tl, bl, br, tr }, Quad{ br, bl, tl, tr }, Quad{ bl, tl, tr, br },
    };
    for (const Quad& input : permutations) {
        const auto got = geom::orderQuad(input);
        CHECK(got.has_value());
        for (size_t i = 0; i < 4; ++i)
            CHECK(close((*got)[i], expected[i]));
    }
    // Degenerate (collinear) or concave sets have no reading order; a plain square does.
    CHECK(!geom::orderQuad(Quad{ Point{ 0, 0 }, Point{ 1, 1 }, Point{ 2, 2 }, Point{ 3, 3 } }).has_value());
    CHECK(!geom::orderQuad(Quad{ Point{ 0, 0 }, Point{ 2, 0 }, Point{ 1, 0.5 }, Point{ 2, 2 } }).has_value());
    CHECK(geom::orderQuad(Quad{ Point{ 0, 0 }, Point{ 2, 0 }, Point{ 2, 2 }, Point{ 0, 2 } }).has_value());
}

// ---- geom::quad_points.rs -------------------------------------------------------

using Opt = std::optional<double>;
const double kA[8] = { 10.0, 20.0, 50.0, 20.0, 10.0, 40.0, 50.0, 40.0 };
const double kB[8] = { 60.0, 70.0, 90.0, 70.0, 60.0, 80.0, 90.0, 80.0 };

std::array<double, 8> arr8(const double* v)
{
    std::array<double, 8> a{};
    std::copy(v, v + 8, a.begin());
    return a;
}

std::vector<Opt> some(const std::vector<double>& v)
{
    return std::vector<Opt>(v.begin(), v.end());
}

std::vector<Opt> concat(const double* a, const double* b, size_t nb)
{
    std::vector<Opt> out;
    for (int i = 0; i < 8; ++i)
        out.push_back(a[i]);
    for (size_t i = 0; i < nb; ++i)
        out.push_back(b[i]);
    return out;
}

void finiteQuadsAreAllUsable()
{
    std::vector<double> all(std::begin(kA), std::end(kA));
    all.insert(all.end(), std::begin(kB), std::end(kB));
    const auto got = geom::usableQuads(some(all));
    CHECK(got.size() == 2);
    CHECK(got[0] == arr8(kA));
    CHECK(got[1] == arr8(kB));
    CHECK(geom::usableQuads({}).empty());
}

void anAllNanQuadIsUnusable()
{
    CHECK(geom::usableQuads(std::vector<Opt>(8, kNaN)).empty());
}

void oneNonFiniteEntryMakesItsQuadUnusable()
{
    for (double bad : { kNaN, kInf, -kInf, 1e300 }) {
        std::vector<double> q(std::begin(kA), std::end(kA));
        q[3] = bad;
        const auto got = geom::usableQuads(concat(q.data(), kB, 8));
        CHECK(got.size() == 1);
        CHECK(got[0] == arr8(kB));
    }
}

void usableValuesComeBackOnTheF32Grid()
{
    std::vector<double> q(std::begin(kA), std::end(kA));
    q[0] = 67108869.0;   // f32 cannot hold it exactly: it rounds to 67108872 there.
    q[1] = 0.1;
    const auto got = geom::usableQuads(some(q));
    CHECK(got.size() == 1);
    CHECK(got[0][0] == static_cast<double>(static_cast<float>(67108869.0)));
    CHECK(got[0][1] == static_cast<double>(static_cast<float>(0.1)));
    CHECK(got[0][0] != q[0]);
}

void aNonNumberDropsItsQuadWithoutShiftingTheNext()
{
    std::vector<Opt> entries = concat(kA, kB, 8);
    entries[2] = std::nullopt;
    const auto got = geom::usableQuads(entries);
    CHECK(got.size() == 1);
    CHECK(got[0] == arr8(kB));
}

void aTrailingPartialGroupIsDropped()
{
    const auto got = geom::usableQuads(concat(kA, kB, 4));
    CHECK(got.size() == 1);
    CHECK(got[0] == arr8(kA));
}

// ---- model::page_attributes (pdfcraft-model, engine-independent part) ------------

void pageAttributesFollowAcrobat()
{
    using model::PageAttributes;
    CHECK(model::normalizeRotation(450) == 90);
    CHECK(model::normalizeRotation(-90) == 270);
    CHECK(model::normalizeRotation(45) == 0);
    CHECK(model::normalizeUserUnit(std::nullopt) == 1.0);
    CHECK(model::normalizeUserUnit(0.5) == 1.0);
    CHECK(model::normalizeUserUnit(kNaN) == 1.0);
    CHECK(model::normalizeUserUnit(2.0) == 2.0);
    CHECK(model::normalizeUserUnit(1e9) == model::kMaxUserUnit);

    const std::array<double, 4> letter = { 0, 0, 612, 792 };
    CHECK(model::visibleBox(std::nullopt, std::nullopt) == letter);
    CHECK((model::visibleBox(std::array<double, 4>{ 0, 0, 0, 0 }, std::nullopt) == letter));            // no area
    CHECK((model::visibleBox(std::array<double, 4>{ 400, 300, 100, 50 }, std::nullopt) == std::array<double, 4>{ 100, 50, 400, 300 }));  // normalises
    CHECK((model::visibleBox(std::array<double, 4>{ 0, 0, 200, 200 }, std::array<double, 4>{ -50, -50, 250, 100 }) == std::array<double, 4>{ 0, 0, 200, 100 }));  // clipped
    CHECK((model::visibleBox(std::array<double, 4>{ 0, 0, 200, 200 }, std::array<double, 4>{ 300, 300, 400, 400 }) == std::array<double, 4>{ 0, 0, 200, 200 })); // disjoint -> media
    CHECK(model::visibleBox(std::array<double, 4>{ kNaN, 0, 100, 100 }, std::nullopt) == letter);       // non-finite

    PageAttributes page;
    page.crop = { 0, 0, 200, 100 };
    page.rotation = 90;
    page.userUnit = 1.0;
    CHECK((model::displaySize(page) == std::pair<double, double>(100.0, 200.0)));
    page.rotation = 0;
    page.userUnit = 2.0;
    CHECK((model::displaySize(page) == std::pair<double, double>(400.0, 200.0)));

    const std::array<double, 6> m90 = model::viewMatrixFor(90, { 0, 0, 10, 20 });
    CHECK((m90 == std::array<double, 6>{ 0, 1, -1, 0, 10, 0 }));
    const std::array<double, 6> m180 = model::viewMatrixFor(180, { 0, 0, 10, 20 });
    CHECK((m180 == std::array<double, 6>{ -1, 0, 0, -1, 10, 20 }));
    const std::array<double, 6> m270 = model::viewMatrixFor(270, { 0, 0, 10, 20 });
    CHECK((m270 == std::array<double, 6>{ 0, -1, 1, 0, 0, 20 }));
    const std::array<double, 6> m0 = model::viewMatrixFor(0, { 0, 0, 10, 20 });
    CHECK((m0 == std::array<double, 6>{ 1, 0, 0, 1, 0, 0 }));

    page.rotation = 0;
    page.crop = { 0, 0, 10, 20 };
    page.userUnit = 2.0;
    CHECK((model::viewMatrix(page) == std::array<double, 6>{ 0.5, 0, 0, 0.5, 0, 0 }));
}

} // namespace

int main()
{
    rectNormalises();
    rotationNormalisesNegativeAndLargeValues();
    mapsEachCornerOntoItsTarget();
    aRectangleOntoItselfIsTheIdentity();
    theInverseTakesPointsBack();
    collinearOrNonFinitePointsHaveNoTransform();
    cornersComeBackInReadingOrderWhateverTheInputOrder();
    finiteQuadsAreAllUsable();
    anAllNanQuadIsUnusable();
    oneNonFiniteEntryMakesItsQuadUnusable();
    usableValuesComeBackOnTheF32Grid();
    aNonNumberDropsItsQuadWithoutShiftingTheNext();
    aTrailingPartialGroupIsDropped();
    pageAttributesFollowAcrobat();
    g_failures += runSettingsTests();
    std::puts("settings_tests: all checks passed");
    g_failures += runTextPageTests();
    std::puts("text_page_tests: all checks passed");
    g_failures += runPageLayoutTests();
    std::puts("page_layout_tests: all checks passed");
    g_failures += runFindMatchesTests();
    g_failures += runPlaceTests();
    g_failures += runFieldEditTests();
    g_failures += runSvgTests();
    std::puts("find_matches_tests: all checks passed");

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("geom_tests: all checks passed");
    return 0;
}
