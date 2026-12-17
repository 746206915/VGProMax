#pragma once

#include "../../mpr/MprCore.h"
#include "../../mpr/MprInteractionGeometry.h"
#include "../../app/CudaVolume.h"
#include "../reconstruction/ReconstructionRoiGeometry.h"

#include <QByteArray>
#include <QColor>
#include <QMutex>
#include <QPointF>
#include <QSize>
#include <QVulkanInstance>
#include <QVulkanWindow>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>

class Volume3DCanvasRenderer;
class QEvent;
class QMouseEvent;
class QTimer;
class QWheelEvent;

// Shares immutable volume storage. Borrowed bytes and views require a snapshot that
// stays alive and is neither reassigned nor moved from while in use.
class Volume3DSnapshot final {
public:
    Volume3DSnapshot() = default;
    Volume3DSnapshot(const Volume3DSnapshot&) = default;
    Volume3DSnapshot(Volume3DSnapshot&&) noexcept = default;
    Volume3DSnapshot& operator=(Volume3DSnapshot other) noexcept;

    bool hasVolume() const noexcept { return !bytes_.isEmpty(); }
    std::span<const std::uint8_t> bytes() const & noexcept;
    std::span<const std::uint8_t> bytes() const && = delete;
    // Returns a default VolumeView when the snapshot is empty.
    vg::mpr::VolumeView view() const & noexcept;
    vg::mpr::VolumeView view() const && = delete;

private:
    friend class Volume3DCanvas;

    struct ReadLease {};
    // The lease outlives bytes_, including when a snapshot is reassigned.
    std::shared_ptr<const ReadLease> readLease_;
    QByteArray bytes_;
    vg::mpr::VolumeView metadata_{};
};

class Volume3DCanvas final : public QVulkanWindow {
public:
    friend class Volume3DCanvasRenderer;
    struct MprGesture {
        bool rotation = false;
        vg::mpr::interaction::detail::Rotation rotationDelta{};
        vg::mpr::interaction::Vec3 translationMm{};
    };
    using MprGestureHandler = std::function<bool(const MprGesture&)>;
    enum class DeviceVolumeStatus {
        Installed, WrongAdapter, NotReady, Unsupported, InvalidVolume,
        Busy, OutOfMemory, Cancelled, TransferFailed
    };

    // Create and destroy the window on the GUI thread. The caller keeps the
    // Vulkan instance alive until the window has been destroyed.
    explicit Volume3DCanvas(QVulkanInstance* instance,
                            QColor background = QColor(12, 15, 18));
    ~Volume3DCanvas() override;

    // Host setters and accessors may be called from any thread while the window is alive.
    // The input buffer must stay valid and unchanged for the duration of setVolume.
    // A valid native-endian, X-fastest volume is copied into CPU storage.
    // Invalid input (including empty data) or CPU allocation failure preserves the current volume.
    // The window thread uploads a normalized floating-point 3D image.
    // Float16 volumes use R16_SFLOAT. CUDA UInt16 volumes use R16_UNORM through
    // CUDA/Vulkan interop. Device limits or GPU upload failures are logged.
    // The CPU snapshot remains available and the window shows its background.
    bool setVolume(const vg::mpr::VolumeView& volume);

    // The view must match the packed byte array's address and size. Shares owning
    // storage without copying pixels (copies only if the array wraps raw data).
    // Do not write through raw pointers into a published array.
    bool setVolume(const vg::mpr::VolumeView& volume, const QByteArray& ownedBytes);

    // GUI thread, before first exposure. Pins only this window to the matching
    // CUDA adapter. In an already initialized window the adapter cannot change.
    [[nodiscard]] bool configureCudaDevice(int deviceOrdinal);
    // Configure a Vulkan BDA-capable device for ordinary Host-volume rendering
    // when no matching CUDA adapter is available.
    [[nodiscard]] bool configureHostRenderingDevice();

    // GUI thread, after this window's Vulkan device is ready and the previous
    // volume retired. On success the sampled image is ready; the borrowed source
    // token is also kept for recreation of this window's Vulkan resources.
    // Mismatch/unsupported never copies to Host or another device.
    [[nodiscard]] DeviceVolumeStatus setDeviceVolume(const vg::app::CudaVolume& volume,
        float displayLow, float displayHigh, std::stop_token stop = {});

    // Allocate the canonical reconstruction buffer before starting FDK.
    // The device-local allocation is preferred; registered system memory is
    // attempted only when Vulkan/CUDA cannot share a device-local allocation.
    [[nodiscard]] vg::app::SharedVolumeOutput createSharedOutput(std::uint64_t byteLength);

    void setDisplayPose(std::optional<vg::reconstruction_roi::VolumePose> pose, bool showReconstructionRoi = false);
    void setDisplayGeometry(std::optional<vg::reconstruction_roi::VolumePose> anatomyPose,
                            std::optional<vg::reconstruction_roi::VolumePose> roiPose,
                            bool showReconstructionRoi);
    void setMprGestureHandler(MprGestureHandler handler);

