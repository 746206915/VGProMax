#include "MprSlicePlanner.h"

#include "../app/AppSliceSession.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QIODevice>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace vg::mpr::planner {

namespace mprInput = interaction;

void appendMprDiagnostic(const QString& line) {
    const QString directory = QCoreApplication::applicationDirPath() + QStringLiteral("/log");
    QDir().mkpath(directory);
    QFile file(directory + QStringLiteral("/mpr-diagnostic.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    file.write((line + QLatin1Char('\n')).toUtf8());
    file.flush();
}

static double dot(vg::mpr::Vec3d left, vg::mpr::Vec3d right) {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

static std::array<vg::mpr::Vec3d, 3> mprVolumeAxes(const vg::app::VolumeGeometry& geometry) {
    const auto narrowed = [](const std::array<double, 3>& v) -> vg::mpr::Vec3d {
        return {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
    };
    return {narrowed(geometry.axisX), narrowed(geometry.axisY), narrowed(geometry.axisZ)};
}

static std::array<float, 3> mprVolumeSpacing(const vg::app::VolumeGeometry& geometry) {
    return {static_cast<float>(geometry.spacingMm[0]), static_cast<float>(geometry.spacingMm[1]),
            static_cast<float>(geometry.spacingMm[2])};
}

mprInput::Vec3 mprVector(const std::array<double, 3>& v) {
    return {v[0], v[1], v[2]};
}

mprInput::VolumeGrid mprGrid(const vg::app::VolumeGeometry& geometry) {
    return {mprVector(geometry.centerMm), geometry.sizeXYZ, geometry.spacingMm,
            {mprVector(geometry.axisX), mprVector(geometry.axisY), mprVector(geometry.axisZ)}};
}

std::array<MprRaster, 3> fixedGridRasters(const mprInput::VolumeGrid& grid,
                                          const mprInput::Geometry& orientation) {
    std::array<MprRaster, 3> result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto plane = mprInput::Planes[index];
        const std::size_t axisU = plane == mprInput::Plane::YZ ? 1u : 0u;
        const std::size_t axisV = plane == mprInput::Plane::XY ? 1u : 2u;
        const auto basis = orientation.frame(plane).reference;
        const auto matchesAxis = [](mprInput::Vec3 direction, mprInput::Vec3 axis) {
            return std::abs(std::abs(mprInput::Dot(direction, axis)) - 1.0) < 1e-12;
        };
        const bool directAxes = matchesAxis(basis.u, grid.axes[axisU]) &&
                                matchesAxis(basis.v, grid.axes[axisV]);
        if (!directAxes || !grid.sizeXYZ[axisU] || !grid.sizeXYZ[axisV] ||
            !std::isfinite(grid.spacingMm[axisU]) || !std::isfinite(grid.spacingMm[axisV]) ||
            !(grid.spacingMm[axisU] > 0.0) || !(grid.spacingMm[axisV] > 0.0))
            continue;
        const double step = std::min(grid.spacingMm[axisU], grid.spacingMm[axisV]);
        const double width = std::round((grid.sizeXYZ[axisU] - 1.0) * grid.spacingMm[axisU] / step) + 1.0;
        const double height = std::round((grid.sizeXYZ[axisV] - 1.0) * grid.spacingMm[axisV] / step) + 1.0;
        if (!(width >= 1.0 && height >= 1.0) ||
            width > std::numeric_limits<std::uint32_t>::max() ||
            height > std::numeric_limits<std::uint32_t>::max())
            continue;
        const float spacing = static_cast<float>(step);
        if (!std::isfinite(spacing) || !(spacing > 0.0f)) continue;
        result[index] = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), spacing};
    }
    return result;
}

std::array<double, 3> mprBodyFrameSupportExtents(const vg::app::VolumeGeometry& geometry,
    mprInput::Vec3 bodyCenter, const std::array<mprInput::Vec3, 3>& frameCenters) {
    const auto grid = mprGrid(geometry);
    double radiusSquared = 0.0;
    for (std::size_t axis = 0; axis < grid.axes.size(); ++axis) {
        const double half = 0.5 * (static_cast<double>(grid.sizeXYZ[axis]) - 1.0) * grid.spacingMm[axis];
        radiusSquared += half * half;
    }
    const double radius = std::sqrt(radiusSquared);
    std::array<double, 3> result{};
    for (std::size_t frame = 0; frame < result.size(); ++frame) {
        const auto delta = frameCenters[frame] - bodyCenter;
        result[frame] = radius + std::sqrt(mprInput::Dot(delta, delta));
    }
    return result;
}

std::array<MprSampleFrame, 3> mprSampleFrames(const vg::app::VolumeGeometry& geometry,
                                                      const mprInput::Geometry& orientation,
                                                      mprInput::Vec3 pivot, mprInput::Vec3 sourceShift,
                                                      const std::array<mprInput::Vec3, 3>& centers,
                                                      const char* stage) {
    static std::set<QString> diagnosticKeys;
    const QString diagnosticKey = QString::fromLatin1(stage) + QStringLiteral("/%1/%2/%3")
        .arg(geometry.centerMm[0], 0, 'f', 6).arg(geometry.centerMm[1], 0, 'f', 6).arg(geometry.centerMm[2], 0, 'f', 6);
    const bool writeDiagnostic = diagnosticKeys.insert(diagnosticKey).second;
    std::array<MprSampleFrame, 3> frames;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto f = orientation.frame(mprInput::Planes[i]);
        const auto offset = orientation.sourcePoint(centers[i], pivot) + sourceShift - mprVector(geometry.centerMm);
        frames[i] = {{f.sampling.u.x, f.sampling.u.y, f.sampling.u.z},
                     {f.sampling.v.x, f.sampling.v.y, f.sampling.v.z},
                     {offset.x, offset.y, offset.z},
                     {f.rotationDegrees.x, f.rotationDegrees.y, f.rotationDegrees.z}};
        if (writeDiagnostic) {
            appendMprDiagnostic(QStringLiteral(
                "MPR_SAMPLE_DIAGNOSTIC stage=%1 axis=%2 samplingWorld=(%3,%4,%5) geometryCenter=(%6,%7,%8) "
                "frameOffset=(%9,%10,%11) requestCenterOffset=(%9,%10,%11) spacing=(%12,%13,%14) "
                "axisBasisX=(%15,%16,%17) axisBasisY=(%18,%19,%20) axisBasisZ=(%21,%22,%23)")
                .arg(QString::fromLatin1(stage)).arg(static_cast<int>(i))
                .arg(centers[i].x, 0, 'f', 9).arg(centers[i].y, 0, 'f', 9).arg(centers[i].z, 0, 'f', 9)
                .arg(geometry.centerMm[0], 0, 'f', 9).arg(geometry.centerMm[1], 0, 'f', 9).arg(geometry.centerMm[2], 0, 'f', 9)
                .arg(offset.x, 0, 'f', 9).arg(offset.y, 0, 'f', 9).arg(offset.z, 0, 'f', 9)
                .arg(geometry.spacingMm[0], 0, 'f', 9).arg(geometry.spacingMm[1], 0, 'f', 9).arg(geometry.spacingMm[2], 0, 'f', 9)
                .arg(geometry.axisX[0], 0, 'f', 9).arg(geometry.axisX[1], 0, 'f', 9).arg(geometry.axisX[2], 0, 'f', 9)
                .arg(geometry.axisY[0], 0, 'f', 9).arg(geometry.axisY[1], 0, 'f', 9).arg(geometry.axisY[2], 0, 'f', 9)
                .arg(geometry.axisZ[0], 0, 'f', 9).arg(geometry.axisZ[1], 0, 'f', 9).arg(geometry.axisZ[2], 0, 'f', 9));
        }
    }
    return frames;
}

