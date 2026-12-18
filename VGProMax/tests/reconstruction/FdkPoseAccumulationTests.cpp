#include "../../../FDKRecon/core/ReconApi.cpp"
#include "../../mpr/MprInteractionGeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
using Vec3 = vg::mpr::interaction::Vec3;
using Rotation = vg::mpr::interaction::detail::Rotation;

void require(bool condition, const char* label) {
    if (!condition) {
        std::cerr << "FAIL: " << label << '\n';
        std::exit(EXIT_FAILURE);
    }
}

Vec3 scaled(Vec3 value, double amount) {
    return {value.x * amount, value.y * amount, value.z * amount};
}

Vec3 normalized(Vec3 value) {
    return scaled(value, 1.0 / std::sqrt(vg::mpr::interaction::Dot(value, value)));
}

ReconParam makeParameters() {
    ReconParam parameters{};
    parameters.ImageWidth = parameters.ImageFullWidth = 512;
    parameters.ImageHeight = parameters.ImageFullHeight = 512;
    parameters.ImageQuantity = 240;
    parameters.SDD = 584.517578f;
    parameters.SOD = 59.069378f;
    parameters.DetectorOffsetH = -0.756103f;
    parameters.DetectorOffsetV = 3.206123f;
    parameters.PxSize = parameters.PySize = 0.594f;
    parameters.AngleExtent = 240.0f;
    parameters.RotateDirection = 1;
    parameters.Rxn = 5;
    parameters.Ryn = 4;
    parameters.Rzn = 3;
    parameters.RxStep = parameters.RyStep = parameters.RzStep = 0.015f;
    parameters.VoxelxOffset = -0.8063241f;
    parameters.VoxelyOffset = 2.1904762f;
    parameters.VoxelzOffset = -3.5252151f;
    parameters.VoxelxRotate = 53.93124f;
    parameters.VoxelyRotate = -24.50485f;
    parameters.VoxelzRotate = 15.58093f;
    return parameters;
}

