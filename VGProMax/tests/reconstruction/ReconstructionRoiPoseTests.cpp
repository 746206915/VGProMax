#include "../../ui/reconstruction/ReconstructionRoiGeometry.h"
#include "../../recon/ReconPoseGeometry.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
using namespace vg::reconstruction_roi;
using vg::mpr::interaction::Geometry;
using vg::mpr::interaction::Mode;
using vg::mpr::interaction::Plane;
using vg::mpr::interaction::detail::Rotation;
using vg::mpr::interaction::Dot;

void require(bool condition, const char* label) {
    if (!condition) {
        std::cerr << "FAIL: " << label << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool near(double actual, double expected) {
    return std::abs(actual - expected) < 1e-10;
}

void testDisplayedPoseKeepsTheExactSliceCorners() {
    const auto rotation = Rotation::fromEulerDegrees({0, 0, 45});
    const Vec3 offsetCenter{3.25, -4.5, 6.75};
    VolumeGrid displayGrid{offsetCenter, {800, 800, 800}, {.015, .015, .015},
                          {rotation.apply(Vec3{1, 0, 0}), rotation.apply(Vec3{0, 1, 0}),
                           rotation.apply(Vec3{0, 0, 1})}};
    const SliceImage slice{{}, {1, 0, 0}, {0, 1, 0}, 1600, 1600, .015, .015};
    const auto outline = makeSliceOutline(displayGrid, slice);
    require(outline && outline->count == 4, "rotated central section must be a four-corner polygon");

    const double halfSpan = 800 * .015 * .5 * std::sqrt(2.0);
    const std::array<Vec2, 4> expected{{
        {.5, .5 - halfSpan / 24.0},
        {.5 + halfSpan / 24.0, .5},
        {.5, .5 + halfSpan / 24.0},
        {.5 - halfSpan / 24.0, .5},
    }};
    for (const auto vertex : expected) {
        std::size_t matches = 0;
        for (std::size_t index = 0; index < outline->count; ++index)
            if (near(outline->displayUv[index].x, vertex.x) &&
                near(outline->displayUv[index].y, vertex.y)) ++matches;
        require(matches == 1, "pose-transformed grid must retain its true rotated corner");
    }
    std::cout << "PASS: displayed reconstruction pose preserves all four ROI corners\n";
}

void testFixedRoiAndReferencePlanesIgnoreObjectPose() {
    const auto base = Rotation::fromEulerDegrees({53.9312414, -24.5048521, 15.5809334});
    const auto objectDelta = Rotation::fromEulerDegrees({12, -7, 31});
    const Vec3 center{-0.8063241, 2.1904762, -3.5252152};
    const std::array<Vec3, 3> axes{base.apply(Vec3{1, 0, 0}), base.apply(Vec3{0, 1, 0}),
                                   base.apply(Vec3{0, 0, 1})};
    const VolumeGrid fixedGrid{center, {800, 800, 800}, {.015, .015, .015}, axes};
    const auto fixedPose = VolumePose{center, axes, std::array<double, 3>{6, 6, 6}};
    const auto movedCenter = center + Vec3{4, -2, 3};
    const auto movedAxes = std::array<Vec3, 3>{objectDelta.apply(axes[0]), objectDelta.apply(axes[1]),
                                               objectDelta.apply(axes[2])};
    const VolumePose movedAnatomy{movedCenter, movedAxes, std::array<double, 3>{6, 6, 6}};
    require(validPose(fixedPose) && validPose(movedAnatomy), "fixed ROI and moved anatomy poses must be valid");
    require(fixedGrid.center.x == fixedPose.centerMm.x && fixedGrid.center.y == fixedPose.centerMm.y &&
            fixedGrid.center.z == fixedPose.centerMm.z && fixedGrid.axes[0].x == fixedPose.axes[0].x &&
            fixedGrid.axes[0].y == fixedPose.axes[0].y && fixedGrid.axes[0].z == fixedPose.axes[0].z,
            "object pose changes must not replace the fixed ROI pose");
    require(std::abs(movedAnatomy.centerMm.x - fixedPose.centerMm.x) > 1e-3 ||
            std::abs(movedAnatomy.axes[0].x - fixedPose.axes[0].x) > 1e-3,
            "displayed anatomy must move relative to the fixed ROI");
    for (std::size_t axis = 0; axis < axes.size(); ++axis)
        require(std::abs(Dot(axes[axis], axes[axis]) - 1.0) < 1e-12,
                "reference triad must remain aligned to the reconstructed grid");

    Geometry orientation;
    orientation.setMode(Mode::RotateVolume);
    orientation.setReferenceRotation(base);
    const auto reference = orientation.frame(Plane::XY).reference;
    require(Dot(reference.u, axes[0]) > 1.0 - 1e-12 && Dot(reference.v, axes[1]) > 1.0 - 1e-12 &&
            Dot(reference.normal, axes[2]) > 1.0 - 1e-12,
            "MPR reference planes must align to the fixed reconstructed grid");
    orientation.setObjectRotation(objectDelta);
    const auto movedSampling = orientation.sourcePoint(center + axes[0], center);
    const auto expectedSampling = center + objectDelta.inverse().apply(axes[0]);
    require(std::abs(movedSampling.x - expectedSampling.x) < 1e-12 &&
            std::abs(movedSampling.y - expectedSampling.y) < 1e-12 &&
            std::abs(movedSampling.z - expectedSampling.z) < 1e-12,
            "body pose must inverse-map sampling while keeping reference grid unchanged");

    const auto pivot = vg::mpr::interaction::CommonPivot(fixedGrid, {}, 700, true);
    const auto expectedPivot = center + axes[2] * ((700.0 - 399.5) * .015);
    require(pivot && std::abs(pivot->x - expectedPivot.x) < 1e-12 &&
            std::abs(pivot->y - expectedPivot.y) < 1e-12 &&
            std::abs(pivot->z - expectedPivot.z) < 1e-12,
            "reconstructed layer slider must move along local ROI Z");
    std::cout << "PASS: body pose changes anatomy while retaining fixed ROI geometry\n";
}

void testReconstructedXyRollRotatesBodyDataWithoutMovingSlicePlanes() {
    const auto base = Rotation::fromEulerDegrees({84.6311914, 2.73456397, 13.5562406});
    Geometry orientation;
    orientation.setMode(Mode::RotateVolume);
    orientation.setReferenceRotation(base);
    const std::array<Plane, 3> planes{Plane::XY, Plane::XZ, Plane::YZ};
    std::array<vg::mpr::interaction::Frame, 3> before{};
    for (std::size_t index = 0; index < planes.size(); ++index)
        before[index] = orientation.frame(planes[index]);
    const Vec3 pivot{3.25, -4.5, 6.75};
    const Vec3 anchor{-0.8, 2.2, -3.5};
    const auto activePlacementBefore = orientation.place(Plane::XY, pivot, anchor);
    constexpr double screenDeltaDegrees = 7.25;

    require(orientation.rotateObjectInPlane(Plane::XY, screenDeltaDegrees),
            "XY body-data rotation must be accepted");
    const auto afterActive = orientation.frame(Plane::XY);
    const auto same = [](Vec3 actual, Vec3 expected) {
        return std::abs(actual.x - expected.x) < 1e-12 &&
               std::abs(actual.y - expected.y) < 1e-12 &&
               std::abs(actual.z - expected.z) < 1e-12;
    };
    require(same(afterActive.reference.u, before[0].reference.u) &&
            same(afterActive.reference.v, before[0].reference.v) &&
            same(afterActive.reference.normal, before[0].reference.normal) &&
            same(orientation.place(Plane::XY, pivot, anchor).referenceCenter,
                 activePlacementBefore.referenceCenter) &&
            same(orientation.place(Plane::XY, pivot, anchor).samplingCenter,
                 orientation.sourcePoint(activePlacementBefore.referenceCenter, pivot)),
            "XY screen plane and center must remain fixed while its body data is inverse-mapped");
    const auto activeNormal = base.apply(Vec3{0, 0, 1});
    const auto delta = Rotation::about(activeNormal, screenDeltaDegrees);
    const auto actualObject = orientation.objectRotation();
    for (const Vec3 axis : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}}) {
        const auto actual = actualObject.apply(axis);
        const auto expected = delta.apply(axis);
        require(same(actual, expected), "the body must rotate around the active XY normal");
    }
    require(same(afterActive.sampling.normal, before[0].sampling.normal),
            "the active XY slice must retain its physical section normal");
    require(!same(afterActive.sampling.u, before[0].sampling.u) &&
            !same(afterActive.sampling.v, before[0].sampling.v),
            "the active XY slice samples the rotated body within its fixed plane");
    for (std::size_t index = 1; index < planes.size(); ++index) {
        const auto after = orientation.frame(planes[index]);
        require(same(after.reference.u, before[index].reference.u) &&
                same(after.reference.v, before[index].reference.v) &&
                same(after.reference.normal, before[index].reference.normal) &&
                !same(after.sampling.u, before[index].sampling.u) &&
                !same(after.sampling.normal, before[index].sampling.normal),
                "both other slice requests must cut the rotated body at fixed view orientations");
    }
    std::cout << "PASS: reconstructed XY roll rotates body data without moving slice planes\n";
}

