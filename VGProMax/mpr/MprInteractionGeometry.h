#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

// Application geometry only. No dependency on Qt, the renderer, or VolumeSlice's ABI.
namespace vg::mpr::interaction {

struct Vec2 { double x = 0, y = 0; };
struct Vec3 { double x = 0, y = 0, z = 0; };

constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
constexpr Vec3 operator*(Vec3 a, double s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
constexpr double Dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr Vec3 Cross(Vec3 a, Vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// UI view order, *not* SlicePlane's ABI order. Map by name when constructing a request.
enum class Plane { XY, XZ, YZ };
enum class Mode { RotateCrosshair, RotateVolume };
inline constexpr std::array<Plane, 3> Planes{Plane::XY, Plane::XZ, Plane::YZ};

struct Basis {
    Vec3 u;       // Increasing source column.
    Vec3 v;       // Increasing source row (display up in the vertically flipped MPR shader).
    Vec3 normal;  // u cross v.
};

inline constexpr std::array<Basis, 3> BaseBases{{
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},   // XY
    {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},  // XZ
    {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}}    // YZ
}};

struct Line {
    Plane other;
    Vec2 direction; // Unit direction in the reference image's (column, row) axes. Sign is arbitrary.
};

struct Frame {
    Basis reference;   // Geometry for overlays / drag axes, in display world coordinates.
    Basis sampling;    // Geometry for source bounds / sampling, in original volume world coordinates.
    Vec3 rotationDegrees; // Fixed-world XYZ Euler degrees for this plane's VolumeSlice request.
    std::array<Line, 2> intersections; // Both pass through the common pivot, not necessarily the image center.
};

struct Placement {
    Frame frame;
    Vec3 referenceCenter; // Image-center world point before inverse object rotation.
    Vec3 samplingCenter;  // Subtract the original volume center for SliceRequest.centerOffset.
    Vec2 pivotMm;         // P relative to referenceCenter along (column, row), in physical mm.
};

struct ImagePosition {
    Vec2 pixel; // Continuous original-image column/row: the first pixel center is (0, 0).
    Vec2 uv;    // Source UV, before display flips Y. First pixel center is (0.5/width, 0.5/height).
};

// The caller owns this state (alongside Geometry's two rotations). The sample
// map is sourcePoint(W, pivot) + sourceShift. Each reference center lies in its
// own plane through pivot, but need not be the intersection itself.
struct TranslationState {
    Vec3 pivot;
    Vec3 sourceShift;
    std::array<Vec3, 3> referenceCenters{};
};

struct VolumeGrid {
    Vec3 center;
    std::array<std::uint32_t, 3> sizeXYZ{};
    std::array<double, 3> spacingMm{1, 1, 1};
    // Validated orthonormal world directions of the original volume's voxel axes.
    std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
};

namespace detail {
inline constexpr double Pi = 3.141592653589793238462643383279502884;

inline bool finite(Vec3 v) noexcept { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline constexpr std::size_t index(Plane plane) noexcept { return static_cast<std::size_t>(plane); }

struct Rotation {
    double w = 1;
    Vec3 vector{};

    static Rotation about(Vec3 unitAxis, double degrees) noexcept {
        const double halfAngle = std::remainder(degrees, 360.0) * (Pi / 360.0);
        return {std::cos(halfAngle), unitAxis * std::sin(halfAngle)};
    }

    [[nodiscard]] Rotation inverse() const noexcept { return {w, vector * -1}; }

    [[nodiscard]] Vec3 apply(Vec3 v) const noexcept {
        const Vec3 t = Cross(vector, v) * 2;
        return v + t * w + Cross(vector, t);
    }

    [[nodiscard]] Basis apply(Basis basis) const noexcept {
        return {apply(basis.u), apply(basis.v), apply(basis.normal)};
    }

    friend Rotation operator*(Rotation a, Rotation b) noexcept {
        const double w = a.w * b.w - Dot(a.vector, b.vector);
        const Vec3 v = b.vector * a.w + a.vector * b.w + Cross(a.vector, b.vector);
        const double length = std::sqrt(w * w + Dot(v, v));
        return {w / length, v * (1 / length)};
    }

    static Rotation fromEulerDegrees(Vec3 degrees) noexcept {
        return about({0, 0, 1}, degrees.z) * about({0, 1, 0}, degrees.y) * about({1, 0, 0}, degrees.x);
    }

    [[nodiscard]] Vec3 toEulerDegrees() const noexcept {
        const Vec3 x = apply(Vec3{1, 0, 0});
        const Vec3 y = apply(Vec3{0, 1, 0});
        const Vec3 z = apply(Vec3{0, 0, 1});
        const double cosY = std::hypot(x.x, x.y);
        const double ry = std::atan2(-x.z, cosY);
        const double rz = cosY > 1e-12 ? std::atan2(x.y, x.x) : 0;
        // Euler is only an export format. Close to a pole, extracting X and
        // Z independently from tiny entries can corrupt their well-defined
        // combination. Recover X - sign(Y)*Z from the large entries instead;
        // the approximation is quadratic in cosY. At the pole choose Z=0.
        const double rx = cosY > 1e-6 ? std::atan2(y.z, z.z) :
            std::remainder(std::atan2(-z.y, y.y) + std::copysign(1.0, ry) * rz, 2 * Pi);
        return Vec3{rx, ry, rz} * (180.0 / Pi);
    }
};
} // namespace detail

[[nodiscard]] inline std::optional<Vec2> ProjectedGridFrameSizeMm(
        const VolumeGrid& grid, detail::Rotation rotation, const Basis& frame) noexcept {
    if (!detail::finite(frame.u) || !detail::finite(frame.v)) return std::nullopt;
    Vec2 size{};
    for (std::size_t axis = 0; axis < grid.axes.size(); ++axis) {
        if (!grid.sizeXYZ[axis] || !std::isfinite(grid.spacingMm[axis]) ||
            !(grid.spacingMm[axis] > 0.0) || !detail::finite(grid.axes[axis])) return std::nullopt;
        const auto displayedAxis = rotation.apply(grid.axes[axis]);
        const double fullLength = grid.sizeXYZ[axis] * grid.spacingMm[axis];
        size.x += fullLength * std::abs(Dot(displayedAxis, frame.u));
        size.y += fullLength * std::abs(Dot(displayedAxis, frame.v));
    }
    return std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0.0 && size.y > 0.0
        ? std::optional<Vec2>{size} : std::nullopt;
}

// Use the source volume's stable oriented-grid bounds for the virtual-sphere
// radius. Keeping this mapping fixed across gestures lets a reverse drag undo
// a prior drag exactly, even when the body is non-cubic.
[[nodiscard]] inline std::optional<double> VolumeTrackballRadiusMm(
        const VolumeGrid& grid, detail::Rotation) noexcept {
    std::array<double, 3> halfExtent{};
    for (std::size_t axis = 0; axis < halfExtent.size(); ++axis) {
        if (grid.sizeXYZ[axis] == 0 || !std::isfinite(grid.spacingMm[axis]) ||
            !(grid.spacingMm[axis] > 0.0) || !detail::finite(grid.axes[axis])) return std::nullopt;
        halfExtent[axis] = 0.5 * (static_cast<double>(grid.sizeXYZ[axis]) - 1.0) * grid.spacingMm[axis];
    }

    Vec3 minimum{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::infinity()};
    Vec3 maximum{-minimum.x, -minimum.y, -minimum.z};
    for (unsigned corner = 0; corner < 8; ++corner) {
        Vec3 point{};
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double sign = (corner & (1u << axis)) ? 1.0 : -1.0;
            point = point + grid.axes[axis] * (sign * halfExtent[axis]);
        }
        if (!detail::finite(point)) return std::nullopt;
        minimum = {std::min(minimum.x, point.x), std::min(minimum.y, point.y), std::min(minimum.z, point.z)};
        maximum = {std::max(maximum.x, point.x), std::max(maximum.y, point.y), std::max(maximum.z, point.z)};
    }
    const Vec3 diagonal = maximum - minimum;
    const double radius = 0.5 * std::sqrt(Dot(diagonal, diagonal));
    return std::isfinite(radius) && radius > 0.0 ? std::optional<double>{radius} : std::nullopt;
}

struct TrackballAxes {
    Vec3 viewUp;
    Vec3 viewRight;
};

[[nodiscard]] inline TrackballAxes VolumeTrackballAxes(Plane active, Basis camera) noexcept {
    switch (active) {
    case Plane::XY: return {camera.v * -1.0, camera.u};
    case Plane::XZ: return {camera.v, camera.u};
    case Plane::YZ: return {camera.u * -1.0, camera.v};
    }
    return {};
}

[[nodiscard]] inline std::optional<double> VolumeTrackballProjectedRadiusMm(
        const VolumeGrid& grid, detail::Rotation rotation, Vec3 viewRight, Vec3 viewUp) noexcept {
    if (!detail::finite(viewRight) || !detail::finite(viewUp)) return std::nullopt;
    double halfWidth = 0.0;
    double halfHeight = 0.0;
    for (std::size_t axis = 0; axis < grid.axes.size(); ++axis) {
        if (grid.sizeXYZ[axis] == 0 || !std::isfinite(grid.spacingMm[axis]) ||
            !(grid.spacingMm[axis] > 0.0) || !detail::finite(grid.axes[axis])) return std::nullopt;
        const double halfLength = 0.5 * (static_cast<double>(grid.sizeXYZ[axis]) - 1.0) * grid.spacingMm[axis];
        const Vec3 displayedAxis = rotation.apply(grid.axes[axis]);
        halfWidth += std::abs(Dot(displayedAxis, viewRight)) * halfLength;
        halfHeight += std::abs(Dot(displayedAxis, viewUp)) * halfLength;
    }
    const double radius = std::hypot(halfWidth, halfHeight);
    return std::isfinite(radius) && radius > 0.0 ? std::optional<double>{radius} : std::nullopt;
}

// vtkInteractorStyleTrackballActor projects the actor center and a point one
// half actor-bound diagonal along view-right. Their display-space distance is
// the virtual sphere radius. The host supplies screen-plane physical
// coordinates (right, up) so display zoom cancels out when the pointer and
// radius use the same projection.
[[nodiscard]] inline std::optional<Vec2> VolumeTrackballPoint(
        Vec2 pointerScreenMm, Vec2 actorCenterScreenMm, double projectedRadiusMm) noexcept {
    if (!std::isfinite(pointerScreenMm.x) || !std::isfinite(pointerScreenMm.y) ||
        !std::isfinite(actorCenterScreenMm.x) || !std::isfinite(actorCenterScreenMm.y) ||
        !std::isfinite(projectedRadiusMm) || !(projectedRadiusMm > 0.0)) return std::nullopt;
    const Vec2 point{(pointerScreenMm.x - actorCenterScreenMm.x) / projectedRadiusMm,
                     (pointerScreenMm.y - actorCenterScreenMm.y) / projectedRadiusMm};
    if (!std::isfinite(point.x) || !std::isfinite(point.y)) return std::nullopt;
    return point;
}

// Match vtkInteractorStyleTrackballActor::Rotate for one mouse event. The
// screen point is relative to the projected actor center and normalized by
// the projected half-diagonal. Project points beyond the virtual sphere onto
// its boundary so drags near the viewport edge can still rotate the volume.
[[nodiscard]] inline std::optional<Vec2> VolumeTrackballRotationDegrees(
        Vec2 previous, Vec2 current) noexcept {
    const double previousRadiusSquared = previous.x * previous.x + previous.y * previous.y;
    const double currentRadiusSquared = current.x * current.x + current.y * current.y;
    if (!std::isfinite(previous.x) || !std::isfinite(previous.y) ||
        !std::isfinite(current.x) || !std::isfinite(current.y) ||
        previousRadiusSquared > 1.0 || currentRadiusSquared > 1.0)
        return std::nullopt;

    const double viewUpAngle = (std::asin(current.x) - std::asin(previous.x)) * (180.0 / detail::Pi);
    // VTK display Y increases upward, so right-axis angle is oldY - newY.
    const double viewRightAngle = (std::asin(previous.y) - std::asin(current.y)) * (180.0 / detail::Pi);
    if (!std::isfinite(viewUpAngle) || !std::isfinite(viewRightAngle)) return std::nullopt;
    return Vec2{viewUpAngle, viewRightAngle};
}

// Reconstructed volumes step the layer along their local Z axis. Other volume
// sources retain the old world-Z slider span. All three planes pass through P;
// their independently anchored image centers need not equal P.
[[nodiscard]] inline std::optional<Vec3> CommonPivot(
    const VolumeGrid& grid, Vec3 worldOffset, std::uint32_t layer, bool layerOnGridZ = false) noexcept {
    if (!detail::finite(grid.center) || !detail::finite(worldOffset) || layer >= grid.sizeXYZ[2])
        return std::nullopt;
    double halfSpanZ = 0;
    for (std::size_t i = 0; i < grid.sizeXYZ.size(); ++i) {
        if (grid.sizeXYZ[i] == 0 || !std::isfinite(grid.spacingMm[i]) || grid.spacingMm[i] <= 0 ||
            !detail::finite(grid.axes[i]))
            return std::nullopt;
        halfSpanZ += std::abs(grid.axes[i].z) * (0.5 * (grid.sizeXYZ[i] - 1)) * grid.spacingMm[i];
    }
    if (!std::isfinite(halfSpanZ)) return std::nullopt;
    Vec3 pivot = grid.center + worldOffset;
    if (layerOnGridZ) {
        pivot = pivot + grid.axes[2] * ((static_cast<double>(layer) -
            0.5 * (static_cast<double>(grid.sizeXYZ[2]) - 1.0)) * grid.spacingMm[2]);
    } else if (grid.sizeXYZ[2] > 1) {
        pivot.z += (2.0 * layer / (grid.sizeXYZ[2] - 1) - 1.0) * halfSpanZ;
    }
    return detail::finite(pivot) ? std::optional<Vec3>{pivot} : std::nullopt;
}

// Project the pivot into the original image. For VolumeSlice use its common
// spacing for both axes. Do not clamp: the crossing may be outside the image;
// apply the viewport's current fit/zoom and clip the drawn reference lines.
[[nodiscard]] inline std::optional<ImagePosition> PivotInImage(
    const Placement& placement, std::uint32_t width, std::uint32_t height,
    double spacingU, double spacingV) noexcept {
    if (!width || !height || !(spacingU > 0) || !(spacingV > 0) ||
        !std::isfinite(spacingU) || !std::isfinite(spacingV)) return std::nullopt;
    const Vec2 pixel{0.5 * (width - 1) + placement.pivotMm.x / spacingU,
                     0.5 * (height - 1) + placement.pivotMm.y / spacingV};
    if (!std::isfinite(pixel.x) || !std::isfinite(pixel.y)) return std::nullopt;
    return ImagePosition{pixel, {(pixel.x + 0.5) / width, (pixel.y + 0.5) / height}};
}

// Map plane-reference UV deltas (already transformed from top-down canvas UV)
// to world millimeters along the sampling raster's U and V axes.
[[nodiscard]] inline std::optional<Vec3> ReferenceMotionToWorld(
        const Basis& reference, Vec2 deltaReferenceUv, std::uint32_t width, std::uint32_t height,
        double spacingU, double spacingV) noexcept {
    if (!width || !height || !(spacingU > 0) || !(spacingV > 0) ||
        !std::isfinite(spacingU) || !std::isfinite(spacingV) ||
        !std::isfinite(deltaReferenceUv.x) || !std::isfinite(deltaReferenceUv.y)) return std::nullopt;
    const auto delta = reference.u * (deltaReferenceUv.x * width * spacingU) -
                       reference.v * (deltaReferenceUv.y * height * spacingV);
    return detail::finite(delta) ? std::optional<Vec3>{delta} : std::nullopt;
}

// Signed angle in whichever isotropic 2D coordinates the caller supplies.
// Positive is clockwise for screen (right, down); a caller using source rows
// must first account for the display flip. Reject zero/non-finite vectors.
[[nodiscard]] inline std::optional<double> ScreenAngleDegrees(Vec2 from, Vec2 to) noexcept {
    const double a = std::hypot(from.x, from.y);
    const double b = std::hypot(to.x, to.y);
    if (!(a > 0) || !(b > 0) || !std::isfinite(a) || !std::isfinite(b)) return std::nullopt;
    from = {from.x / a, from.y / a};
    to = {to.x / b, to.y / b};
    return std::atan2(from.x * to.y - from.y * to.x, from.x * to.x + from.y * to.y) * (180.0 / detail::Pi);
}

// Convert a clockwise screen angle (+Y down) to a right-handed rotation about
// the active MPR plane normal. XY preserves screen handedness; XZ and YZ are
// mirrored or transposed against their plane normals.
[[nodiscard]] inline std::optional<double> CrosshairRotationFromScreenAngle(
        Plane active, double screenAngleDegrees) noexcept {
    if (!std::isfinite(screenAngleDegrees)) return std::nullopt;
    return active == Plane::XY ? screenAngleDegrees : -screenAngleDegrees;
}

[[nodiscard]] inline std::optional<double> CrosshairRotationFromScreenDrag(
        Plane active, Vec2 fromScreen, Vec2 toScreen) noexcept {
    const auto angle = ScreenAngleDegrees(fromScreen, toScreen);
    return angle ? CrosshairRotationFromScreenAngle(active, *angle) : std::nullopt;
}

class Geometry {
public:
    using ObjectRotation = detail::Rotation;