void testProductionBackprojectAccumulatesIntoThePosedGrid() {
    const auto parameters = makeParameters();
    const ReconOptions options{0, RECON_FILTER_RAMP};
    ReconContext context(parameters, RECON_BACKEND_CPU, &options);
    context.accum.resize(context.geom.voxels);

    std::vector<float> filtered(std::size_t(context.geom.width) * context.geom.height);
    for (std::uint32_t row = 0; row < context.geom.height; ++row)
        for (std::uint32_t column = 0; column < context.geom.width; ++column)
            filtered[std::size_t(row) * context.geom.width + column] =
                1.0f + 0.375f * column + 0.625f * row;

    const double radians = std::acos(-1.0) / 180.0;
    const double radiansPerView = parameters.AngleExtent * radians / parameters.ImageQuantity;
    const auto scanRotation = Rotation::fromEulerDegrees({parameters.AxisRotateX, parameters.AxisRotateY, 0});
    const auto gridRotation = Rotation::fromEulerDegrees({parameters.VoxelxRotate, parameters.VoxelyRotate,
                                                          parameters.VoxelzRotate}) * scanRotation;
    const Vec3 scanAxis = scanRotation.apply(Vec3{0, 0, 1});
    const Vec3 pivot{parameters.AxisOffsetH, 0, 0};
    const double beamDepth = std::sqrt(double(parameters.SOD) * parameters.SOD -
                                       double(parameters.AxisOffsetH) * parameters.AxisOffsetH);
    const Vec3 source{0, -beamDepth, 0};
    const Vec3 foot = pivot + scaled(scanAxis,
        vg::mpr::interaction::Dot(source - pivot, scanAxis));
    const Vec3 beam = normalized(foot - source);
    const Vec3 horizontal = normalized(vg::mpr::interaction::Cross(beam, scanAxis));
    const Vec3 vertical = scanAxis;
    const Vec3 center{parameters.AxisOffsetH + parameters.VoxelxOffset,
                      parameters.VoxelyOffset, parameters.VoxelzOffset};
    double expectedSum = 0;

    for (std::uint32_t frame : {0u, parameters.ImageQuantity / 2, parameters.ImageQuantity - 1}) {
        const double angle = frame * radiansPerView;
        const auto scanAtView = Rotation::about(scanAxis, angle * (180.0 / std::acos(-1.0)));
        for (std::uint32_t z = 0; z < parameters.Rzn; ++z)
            for (std::uint32_t y = 0; y < parameters.Ryn; ++y)
                for (std::uint32_t x = 0; x < parameters.Rxn; ++x) {
                    if (x != parameters.Rxn / 2 || y != parameters.Ryn / 2 || z != parameters.Rzn / 2)
                        continue;
                    Vec3 world = center;
                    const std::array<std::uint32_t, 3> index{x, y, z};
                    const std::array<double, 3> spacing{parameters.RxStep, parameters.RyStep,
                                                        parameters.RzStep};
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        const Vec3 basis = gridRotation.apply(axis == 0 ? Vec3{1, 0, 0} :
                            axis == 1 ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
                        const double localIndex = double(index[axis]) -
                            (std::array{parameters.Rxn, parameters.Ryn, parameters.Rzn}[axis] - 1) * 0.5;
                        world = world + scaled(basis, localIndex * spacing[axis]);
                    }
                    const Vec3 samplePoint = pivot + scanAtView.apply(world - pivot);
                    const Vec3 rayPoint = samplePoint - source;
                    const double depth = vg::mpr::interaction::Dot(beam, rayPoint);
                    if (!(depth > 1e-9)) continue;
                    const double column = (context.geom.idealDistance *
                        vg::mpr::interaction::Dot(horizontal, rayPoint) / depth - context.geom.u0) / context.geom.px;
                    const double row = (context.geom.idealDistance *
                        vg::mpr::interaction::Dot(vertical, rayPoint) / depth - context.geom.v0) / context.geom.py;
                    if (column < 0 || row < 0 || column > context.geom.width - 1 || row > context.geom.height - 1)
                        continue;
                    const double filteredValue = 1.0 + 0.375 * column + 0.625 * row;
                    const double weight = context.geom.axisDistance / depth;
                    expectedSum += filteredValue * weight * weight;
                }
        backproject(context, filtered.data(), context.geom.coefficients[frame].data(), context.accum.data());
    }

    const auto centerIndex = (std::size_t(parameters.Rzn / 2) * parameters.Ryn + parameters.Ryn / 2) *
                             parameters.Rxn + parameters.Rxn / 2;
    const double actualSum = context.accum[centerIndex];
    require(expectedSum > 0, "posed synthetic voxel must receive projection samples");
    require(std::abs(actualSum - expectedSum) <= std::max(1e-4, expectedSum * 2e-5),
            "production backproject kernel must sample and accumulate at the posed voxel coordinates");
    std::cout << "PASS: production CPU backproject accumulates into the rotated and offset voxel grid\n";
}