void testBodyRotationUsesCenterAfterTranslation() {
    const auto base = Rotation::fromEulerDegrees({23.5, -11.25, 6.0});
    Geometry orientation;
    orientation.setMode(Mode::RotateVolume);
    orientation.setReferenceRotation(base);
    const Vec3 geometryCenter{1.75, -2.5, 0.625};
    Vec3 pivot{-3.0, 4.0, 2.0};
    Vec3 sourceShift{};
    const std::array<Vec3, 3> referenceCenters{};
    const auto bodyCenter = [&](Vec3 shift) {
        return pivot + orientation.objectRotation().apply(geometryCenter - pivot - shift);
    };
    const auto originalCenter = bodyCenter(sourceShift);
    const auto activePlane = orientation.frame(Plane::XY).reference;
    const Vec3 translation = activePlane.u * 2.25 - activePlane.v * 1.5;
    const auto translated = orientation.translateDrag(Plane::XY, {pivot, sourceShift, referenceCenters}, translation);
    require(translated.has_value(), "body translation in the active slice plane must be accepted");
    sourceShift = translated->sourceShift;
    const auto translatedCenter = bodyCenter(sourceShift);
    require(std::abs(translatedCenter.x - (originalCenter.x + translation.x)) < 1e-12 &&
            std::abs(translatedCenter.y - (originalCenter.y + translation.y)) < 1e-12 &&
            std::abs(translatedCenter.z - (originalCenter.z + translation.z)) < 1e-12,
            "body translation must move the rotation center by its world-space delta");

    const auto fixedPivot = pivot;
    require(orientation.rotateObjectInPlane(Plane::XY, 18.0),
            "body rotation after translation must be accepted");
    const auto rotationAxis = base.apply(Vec3{0, 0, 1});
    const auto expectedRotatedCenter = pivot + Rotation::about(rotationAxis, 18.0).apply(translatedCenter - pivot);
    const auto rotatedCenter = bodyCenter(sourceShift);
    const auto sampledCenter = orientation.sourcePoint(rotatedCenter, pivot) + sourceShift;
    require(std::abs(pivot.x - fixedPivot.x) < 1e-12 &&
            std::abs(pivot.y - fixedPivot.y) < 1e-12 &&
            std::abs(pivot.z - fixedPivot.z) < 1e-12 &&
            std::abs(rotatedCenter.x - expectedRotatedCenter.x) < 1e-12 &&
            std::abs(rotatedCenter.y - expectedRotatedCenter.y) < 1e-12 &&
            std::abs(rotatedCenter.z - expectedRotatedCenter.z) < 1e-12 &&
            std::abs(sampledCenter.x - geometryCenter.x) < 1e-12 &&
            std::abs(sampledCenter.y - geometryCenter.y) < 1e-12 &&
            std::abs(sampledCenter.z - geometryCenter.z) < 1e-12,
            "rotation after translation must orbit the moved slice around the fixed crosshair pivot");
    std::cout << "PASS: body rotation keeps the crosshair pivot fixed after slice translation\n";
}