std::array<MprSampleFrame, 3> reconstructionSampleFrames(
        const vg::app::VolumeGeometry& geometry, const mprInput::Geometry& previousOrientation,
        const std::array<mprInput::Vec3, 3>& samplingCenters) {
    std::array<MprSampleFrame, 3> frames;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto previous = previousOrientation.frame(mprInput::Planes[i]);
        const auto offset = samplingCenters[i] - mprVector(geometry.centerMm);
        frames[i] = {{previous.sampling.u.x, previous.sampling.u.y, previous.sampling.u.z},
                     {previous.sampling.v.x, previous.sampling.v.y, previous.sampling.v.z},
                     {offset.x, offset.y, offset.z},
                     {previous.rotationDegrees.x, previous.rotationDegrees.y, previous.rotationDegrees.z}};
    }
    return frames;
}

std::array<mprInput::Vec3, 3> mprImageCenters(const vg::app::VolumeGeometry& geometry,
                                                   const mprInput::Geometry& orientation,
                                                    mprInput::Vec3 pivot) {
    const auto anchor = mprVector(geometry.centerMm);
    std::array<mprInput::Vec3, 3> centers;
    for (std::size_t i = 0; i < centers.size(); ++i)
        centers[i] = orientation.place(mprInput::Planes[i], pivot, anchor).referenceCenter;
    return centers;
}

unsigned mprMovedPlanes(const std::array<mprInput::Vec3, 3>& before,
                               const std::array<mprInput::Vec3, 3>& after) {
    unsigned mask = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
        const auto d = after[i] - before[i];
        if (mprInput::Dot(d, d) > 1e-24) mask |= 1u << i;
    }
    return mask;
}

