#pragma once

#include <QByteArray>
#include <QString>

#include "CudaVolume.h"
#include "../../VolumeSlice/include/SliceApi.h"
#include "../imaging/ScalarType.h"

#include <optional>

struct RawVolumeData;

namespace vg::app {

class AppSliceSession final {
public:
    AppSliceSession() = default;
    ~AppSliceSession() noexcept;

    AppSliceSession(const AppSliceSession&) = delete;
    AppSliceSession& operator=(const AppSliceSession&) = delete;
    AppSliceSession(AppSliceSession&& other) noexcept;
    AppSliceSession& operator=(AppSliceSession&& other) noexcept;

    // Host storage is shared read-only. Non-owning storage is copied at install.
    // A failed install preserves the previous session.
    bool install(const RawVolumeData& volume, QString* error = nullptr);
    // Prefer CUDA for imported data. Keep the Host source available for fallback.
    bool installImported(const RawVolumeData& volume, QString* error = nullptr);
    // Bind the real CUDA source; failure never installs a Host substitute.
    bool install(const CudaVolume& volume, QString* error = nullptr);
    // Bind a shared, mapped system-memory volume without copying its voxels.
    bool installSharedHost(const CudaVolume& volume, QString* error = nullptr);
    // Serialize calls to a session. Extraction may switch an imported volume's backend.
    bool extract(const ::SliceRequest& request, vg::imaging::SliceBuffer* output,
                 QString* error = nullptr) const;
    bool hasVolume() const noexcept { return handle_ || hostInfo_.source.host.data; }
    std::optional<SliceBackend> selectedBackend() const noexcept {
        return handle_ ? std::optional{backend_} : std::nullopt;
    }
    std::optional<SliceBackend> attemptedBackend() const noexcept {
        return handle_ || hostInfo_.source.host.data ? std::optional{backend_} : std::nullopt;
    }
    const QString& fallbackReason() const noexcept { return fallbackReason_; }
    void clear() noexcept;
    void swap(AppSliceSession& other) noexcept;

private:
    bool installHost(const RawVolumeData& volume, SliceBackend firstBackend, QString* error);
    bool createHostHandle(QString* error) const;
    void switchBackend(SliceBackend next, SliceStatus reason) const;

    QByteArray bytes_;
    CudaVolume cudaVolume_;
    const void* sharedHostData_ = nullptr;
    SliceCreateInfo hostInfo_{};
    mutable SliceHandle* handle_ = nullptr;
    mutable SliceBackend backend_ = SLICE_BACKEND_CPU;
    mutable QString fallbackReason_;
};

} // namespace vg::app