    void setMode(Mode mode) noexcept { mode_ = mode; }
    [[nodiscard]] Mode mode() const noexcept { return mode_; }

    // Return both orientations to identity, retaining the selected tool. For
    // a unified reset the caller also resets TranslationState (zero shift and
    // reference drag offset) and recomputes P/centers at its reset layer.
    void reset() noexcept { reference_ = {}; object_ = {}; }

    // Optional bridge for an absolute common reference orientation. Crosshair
    // angle fields are per-panel readouts and do not use this setter.
    bool setReferenceEuler(Vec3 degrees) noexcept {
        if (!detail::finite(degrees)) return false;
        reference_.fill(detail::Rotation::fromEulerDegrees(degrees));
        return true;
    }

    void setReferenceRotation(ObjectRotation rotation) noexcept { reference_.fill(rotation); }

    bool rotateObjectInPlane(Plane active, double screenAngleDegrees) noexcept {
        const auto i = detail::index(active);
        if (i >= reference_.size() || mode_ != Mode::RotateVolume || !std::isfinite(screenAngleDegrees))
            return false;
        const auto angle = CrosshairRotationFromScreenAngle(active, screenAngleDegrees);
        if (!angle) return false;
        const Vec3 normal = reference_[i].apply(BaseBases[i].normal);
        object_ = detail::Rotation::about(normal, *angle) * object_;
        return true;
    }

