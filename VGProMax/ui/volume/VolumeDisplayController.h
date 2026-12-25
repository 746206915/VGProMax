#pragma once

#include "../../app/AppSliceSession.h"
#include "../../imaging/RawData.h"
#include "../mpr/MprWorkspaceController.h"

#include <QObject>

#include <cstdint>
#include <functional>
#include <optional>
#include <atomic>
#include <QString>

class QLabel;
class QWidget;
class Volume3DCanvas;

namespace vg::ui {

class GrayscaleWindowController;

class VolumeDisplayController final : public QObject {
public:
    VolumeDisplayController(Volume3DCanvas& canvas3D, QWidget& surface3D, QLabel& unavailable3D,
                            QLabel& volumeInfo, GrayscaleWindowController& grayWindow);

    const app::AppSliceSession& sliceSession() const noexcept { return sliceSession_; }
    std::optional<app::VolumeGeometry> currentGeometry() const;
    bool hasHostVolume() const noexcept;
    bool hasVolumeLease() const noexcept;
    QString sourceDirectory() const;
    // Called on the saving thread. The caller prevents volume retirement
    // until this returns. An empty error on failure indicates cancellation.
    bool saveVolume(const QString& path, QString& error, const std::atomic_bool& cancelled,
                    std::function<void(std::uint64_t, std::uint64_t)> progress) const;
    RawScalarType volumeScalarType() const noexcept {
        const auto* cuda = cudaVolume_.view();
        return cuda ? cuda->scalarType : hostVolume_.type;
    }

    bool installHost(RawVolumeData candidate, MprWorkspaceController& mpr, QString& error,
                     const MprWorkspaceController::ReferenceSnapshot* reference = nullptr,
                     std::optional<MprWorkspaceController::BodyRotation> gridRotation = {});
    bool installImported(RawVolumeData candidate, MprWorkspaceController& mpr, QString& error);
    bool installCuda(app::CudaVolume candidate, MprWorkspaceController& mpr, QString& error,
                     const MprWorkspaceController::ReferenceSnapshot* reference,
                     MprWorkspaceController::BodyRotation gridRotation);
    app::SharedVolumeOutput createSharedOutput(std::uint64_t byteLength, QString& error);
    bool retire(MprWorkspaceController& mpr, QString& error);

    void stopForShutdown() noexcept;
    // Destroy the slice handle before window teardown. The controller keeps
    // its CUDA lease until after the native Vulkan windows are destroyed.
    void clearSliceSession() noexcept;

private:
    enum class HostVolumeSource { Imported, Reconstructed };

    bool installHostVolume(RawVolumeData candidate, MprWorkspaceController& mpr, QString& error,
                           HostVolumeSource source, const MprWorkspaceController::ReferenceSnapshot* reference,
                           std::optional<MprWorkspaceController::BodyRotation> gridRotation);
    // Imported UInt16/Float32 volumes go through one CUDA/Vulkan shared buffer
    // shared by MPR slicing and the 3D view (single VRAM copy). False => fall
    // back to the Host path without committing any state.
    bool tryInstallImportedShared(RawVolumeData& candidate, MprWorkspaceController& mpr, QString& error);
    void installCuda3D(std::uint64_t revision, float low, float high, int retries);

    Volume3DCanvas& canvas3D_;
    QWidget& surface3D_;
    QLabel& unavailable3D_;
    QLabel& volumeInfo_;
    GrayscaleWindowController& grayWindow_;
    RawVolumeData hostVolume_;
    QString sourcePath_;
    app::CudaVolume cudaVolume_;
    app::AppSliceSession sliceSession_;
    std::uint64_t cudaVolumeRevision_ = 0;
    bool shuttingDown_ = false;
};

} // namespace vg::ui