void testReconstructedBodyRotationRoundTripsThroughOutputPose() {
    ReconParam parameters{};
    parameters.AxisRotateX = 0.0f;
    parameters.AxisRotateY = 0.0f;
    parameters.VoxelxRotate = 84.6311914f;
    parameters.VoxelyRotate = 2.73456397f;
    parameters.VoxelzRotate = 13.5562406f;
    parameters.VoxelxOffset = 3.336216f;
    parameters.VoxelyOffset = 3.130468f;
    parameters.VoxelzOffset = -1.425343f;
    const auto baseGrid = vg::recon_geometry::outputGridRotation(parameters);
    const auto originalCenter = vg::recon_geometry::outputCenter(parameters);
    Geometry orientation;
    orientation.setMode(Mode::RotateVolume);
    orientation.setReferenceRotation(baseGrid);
    require(orientation.rotateObjectInPlane(Plane::XY, 11.0),
            "reconstructed XY body rotation must be accepted");
    const auto movedGrid = vg::recon_geometry::gridRotationForDisplayedBody(
        orientation.objectRotation(), baseGrid);
    const auto expectedMovedGrid = orientation.objectRotation().inverse() * baseGrid;
    for (const Vec3 axis : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}})
        require(Dot(movedGrid.apply(axis), expectedMovedGrid.apply(axis)) > 1.0 - 1e-12,
            "rotated reconstruction grid must match the displayed sampling orientation");
    const Vec3 pivot{-3.0, 4.0, 2.0};
    const auto movedCenter = orientation.sourcePoint(originalCenter, pivot);
    const auto pose = vg::recon_geometry::poseForGrid(movedCenter, movedGrid, parameters);
    parameters.VoxelxOffset = static_cast<float>(pose.offsetMm.x);
    parameters.VoxelyOffset = static_cast<float>(pose.offsetMm.y);
    parameters.VoxelzOffset = static_cast<float>(pose.offsetMm.z);
    parameters.VoxelxRotate = static_cast<float>(pose.rotationDegrees.x);
    parameters.VoxelyRotate = static_cast<float>(pose.rotationDegrees.y);
    parameters.VoxelzRotate = static_cast<float>(pose.rotationDegrees.z);
    const auto restoredGrid = vg::recon_geometry::outputGridRotation(parameters);
    const auto restoredCenter = vg::recon_geometry::outputCenter(parameters);
    const auto restoredDisplayRotation = vg::recon_geometry::objectRotationForGrid(parameters, baseGrid);
    require(Dot(restoredGrid.apply(Vec3{1, 0, 0}), movedGrid.apply(Vec3{1, 0, 0})) > 1.0 - 1e-12 &&
            Dot(restoredGrid.apply(Vec3{0, 1, 0}), movedGrid.apply(Vec3{0, 1, 0})) > 1.0 - 1e-12 &&
            Dot(restoredGrid.apply(Vec3{0, 0, 1}), movedGrid.apply(Vec3{0, 0, 1})) > 1.0 - 1e-12 &&
            Dot(restoredDisplayRotation.apply(Vec3{1, 0, 0}), orientation.objectRotation().apply(Vec3{1, 0, 0})) > 1.0 - 1e-12 &&
            Dot(restoredDisplayRotation.apply(Vec3{0, 1, 0}), orientation.objectRotation().apply(Vec3{0, 1, 0})) > 1.0 - 1e-12 &&
            Dot(restoredDisplayRotation.apply(Vec3{0, 0, 1}), orientation.objectRotation().apply(Vec3{0, 0, 1})) > 1.0 - 1e-12 &&
            std::abs(restoredCenter.x - movedCenter.x) < 1e-6 &&
            std::abs(restoredCenter.y - movedCenter.y) < 1e-6 &&
            std::abs(restoredCenter.z - movedCenter.z) < 1e-6,
            "saved reconstruction output pose must match the displayed sampling map");
    std::cout << "PASS: reconstructed body pose matches its rotated slice sampling\n";
}

