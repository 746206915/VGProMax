#pragma once

#include "MprCore.h"
#include "MprInteractionGeometry.h"

#include <QPointF>
#include <QString>

#include <array>
#include <cstdint>

struct SliceRequest;

namespace vg::app {
class AppSliceSession;
struct VolumeGeometry;
}

namespace vg::mpr::planner {

struct MprRaster { std::uint32_t width = 0, height = 0; float spacing = 0; };
struct MprSampleFrame {
    Vec3d u, v, offset;
    std::array<double, 3> rotation;
};
struct MprSlices {
    std::array<vg::imaging::SliceBuffer, 3> pixels;
    std::array<MprRaster, 3> rasters{};
};

constexpr unsigned allMprViews = 0b111;

void appendMprDiagnostic(const QString& line);

interaction::Vec3 mprVector(const std::array<double, 3>& values);
interaction::VolumeGrid mprGrid(const vg::app::VolumeGeometry& geometry);
std::array<MprRaster, 3> fixedGridRasters(const interaction::VolumeGrid& grid,
                                         const interaction::Geometry& orientation);
std::array<double, 3> mprBodyFrameSupportExtents(
    const vg::app::VolumeGeometry& geometry, interaction::Vec3 bodyCenter,
    const std::array<interaction::Vec3, 3>& frameCenters);
std::array<MprSampleFrame, 3> mprSampleFrames(
    const vg::app::VolumeGeometry& geometry, const interaction::Geometry& orientation,
    interaction::Vec3 pivot, interaction::Vec3 sourceShift,
    const std::array<interaction::Vec3, 3>& centers, const char* stage = "runtime");
std::array<MprSampleFrame, 3> reconstructionSampleFrames(
    const vg::app::VolumeGeometry& geometry, const interaction::Geometry& previousOrientation,
    const std::array<interaction::Vec3, 3>& samplingCenters);
std::array<interaction::Vec3, 3> mprImageCenters(
    const vg::app::VolumeGeometry& geometry, const interaction::Geometry& orientation,
    interaction::Vec3 pivot);
unsigned mprMovedPlanes(const std::array<interaction::Vec3, 3>& before,
                        const std::array<interaction::Vec3, 3>& after);
interaction::Vec3 mprBodyCenter(const vg::app::VolumeGeometry& geometry,
                                const interaction::Geometry& orientation, interaction::Vec3 pivot,
                                interaction::Vec3 sourceShift);
QPointF mprPivotSourceUv(const MprRaster& raster, const interaction::Basis& frame,
                         interaction::Vec3 pivot, interaction::Vec3 center);

struct MprSlicePlanResult {
    bool success = false;
    MprSlices slices;
    QString error;
};

MprSlicePlanResult prepareMprSlices(
    const vg::app::VolumeGeometry& geometry, const vg::app::AppSliceSession& session,
    const std::array<MprSampleFrame, 3>& frames, const std::array<::SliceRequest, 3>& requests,
    unsigned dirtyViews,
    const std::array<MprRaster, 3>& currentRasters, bool keepRaster = false,
    bool preserveSpacing = false, const std::array<double, 3>& minimumHalfSpansMm = {});

} // namespace vg::mpr::planner
