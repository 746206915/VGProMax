#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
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

// Convert a top-down viewport drag to the two source-plane rotation
// components used by Geometry::drag. YZ displays source V to the right and
// source U downward, so its components must be transposed with their signs.
[[nodiscard]] inline constexpr Vec2 VolumeRotationComponentsFromScreenDelta(
    Plane plane, Vec2 topDownDelta) noexcept {
    switch (plane) {
    case Plane::XY:
    case Plane::XZ: return {-topDownDelta.x, topDownDelta.y};
    case Plane::YZ: return {-topDownDelta.y, -topDownDelta.x};
    }
    return {};
}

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

// Match the old axial slider's world-Z displacement. All three interactive
// planes pass through this P; their independently anchored image centers need
// not equal P. Recompute on offset/layer changes, not on drag. Spacing and axes
// are used in physical mm, never voxel indices.
[[nodiscard]] inline std::optional<Vec3> CommonPivot(
    const VolumeGrid& grid, Vec3 worldOffset, std::uint32_t layer) noexcept {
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
    if (grid.sizeXYZ[2] > 1)
        pivot.z += (2.0 * layer / (grid.sizeXYZ[2] - 1) - 1.0) * halfSpanZ;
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

// Convert the total top-down display UV displacement since button-down to a
// physical tangent vector. Freeze the raster, pitch, reference basis and
// canvas-to-display-UV transform at button-down; do not use a live transform
// after pan, zoom or reslice. The MPR shader samples (u, 1-v), so a positive
// display Y displacement is a *negative* source-row displacement. UV is not
// clamped; use actual texture size/pitch, not detector or volume voxel pitch.
[[nodiscard]] inline std::optional<Vec3> DisplayMotionToWorld(
    const Basis& reference, Vec2 deltaDisplayUv, std::uint32_t width, std::uint32_t height,
    double spacingU, double spacingV) noexcept {
    if (!width || !height || !(spacingU > 0) || !(spacingV > 0) ||
        !std::isfinite(spacingU) || !std::isfinite(spacingV) ||
        !std::isfinite(deltaDisplayUv.x) || !std::isfinite(deltaDisplayUv.y)) return std::nullopt;
    const auto delta = reference.u * (deltaDisplayUv.x * width * spacingU) -
                       reference.v * (deltaDisplayUv.y * height * spacingV);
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

class Geometry {
public:
    using ObjectRotation = detail::Rotation;

    void setMode(Mode mode) noexcept { mode_ = mode; }
    [[nodiscard]] Mode mode() const noexcept { return mode_; }

    // Return both orientations to identity, retaining the selected tool. For
    // a unified reset the caller also resets TranslationState (zero shift and
    // reference drag offset) and recomputes P/centers at its reset layer.
    void reset() noexcept { reference_ = {}; object_ = {}; }

    // Optional bridge for an absolute set of manual angle fields. Sets a
    // common reference orientation, replacing prior crosshair drags/rolls;
    // does not bake those angles into the volume or erase its object pose.
    bool setReferenceEuler(Vec3 degrees) noexcept {
        if (!detail::finite(degrees)) return false;
        reference_.fill(detail::Rotation::fromEulerDegrees(degrees));
        return true;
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
    // Separate roll per plane keeps the active view fixed even when its two
    // intersection lines turn. Normals nevertheless remain a rigid triad.
    std::array<detail::Rotation, 3> reference_{};
    detail::Rotation object_{};
};

} // namespace vg::mpr::interaction