void testOutputPoseRoundTripPreservesNonZeroScanTilt() {
    ReconParam parameters{};
    parameters.AxisRotateX = 17.25f;
    parameters.AxisRotateY = -11.5f;
    parameters.VoxelxRotate = 84.6311914f;
    parameters.VoxelyRotate = 2.73456397f;
    parameters.VoxelzRotate = 13.5562406f;
    parameters.AxisOffsetH = 1.75f;
    parameters.VoxelxOffset = 3.336216f;
    parameters.VoxelyOffset = 3.130468f;
    parameters.VoxelzOffset = -1.425343f;
    const auto baseGrid = vg::recon_geometry::outputGridRotation(parameters);
    const auto displayRotation = Rotation::fromEulerDegrees({-19.0, 12.0, 7.0});
    const auto desiredGrid = vg::recon_geometry::gridRotationForDisplayedBody(displayRotation, baseGrid);
    const auto expectedBodyGrid = displayRotation.inverse() * baseGrid;
    require(Dot(desiredGrid.apply(Vec3{1, 0, 0}), expectedBodyGrid.apply(Vec3{1, 0, 0})) > 1.0 - 1e-12 &&
            Dot(desiredGrid.apply(Vec3{0, 1, 0}), expectedBodyGrid.apply(Vec3{0, 1, 0})) > 1.0 - 1e-12 &&
            Dot(desiredGrid.apply(Vec3{0, 0, 1}), expectedBodyGrid.apply(Vec3{0, 0, 1})) > 1.0 - 1e-12,
            "display rotation must produce the matching reconstruction grid");
    const auto desiredCenter = vg::recon_geometry::outputCenter(parameters);
    const auto pose = vg::recon_geometry::poseForGrid(desiredCenter, desiredGrid, parameters);
    parameters.VoxelxOffset = static_cast<float>(pose.offsetMm.x);
    parameters.VoxelyOffset = static_cast<float>(pose.offsetMm.y);
    parameters.VoxelzOffset = static_cast<float>(pose.offsetMm.z);
    parameters.VoxelxRotate = static_cast<float>(pose.rotationDegrees.x);
    parameters.VoxelyRotate = static_cast<float>(pose.rotationDegrees.y);
    parameters.VoxelzRotate = static_cast<float>(pose.rotationDegrees.z);
    const auto roundTripGrid = vg::recon_geometry::outputGridRotation(parameters);
    const auto roundTripDisplay = vg::recon_geometry::objectRotationForGrid(parameters, baseGrid);
    require(Dot(roundTripGrid.apply(Vec3{1, 0, 0}), desiredGrid.apply(Vec3{1, 0, 0})) > 1.0 - 1e-12 &&
            Dot(roundTripGrid.apply(Vec3{0, 1, 0}), desiredGrid.apply(Vec3{0, 1, 0})) > 1.0 - 1e-12 &&
            Dot(roundTripGrid.apply(Vec3{0, 0, 1}), desiredGrid.apply(Vec3{0, 0, 1})) > 1.0 - 1e-12 &&
            Dot(roundTripDisplay.apply(Vec3{1, 0, 0}), displayRotation.apply(Vec3{1, 0, 0})) > 1.0 - 1e-12 &&
            Dot(roundTripDisplay.apply(Vec3{0, 1, 0}), displayRotation.apply(Vec3{0, 1, 0})) > 1.0 - 1e-12 &&
            Dot(roundTripDisplay.apply(Vec3{0, 0, 1}), displayRotation.apply(Vec3{0, 0, 1})) > 1.0 - 1e-12,
            "output angles must round-trip with nonzero axis tilt");
    std::cout << "PASS: output pose round-trips with nonzero scan tilt\n";
}