    [[nodiscard]] static constexpr std::size_t inPlaneAngleIndex(Plane active) noexcept {
        return 2 - detail::index(active);
    }

    // Absolute forward object pose in fixed-world X -> Y -> Z degrees. This
    // is not the inverse sampling Euler triplet and does not alter references.
    // Suitable for precise entry in RotateVolume; replaces its accumulated pose.
    bool setObjectEuler(Vec3 degrees) noexcept {
        if (!detail::finite(degrees)) return false;
        object_ = detail::Rotation::fromEulerDegrees(degrees);
        return true;
    }

    // Equivalent canonical forward XYZ angles for numeric fields after a
    // drag. At poles the triplet is not unique. Do not feed it back on every
    // refresh or round the stored quaternion to the editor precision.
    [[nodiscard]] Vec3 objectEulerDegrees() const noexcept { return object_.toEulerDegrees(); }

    [[nodiscard]] ObjectRotation objectRotation() const noexcept { return object_; }
    void setObjectRotation(ObjectRotation rotation) noexcept { object_ = rotation; }

    // Crosshair: first is an angle about the active plane normal (e.g. from
    // ScreenAngleDegrees); second is unused. Volume: first/second are signed
    // amounts in the source-column/row convention, in degrees; map display
    // handedness in the caller. Keep sourceShift unchanged during rotation:
    // composing a rotation about P also rotates any existing body translation
    // in display world, rather than discarding it.
    bool drag(Plane active, double first, double second = 0) noexcept {
        const auto i = detail::index(active);
        if (i >= reference_.size() || !std::isfinite(first)) return false;
        const Basis camera = reference_[i].apply(BaseBases[i]);
        using detail::Rotation;
        if (mode_ == Mode::RotateCrosshair) {
            if (std::remainder(first, 360.0) == 0) return true;
            const auto delta = Rotation::about(camera.normal, first);
            for (std::size_t j = 0; j < reference_.size(); ++j)
                if (j != i) reference_[j] = delta * reference_[j];
            // Do not roll the active plane about its own normal: both its
            // pixel axes and its extraction must stay fixed during this drag.
            return true;
        }
        if (mode_ != Mode::RotateVolume || !std::isfinite(second)) return false;
        const double angle = std::hypot(first, second);
        if (!std::isfinite(angle)) return false;
        if (std::remainder(angle, 360.0) == 0) return true;
        const Vec3 axis = camera.u * (second / angle) - camera.v * (first / angle);
        object_ = Rotation::about(axis, angle) * object_;
        return true;
    }

