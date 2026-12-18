#include "../../ui/mpr/MprCanvasFit.h"
#include "../../mpr/MprInteractionGeometry.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

bool near(double actual, double expected) {
    return std::abs(actual - expected) < 1e-10;
}

void testReferenceFrameFollowsRasterZoomAndPan() {
    using vg::mpr_display::ImageRect;
    const ImageRect reference{250, 200, 300, 200};
    const ImageRect centeredRaster{-200, -100, 1200, 800};
    const ImageRect displayedRaster{-260, -70, 1200, 800};
    const auto displayed = vg::mpr_display::followImageZoomAndPan(
        reference, centeredRaster, displayedRaster, 2.0);
    require(near(displayed.x, 40) && near(displayed.y, 130) &&
            near(displayed.width, 600) && near(displayed.height, 400),
            "fixed reference frame must share raster zoom and pan");

    const auto zoomedCenter = vg::mpr_display::followImageZoomAndPan(
        reference, centeredRaster, centeredRaster, 2.0);
    require(near(zoomedCenter.x + zoomedCenter.width * 0.5, 400) &&
            near(zoomedCenter.y + zoomedCenter.height * 0.5, 300),
            "zoom must keep the centered reference frame anchored at the viewport center");

    const auto panned = vg::mpr_display::followImageZoomAndPan(
        reference, centeredRaster, {-220, -60, 1200, 800}, 1.0);
    require(near(panned.x, 230) && near(panned.y, 240) &&
            near(panned.width, reference.width) && near(panned.height, reference.height),
            "zoom-one reference frame must retain the raster pan offset");
    std::cout << "PASS: fixed reference frame follows raster zoom and pan\n";
}

void testReferenceMotionUsesPlanePhysicalAxes() {
    using vg::mpr::interaction::BaseBases;
    using vg::mpr::interaction::ReferenceMotionToWorld;
    using vg::mpr_display::DisplayPlane;
    using vg::mpr_display::Uv;
    constexpr double width = 100.0;
    constexpr double height = 80.0;
    constexpr double spacing = 0.25;
    const Uv screenStart{0.4, 0.35};
    const Uv screenEnd{0.5, 0.55};
    const std::array planes{DisplayPlane::XY, DisplayPlane::XZ, DisplayPlane::YZ};
    const std::array bases{BaseBases[0], BaseBases[1], BaseBases[2]};
    const std::array expected{
        vg::mpr::interaction::Vec3{2.5, 4.0, 0.0},
        vg::mpr::interaction::Vec3{2.5, 0.0, 4.0},
        vg::mpr::interaction::Vec3{0.0, 5.0, 2.0},
    };
    for (std::size_t index = 0; index < planes.size(); ++index) {
        const auto referenceStart = vg::mpr_display::referenceUvFromScreenUv(planes[index], screenStart);
        const auto referenceEnd = vg::mpr_display::referenceUvFromScreenUv(planes[index], screenEnd);
        const auto motion = ReferenceMotionToWorld(bases[index],
            {referenceEnd.x - referenceStart.x, referenceEnd.y - referenceStart.y},
            static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), spacing, spacing);
        require(motion && near(motion->x, expected[index].x) && near(motion->y, expected[index].y) &&
                near(motion->z, expected[index].z),
                "canvas drag must map once from viewport to plane axes before applying physical pitch");
    }
    std::cout << "PASS: center dragging maps screen motion into plane-space physical offsets\n";
}

}

int main() {
    testReferenceFrameFollowsRasterZoomAndPan();
    testReferenceMotionUsesPlanePhysicalAxes();
}