void testDisplayedSamplingBakesIntoTheNextReconstructionGrid() {
    for (const Plane activePlane : {Plane::XY, Plane::XZ, Plane::YZ}) {
    ReconParam parameters{};
    parameters.AxisRotateX = 8.5f;
    parameters.AxisRotateY = -4.25f;
    parameters.AxisOffsetH = 1.2f;
    parameters.VoxelxRotate = 31.0f;
    parameters.VoxelyRotate = -17.0f;
    parameters.VoxelzRotate = 8.0f;
    parameters.VoxelxOffset = 3.4f;
    parameters.VoxelyOffset = -2.2f;
    parameters.VoxelzOffset = 6.7f;
    const auto baseGrid = vg::recon_geometry::outputGridRotation(parameters);
    Geometry orientation;
    orientation.setMode(Mode::RotateVolume);
    orientation.setReferenceRotation(baseGrid);
    require(orientation.rotateObjectInPlane(activePlane, 30.0),
            "a 30-degree body rotation must be accepted");

    const Vec3 pivot{-6.0, 4.0, 2.5};
    const auto oldCenter = vg::recon_geometry::outputCenter(parameters);
    const auto tangent = orientation.frame(activePlane).reference.u * 1.75 -
        orientation.frame(activePlane).reference.v * 0.8;
    const auto sourceShift = orientation.translateSourceShift({}, tangent);
    const auto newGrid = vg::recon_geometry::gridRotationForDisplayedBody(
        orientation.objectRotation(), baseGrid);
    const auto newCenter = orientation.sourcePoint(oldCenter, pivot) + sourceShift;
    const auto pose = vg::recon_geometry::poseForGrid(newCenter, newGrid, parameters);
    parameters.VoxelxOffset = static_cast<float>(pose.offsetMm.x);
    parameters.VoxelyOffset = static_cast<float>(pose.offsetMm.y);
    parameters.VoxelzOffset = static_cast<float>(pose.offsetMm.z);
    parameters.VoxelxRotate = static_cast<float>(pose.rotationDegrees.x);
    parameters.VoxelyRotate = static_cast<float>(pose.rotationDegrees.y);
    parameters.VoxelzRotate = static_cast<float>(pose.rotationDegrees.z);
    const auto reconstructedGrid = vg::recon_geometry::outputGridRotation(parameters);
    const auto actualCenter = vg::recon_geometry::outputCenter(parameters);
    const auto close = [](Vec3 actual, Vec3 expected) {
        return std::abs(actual.x - expected.x) < 1e-6 &&
               std::abs(actual.y - expected.y) < 1e-6 &&
               std::abs(actual.z - expected.z) < 1e-6;
    };
    require(close(actualCenter, newCenter),
            "exported reconstruction offset must encode the inverse-mapped center");
    const auto oldPoint = [&](Vec3 local) {
        return oldCenter + baseGrid.apply(local);
    };
    const auto newPoint = [&](Vec3 local) {
        return actualCenter + reconstructedGrid.apply(local);
    };
    Geometry preview;
    preview.setMode(Mode::RotateVolume);
    preview.setReferenceRotation(baseGrid);
    preview.setObjectRotation(vg::recon_geometry::objectRotationForGrid(parameters, baseGrid));
    const auto previewShift = actualCenter - preview.sourcePoint(oldCenter, pivot);
    const std::array<std::array<Vec3, 2>, 3> planeSamples{{
        {{{0.25, -0.5, 0.0}, {-1.0, 0.2, 0.0}}},
        {{{0.25, 0.0, 0.75}, {-1.0, 0.0, 0.1}}},
        {{{0.0, -0.5, 0.75}, {0.0, 0.2, 0.1}}},
    }};
    for (const auto& plane : planeSamples) {
        for (const Vec3 local : plane) {
            const auto displayed = orientation.sourcePoint(oldPoint(local), pivot) + sourceShift;
            const auto baked = newPoint(local);
            const auto previewed = preview.sourcePoint(oldPoint(local), pivot) + previewShift;
            require(std::abs(displayed.x - baked.x) < 2e-5 &&
                    std::abs(displayed.y - baked.y) < 2e-5 &&
                    std::abs(displayed.z - baked.z) < 2e-5,
                    "the next reconstruction grid must reproduce displayed MPR sampling");
            require(std::abs(previewed.x - baked.x) < 2e-5 &&
                    std::abs(previewed.y - baked.y) < 2e-5 &&
                    std::abs(previewed.z - baked.z) < 2e-5,
                    "output-pose preview must reproduce the next reconstruction grid");
        }
    }
    }
    std::cout << "PASS: displayed sampling maps to the next reconstruction grid\n";
}
}

int main() {
    testDisplayedPoseKeepsTheExactSliceCorners();
    testFixedRoiAndReferencePlanesIgnoreObjectPose();
    testReconstructedXyRollRotatesBodyDataWithoutMovingSlicePlanes();
    testBodyRotationUsesCenterAfterTranslation();
    testReconstructedBodyRotationRoundTripsThroughOutputPose();
    testOutputPoseRoundTripPreservesNonZeroScanTilt();
    testDisplayedSamplingBakesIntoTheNextReconstructionGrid();
}