    // Apply VTK's ordered pair of world-axis rotations for one trackball
    // event around the active view-up and view-right axes.
    bool dragTrackball(Plane active, double viewUpDegrees, double viewRightDegrees) noexcept {
        const auto i = detail::index(active);
        if (mode_ != Mode::RotateVolume || i >= reference_.size() ||
            !std::isfinite(viewUpDegrees) || !std::isfinite(viewRightDegrees)) return false;
        if (std::remainder(viewUpDegrees, 360.0) == 0.0 &&
            std::remainder(viewRightDegrees, 360.0) == 0.0) return true;
        const Basis camera = reference_[i].apply(BaseBases[i]);
        // These are the screen up/right axes after each canvas applies its
        // plane-specific display transform. The corresponding view-plane
        // normal is u×v for XY and -(u×v) for XZ/YZ.
        Vec3 viewUp{};
        Vec3 viewRight{};
        switch (active) {
        case Plane::XY:
            viewUp = camera.v * -1.0;
            viewRight = camera.u;
            break;
        case Plane::XZ:
            viewUp = camera.v;
            viewRight = camera.u;
            break;
        case Plane::YZ:
            viewUp = camera.u * -1.0;
            viewRight = camera.v;
            break;
        }
        const auto first = detail::Rotation::about(viewUp, viewUpDegrees);
        const auto second = detail::Rotation::about(viewRight, viewRightDegrees);
        // vtkInteractorStyleTrackballActor::Prop3DTransform uses
        // vtkTransform::PostMultiply. Each added transform is applied in
        // world space, so the right increment left-multiplies the up
        // increment, which left-multiplies the accumulated actor pose.
        object_ = second * first * object_;
        return true;
    }