void test916GeometryUsesTheFullRotatedOutputGrid() {
    auto parameters = makeParameters();
    parameters.Rxn = parameters.Ryn = parameters.Rzn = 800;
    parameters.RxStep = parameters.RyStep = parameters.RzStep = .015f;
    parameters.ImageWidth = parameters.ImageFullWidth = 64;
    parameters.ImageHeight = parameters.ImageFullHeight = 48;
    parameters.PxSize = parameters.PySize = .099f;

    const recon::Geometry geometry(parameters);
    require(geometry.voxels == std::size_t{800} * 800 * 800,
            "916 output must retain all 800 cubed voxel indices");

    const auto scanRotation = Rotation::fromEulerDegrees({parameters.AxisRotateX, parameters.AxisRotateY, 0});
    const auto gridRotation = Rotation::fromEulerDegrees({parameters.VoxelxRotate, parameters.VoxelyRotate,
                                                          parameters.VoxelzRotate}) * scanRotation;
    const Vec3 pivot{parameters.AxisOffsetH, 0, 0};
    const Vec3 center{parameters.AxisOffsetH + parameters.VoxelxOffset,
                      parameters.VoxelyOffset, parameters.VoxelzOffset};
    const Vec3 scanAxis = scanRotation.apply(Vec3{0, 0, 1});
    const double beamDepth = std::sqrt(double(parameters.SOD) * parameters.SOD -
                                       double(parameters.AxisOffsetH) * parameters.AxisOffsetH);
    const Vec3 source{0, -beamDepth, 0};
    const Vec3 foot = pivot + scaled(scanAxis,
        vg::mpr::interaction::Dot(source - pivot, scanAxis));
    const Vec3 beam = normalized(foot - source);
    const Vec3 horizontal = normalized(vg::mpr::interaction::Cross(beam, scanAxis));
    const std::array<Vec3, 3> projectionAxes{beam, horizontal, scanAxis};
    const std::array<std::uint32_t, 3> counts{parameters.Rxn, parameters.Ryn, parameters.Rzn};
    const std::array<double, 3> spacing{parameters.RxStep, parameters.RyStep, parameters.RzStep};
    std::array<double, 3> worldSupport{};
    for (std::size_t worldAxis = 0; worldAxis < 3; ++worldAxis)
        for (std::size_t gridAxis = 0; gridAxis < 3; ++gridAxis) {
            const Vec3 direction = gridRotation.apply(gridAxis == 0 ? Vec3{1, 0, 0} :
                gridAxis == 1 ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
            const double component = worldAxis == 0 ? direction.x : worldAxis == 1 ? direction.y : direction.z;
            worldSupport[worldAxis] += counts[gridAxis] * spacing[gridAxis] * std::abs(component);
        }
    require(std::abs(worldSupport[0] - 16.5082) < .001 &&
            std::abs(worldSupport[1] - 18.7881) < .001 &&
            std::abs(worldSupport[2] - 20.2320) < .001,
            "916 world-axis bounds must reflect the complete rotated 12 mm local grid");

    const double radians = std::acos(-1.0) / 180.0;
    const double angleStep = parameters.AngleExtent * radians / parameters.ImageQuantity;
    for (const std::uint32_t frame : {0u, parameters.ImageQuantity / 2, parameters.ImageQuantity - 1}) {
        const auto scanAtView = Rotation::about(scanAxis,
            frame * angleStep * (180.0 / std::acos(-1.0)));
        const auto& coefficients = geometry.coefficients[frame];
        for (std::size_t corner = 0; corner < 8; ++corner) {
            const std::array<std::uint32_t, 3> index{{
                corner & 1 ? parameters.Rxn - 1 : 0,
                corner & 2 ? parameters.Ryn - 1 : 0,
                corner & 4 ? parameters.Rzn - 1 : 0
            }};
            Vec3 world = center;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const Vec3 direction = gridRotation.apply(axis == 0 ? Vec3{1, 0, 0} :
                    axis == 1 ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
                const double localIndex = double(index[axis]) - (counts[axis] - 1) * .5;
                world = world + scaled(direction, localIndex * spacing[axis]);
            }
            const Vec3 ray = pivot + scanAtView.apply(world - pivot) - source;
            for (std::size_t projectionAxis = 0; projectionAxis < projectionAxes.size(); ++projectionAxis) {
                const double expected = vg::mpr::interaction::Dot(projectionAxes[projectionAxis], ray);
                const auto coefficient = projectionAxis * 4;
                const double actual = coefficients[coefficient] + coefficients[coefficient + 1] * index[0] +
                    coefficients[coefficient + 2] * index[1] + coefficients[coefficient + 3] * index[2];
                require(std::abs(actual - expected) < 2e-3,
                        "916 FDK affine must map every output corner into the posed voxel grid");
            }
        }
    }
    std::cout << "PASS: 916 output bounds and FDK coordinates retain the full rotated 800 cubed grid\n";
}
}

int main() {
    testProductionBackprojectAccumulatesIntoThePosedGrid();
    test916GeometryUsesTheFullRotatedOutputGrid();
}