// The body fields report the actual world displacement of the original
// volume center, including displacement from rotation around a remote pivot.
mprInput::Vec3 mprBodyCenter(const vg::app::VolumeGeometry& geometry,
                                  const mprInput::Geometry& orientation, mprInput::Vec3 pivot,
                                  mprInput::Vec3 sourceShift) {
    return pivot + orientation.objectRotation().apply(mprVector(geometry.centerMm) - pivot - sourceShift);
}

static double projectedVolumeHalfSpan(const vg::app::VolumeGeometry& geometry, vg::mpr::Vec3d direction) {
    const auto axes = mprVolumeAxes(geometry);
    const auto pitch = mprVolumeSpacing(geometry);
    double extent = 0;
    for (std::size_t i = 0; i < axes.size(); ++i)
        extent += (geometry.sizeXYZ[i] - 1) * static_cast<double>(pitch[i]) * 0.5 * std::abs(dot(axes[i], direction));
    return extent;
}

MprSlicePlanResult prepareMprSlices(
    const vg::app::VolumeGeometry& geometry, const vg::app::AppSliceSession& session,
    const std::array<MprSampleFrame, 3>& frames, const std::array<::SliceRequest, 3>& planeRequests,
    unsigned dirtyViews,
    const std::array<MprRaster, 3>& currentRasters, bool keepRaster, bool preserveSpacing,
    const std::array<double, 3>& minimumHalfSpansMm) {
    MprSlicePlanResult result;
    auto& slices = result.slices;
    auto& error = result.error;
    constexpr std::array<::SlicePlane, 3> planes{SLICE_PLANE_XY, SLICE_PLANE_XZ, SLICE_PLANE_YZ};
    const auto axes = mprVolumeAxes(geometry);
    const auto voxelSpacing = mprVolumeSpacing(geometry);
    const auto axisAligned = [](Vec3d direction) {
        return std::max({std::abs(direction.x), std::abs(direction.y), std::abs(direction.z)}) > 1 - 1e-13;
    };
    const auto volumeOblique = !std::all_of(axes.begin(), axes.end(), axisAligned);
    auto requests = planeRequests;
    std::array<std::array<double, 2>, 3> spans;
    std::array<bool, 3> oblique{};
    std::uint64_t unchangedPixels = 0;
    std::uint64_t unchangedSamples = 0;
    double longestSpan = 0.0;
    for (std::size_t index = 0; index < planes.size(); ++index) {
        if (!(dirtyViews & (1u << index))) {
            const auto pixels = static_cast<std::uint64_t>(currentRasters[index].width) * currentRasters[index].height;
            unchangedPixels += pixels;
            unchangedSamples += pixels * std::max(1u, requests[index].slabPixels);
            continue;
        }
        auto& plane = requests[index];
        const auto& frame = frames[index];
        plane.plane = planes[index];
        plane.rotationXDeg = static_cast<float>(frame.rotation[0]);
        plane.rotationYDeg = static_cast<float>(frame.rotation[1]);
        plane.rotationZDeg = static_cast<float>(frame.rotation[2]);
        plane.centerOffsetX = static_cast<float>(frame.offset.x);
        plane.centerOffsetY = static_cast<float>(frame.offset.y);
        plane.centerOffsetZ = static_cast<float>(frame.offset.z);
        if (!std::isfinite(plane.centerOffsetX) || !std::isfinite(plane.centerOffsetY) || !std::isfinite(plane.centerOffsetZ)) {
            error = QStringLiteral("切面中心超出可表示范围。");
            return result;
        }
        // Bound the original volume in the inverse-mapped sampling axes. The
        // untouched active view keeps exactly its previous raster and pitch.
        oblique[index] = volumeOblique || !axisAligned(frame.u) || !axisAligned(frame.v);
        spans[index] = {2.0 * (projectedVolumeHalfSpan(geometry, frame.u) + std::abs(dot(frame.offset, frame.u))),
                        2.0 * (projectedVolumeHalfSpan(geometry, frame.v) + std::abs(dot(frame.offset, frame.v)))};
        if (index < minimumHalfSpansMm.size() && minimumHalfSpansMm[index] > 0.0) {
            const double fixedHalfSpan = minimumHalfSpansMm[index];
            spans[index][0] = std::max(spans[index][0], 2.0 * fixedHalfSpan);
            spans[index][1] = std::max(spans[index][1], 2.0 * fixedHalfSpan);
        }
        longestSpan = std::max({longestSpan, spans[index][0], spans[index][1]});
    }
    if ((keepRaster && !preserveSpacing) || !dirtyViews) {
        slices.rasters = currentRasters;
        for (std::size_t index = 0; index < requests.size(); ++index) {
            if (!(dirtyViews & (1u << index))) continue;
            auto& plane = requests[index];
            const auto raster = currentRasters[index];
            plane.width = raster.width;
            plane.height = raster.height;
            plane.spacing = raster.spacing;
            if (!session.extract(plane, &slices.pixels[index], &error)) return result;
        }
        result.success = true;
        return result;
    }

    if (keepRaster && !preserveSpacing) {
        for (std::size_t index = 0; index < requests.size(); ++index) {
            if (!(dirtyViews & (1u << index))) continue;
            const double previousWidth = static_cast<double>(currentRasters[index].width) * currentRasters[index].spacing;
            const double previousHeight = static_cast<double>(currentRasters[index].height) * currentRasters[index].spacing;
            spans[index][0] = std::max(spans[index][0], previousWidth);
            spans[index][1] = std::max(spans[index][1], previousHeight);
            longestSpan = std::max({longestSpan, spans[index][0], spans[index][1]});
        }
    }

    constexpr std::uint32_t maxSide = 4096;
    constexpr std::uint64_t maxPixels = 4 * 1024 * 1024;
    constexpr std::uint64_t maxSamples = 24 * 1024 * 1024;
    const float finestSpacing = *std::min_element(voxelSpacing.begin(), voxelSpacing.end());
    bool preserveExistingExtent = preserveSpacing && currentRasters[0].spacing > 0;
    bool preserveCurrentSpacing = preserveExistingExtent;
    const double initialSpacing = preserveCurrentSpacing
        ? currentRasters[0].spacing : std::max<double>(finestSpacing, longestSpan / (maxSide - 2));
    float spacing = initialSpacing <= std::numeric_limits<float>::max()
        ? static_cast<float>(initialSpacing) : std::numeric_limits<float>::infinity();
    slices.rasters = currentRasters;
    while (std::isfinite(spacing) && spacing > 0.0f) {
        const auto dimension = [&](double span, bool forceOdd) -> std::uint32_t {
            const double intervals = span / spacing;
            if (!std::isfinite(intervals) || intervals > maxSide - 1) return maxSide + 1;
            const double tolerance = 1e-12 * std::max(1.0, intervals);
            auto pixels = static_cast<std::uint32_t>(std::ceil(intervals - tolerance)) + 1;
            if ((forceOdd || spacing > finestSpacing || intervals < 1) && pixels % 2 == 0) ++pixels;
            return pixels;
        };
        std::uint64_t pixels = unchangedPixels;
        std::uint64_t samples = unchangedSamples;
        for (std::size_t index = 0; index < requests.size(); ++index) {
            if (!(dirtyViews & (1u << index))) continue;
            auto& plane = requests[index];
            plane.width = dimension(spans[index][0], oblique[index]);
            plane.height = dimension(spans[index][1], oblique[index]);
            if (preserveExistingExtent) {
                plane.width = std::max(plane.width, currentRasters[index].width);
                plane.height = std::max(plane.height, currentRasters[index].height);
            }
            plane.spacing = preserveExistingExtent && currentRasters[index].spacing > 0
                ? currentRasters[index].spacing : spacing;
            if (plane.width > maxSide || plane.height > maxSide) {
                pixels = maxPixels + 1;
                break;
            }
            pixels += static_cast<std::uint64_t>(plane.width) * plane.height;
            samples += static_cast<std::uint64_t>(plane.width) * plane.height * std::max(1u, plane.slabPixels);
        }
        if (pixels <= maxPixels && samples <= maxSamples) {
            for (std::size_t index = 0; index < requests.size(); ++index) {
                if (!(dirtyViews & (1u << index))) continue;
                const auto& plane = requests[index];
                if (!session.extract(plane, &slices.pixels[index], &error)) return result;
                slices.rasters[index] = {plane.width, plane.height, plane.spacing};
            }
            result.success = true;
            return result;
        }
        if (preserveCurrentSpacing) preserveCurrentSpacing = false;
        preserveExistingExtent = false;
        spacing *= 1.5f;
    }
    error = QStringLiteral("切片物理范围过大，无法分配三向预览。");
    return result;
}

QPointF mprPivotSourceUv(const MprRaster& raster, const mprInput::Basis& frame,
                               mprInput::Vec3 pivot, mprInput::Vec3 center) {
    const auto p = pivot - center;
    return {0.5 + mprInput::Dot(p, frame.u) / (raster.width * static_cast<double>(raster.spacing)),
            0.5 + mprInput::Dot(p, frame.v) / (raster.height * static_cast<double>(raster.spacing))};
}

} // namespace vg::mpr::planner