    // Build an endpoint pose from vtkInteractorStyleTrackballActor's sphere
    // mapping. The difference from the press endpoint restores the exact
    // press pose when the pointer returns, regardless of event subdivision.
    [[nodiscard]] std::optional<ObjectRotation> trackballRotationBetween(
            Plane active, Vec2 from, Vec2 to) const noexcept {
        const auto i = detail::index(active);
        if (mode_ != Mode::RotateVolume || i >= reference_.size()) return std::nullopt;
        const auto insideSphere = [](Vec2 point) {
            const double radiusSquared = point.x * point.x + point.y * point.y;
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(radiusSquared);
        };
        if (!insideSphere(from) || !insideSphere(to)) return std::nullopt;

        const auto projectToSphere = [](Vec2 point) {
            const double radius = std::hypot(point.x, point.y);
            if (radius <= 1.0) return point;
            return Vec2{point.x / radius, point.y / radius};
        };
        from = projectToSphere(from);
        to = projectToSphere(to);

        const auto [viewUp, viewRight] = VolumeTrackballAxes(active, reference_[i].apply(BaseBases[i]));

        const auto orientationAt = [viewUp, viewRight](Vec2 point) {
            const double upDegrees = std::asin(point.x) * (180.0 / detail::Pi);
            const double rightDegrees = -std::asin(point.y) * (180.0 / detail::Pi);
            const auto up = detail::Rotation::about(viewUp, upDegrees);
            const auto right = detail::Rotation::about(viewRight, rightDegrees);
            return right * up;
        };
        return orientationAt(to) * orientationAt(from).inverse();
    }