    // GUI thread only. Stop old volume producers before calling. True means all
    // canvas references and Vulkan allocations for the old volume are released
    // on return, even when hidden. Wrong-thread/reentrant calls, live snapshots,
    // or an unsuccessful GPU wait return false. The caller releases its other
    // old-volume owners before loading. Setters cannot publish during retirement.
    [[nodiscard]] bool retireVolume();
    void setVulkanFailureHandler(std::function<void(const QString&)> handler);

    // Legacy clear drops the canvas host reference and schedules a renderer update.
    void clearVolume();
    bool hasVolume() const;

    // Returns a consistent snapshot that shares the CPU storage and can outlive
    // the window. CUDA volumes have no Host snapshot. Release snapshots before
    // retiring a volume. No new snapshots are issued during retirement.
    Volume3DSnapshot volumeSnapshot() const;

    QColor backgroundColor() const { return background_; }

private:
    friend class Volume3DCanvasRenderer;

    struct DeviceState {
        vg::app::CudaVolume source;
        float displayLow = 0.0f;
        float displayHigh = 1.0f;
    };
    struct VolumeState {
        Volume3DSnapshot snapshot;
        DeviceState device;
        std::uint64_t revision = 0;
    };
    struct DisplayState {
        std::optional<vg::reconstruction_roi::VolumePose> pose;
        std::optional<vg::reconstruction_roi::VolumePose> roiPose;
        bool showReconstructionRoi = false;
    };
    struct InteractionState {
        vg::mpr::interaction::detail::Rotation rotation{};
        vg::mpr::interaction::Vec2 pan{};
        double zoom = 1.0;
        float renderScale = 1.0f;
        float sampleQuality = 1.0f;
        bool dragging = false;
        bool active = false;
    };
    QVulkanWindowRenderer* createRenderer() override;
    bool event(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool storeVolume(const vg::mpr::VolumeView& volume, const QByteArray* ownedBytes);
    VolumeState volumeState() const;
    DisplayState displayState(std::optional<std::uint64_t> revision) const;
    InteractionState interactionState() const;
    bool updateInteractionDrag(QPointF position);
    void endInteractionDrag(QPointF position, bool canceled);
    void scheduleInteractionDragCancel();
    void resetInteractionStateLocked() noexcept;
    void resetInteractionLocked() noexcept;

    QColor background_;
    mutable QMutex volumeMutex_;
    const std::shared_ptr<const Volume3DSnapshot::ReadLease> snapshotLease_ =
        std::make_shared<const Volume3DSnapshot::ReadLease>();
    VolumeState volume_;
    DisplayState display_;
    vg::mpr::interaction::detail::Rotation interactionRotation_{};
    vg::mpr::interaction::Vec2 interactionPan_{};
    double interactionZoom_ = 1.0;
    vg::mpr::interaction::Vec2 interactionBaseProjection_{};
    vg::mpr::interaction::Vec2 interactionBaseCameraCenter_{};
    vg::mpr::interaction::Vec2 interactionProjectedHalfSpan_{};
    double interactionTrackballRadiusUnits_ = 0.0;
    double interactionUnitMm_ = 0.0;
    bool interactionViewValid_ = false;
    bool interactionActive_ = false;
    bool interactionDragging_ = false;
    std::uint64_t interactionViewGeneration_ = 0;
    bool volumeChangeInProgress_ = false; // protected by volumeMutex_
    Volume3DCanvasRenderer* renderer_ = nullptr; // owned by QVulkanWindow, GUI thread only
    std::function<void(const QString&)> vulkanFailureHandler_;
    int cudaDeviceOrdinal_ = -1;
    VkPhysicalDeviceBufferDeviceAddressFeatures enabledBufferAddressFeatures_{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    VkPhysicalDeviceBufferDeviceAddressFeatures bufferAddressFeatures_{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT externalHostProperties_{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    bool memoryBudgetEnabled_ = false;
    bool externalHostMemoryEnabled_ = false;
#endif

    Qt::MouseButton interactionDragButton_ = Qt::NoButton;
    Qt::MouseButton interactionDragSourceButton_ = Qt::NoButton;
    QPointF interactionDragPosition_;
    QPointF interactionDragPressedPosition_;
    QSize interactionDragSize_;
    QSize interactionDragFramebufferSize_;
    QPointF interactionDragProjectedCenter_;
    double interactionDragTrackballRadiusPixels_ = 0.0;
    vg::mpr::interaction::Vec2 interactionDragPressedTrackball_{};
    vg::mpr::interaction::Vec2 interactionDragPressedPan_{};
    vg::mpr::interaction::Vec2 interactionDragProjection_{};
    vg::mpr::interaction::Vec2 interactionDragBaseCameraCenter_{};
    vg::mpr::interaction::Vec2 interactionDragProjectedHalfSpan_{};
    vg::mpr::interaction::detail::Rotation interactionDragPressedRotation_{};
    double interactionDragUnitMm_ = 0.0;
    std::uint64_t interactionDragVolumeRevision_ = 0;
    std::uint64_t interactionDragViewGeneration_ = 0;
    bool interactionMouseGrabbed_ = false;
    QTimer* interactionQualityTimer_ = nullptr;
    MprGestureHandler mprGestureHandler_;
};