    // If q is the displayed object's forward rotation around P, the source
    // lookup for a fixed display-world point W is P + inverse(q)*(W - P).
    [[nodiscard]] Vec3 sourcePoint(Vec3 displayPoint, Vec3 pivot) const noexcept {
        return pivot + object_.inverse().apply(displayPoint - pivot);
    }

    // Move the reference pivot without moving the object. For d = newP-oldP,
    // S'(W) = newP + R^-1(W-newP) + s' = S(W) if s' = s + R^-1 d - d.
    // Also use this when moving P via the layer slider or numeric offset.
    [[nodiscard]] Vec3 rebaseSourceShift(Vec3 sourceShift, Vec3 oldPivot, Vec3 newPivot) const noexcept {
        const Vec3 d = newPivot - oldPivot;
        return sourceShift + (object_.inverse().apply(d) - d);
    }

    // Translate anatomy with the pointer at fixed P. The new inverse map at
    // W is the old map at W-d, so store -R^-1 d, not -d, in source units.
    [[nodiscard]] Vec3 translateSourceShift(Vec3 sourceShift, Vec3 worldDelta) const noexcept {
        return sourceShift - object_.inverse().apply(worldDelta);
    }

    // Compute a total-drag candidate from the button-down state, mode and
    // rotations. Invoke on that Geometry snapshot or cancel the gesture when
    // any of them changes. The caller renders/commits atomically, and compares
    // against its last *rendered* state, not the press state (a drag can come
    // back to zero). Keep the active raster fixed in reference mode, and all
    // rasters fixed in body mode. No reframe or texture/voxel modification here.
    [[nodiscard]] std::optional<TranslationState> translateDrag(
        Plane active, const TranslationState& pressed, Vec3 worldDelta) const noexcept {
        const auto i = detail::index(active);
        if (i >= reference_.size() || !detail::finite(pressed.pivot) || !detail::finite(pressed.sourceShift) ||
            !detail::finite(worldDelta)) return std::nullopt;
        for (const Vec3 center : pressed.referenceCenters)
            if (!detail::finite(center)) return std::nullopt;
        const Vec3 activeNormal = reference_[i].apply(BaseBases[i].normal);
        const Vec3 tangent = worldDelta - activeNormal * Dot(worldDelta, activeNormal);
        TranslationState result = pressed;
        if (mode_ == Mode::RotateCrosshair) {
            result.pivot = pressed.pivot + tangent;
            const Vec3 move = result.pivot - pressed.pivot;
            result.sourceShift = rebaseSourceShift(pressed.sourceShift, pressed.pivot, result.pivot);
            for (std::size_t j = 0; j < reference_.size(); ++j) {
                if (j == i) continue; // The active reference center is bit-for-bit stable.
                const Vec3 normal = reference_[j].apply(BaseBases[j].normal);
                result.referenceCenters[j] = pressed.referenceCenters[j] + normal * Dot(move, normal);
            }
        } else if (mode_ == Mode::RotateVolume) {
            result.sourceShift = translateSourceShift(pressed.sourceShift, tangent);
        } else {
            return std::nullopt;
        }
        if (!detail::finite(result.pivot) || !detail::finite(result.sourceShift)) return std::nullopt;
        for (const Vec3 center : result.referenceCenters)
            if (!detail::finite(center)) return std::nullopt;
        return result;
    }

    // Pass rotationDegrees and place(...).samplingCenter - volumeCenter to the
    // existing SliceRequest; use sampling (not reference) for source bounds.
    // Keep width/height/spacing/centering of the active display fixed during a
    // crosshair drag if its anatomy is to remain pixel-for-pixel stable.
    [[nodiscard]] Frame frame(Plane plane) const {
        const auto i = detail::index(plane);
        const auto& view = reference_.at(i);
        const Basis reference = view.apply(BaseBases[i]);
        const auto source = object_.inverse() * view;
        Frame result{reference, source.apply(BaseBases[i]), source.toEulerDegrees(), {}};
        std::size_t slot = 0;
        for (std::size_t j = 0; j < Planes.size(); ++j) {
            if (j == i) continue;
            const Vec3 otherNormal = reference_[j].apply(BaseBases[j].normal);
            const Vec3 commonLine = Cross(reference.normal, otherNormal);
            const double u = Dot(commonLine, reference.u);
            const double v = Dot(commonLine, reference.v);
            const double length = std::hypot(u, v); // Nonzero: reference normals remain orthogonal.
            result.intersections[slot++] = {Planes[j], {u / length, v / length}};
        }
        return result;
    }

    // anchor is the pre-interaction image center in display world coordinates,
    // e.g. volumeCenter + common worldOffset, without the XY slider offset.
    // Do not feed the previous placement back in as the anchor per drag.
    // Move only along the normal to bring the plane through P; then apply the
    // same inverse object transform to the center and to the sampling basis.
    [[nodiscard]] Placement place(Plane plane, Vec3 pivot, Vec3 anchor) const {
        const Frame f = frame(plane);
        const Vec3 n = f.reference.normal;
        const Vec3 center = anchor + n * Dot(pivot - anchor, n);
        const Vec3 d = pivot - center;
        return {f, center, sourcePoint(center, pivot), {Dot(d, f.reference.u), Dot(d, f.reference.v)}};
    }

private:
    Mode mode_ = Mode::RotateCrosshair;
    // Separate plane orientations keep the active image fixed even when its
    // two intersection lines turn. Normals nevertheless remain a rigid triad.
    std::array<detail::Rotation, 3> reference_{};
    detail::Rotation object_{};
};

} // namespace vg::mpr::interaction
