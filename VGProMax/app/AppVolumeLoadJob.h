#pragma once

#include "AppProjectionInput.h"

#include <cstdint>
#include <memory>

namespace vg::app {

// One serialized Host-volume import. Call the control methods and poll from
// the owning UI thread; the worker never posts callbacks or results to Qt.
class AppVolumeLoadJob final {
public:
    using Token = std::uint64_t;
    enum class Format { Raw, Tiff };
    enum class Target { Volume, Projection };
    enum class Phase { Idle, Preflighting, AwaitingRetirement, Reading, Ready, Failed, Cancelled };

    struct Request {
        QString path;
        Format format = Format::Raw;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t depth = 0;
        RawScalarType type = RawScalarType::UInt16;
        bool sourceBigEndian = false;
        std::uint64_t headerOffset = 0;
        std::uint64_t frameOffset = 0;
        double spacingX = 1.0;
        double spacingY = 1.0;
        double spacingZ = 1.0;
        Target target = Target::Volume;
    };

    struct Snapshot {
        Token token = 0;
        Phase phase = Phase::Idle;
        std::uint64_t volumeBytes = 0;
        std::uint64_t completed = 0;
        std::uint64_t total = 0;
        QString error;
    };

    AppVolumeLoadJob();
    ~AppVolumeLoadJob() noexcept;
    AppVolumeLoadJob(const AppVolumeLoadJob&) = delete;
    AppVolumeLoadJob& operator=(const AppVolumeLoadJob&) = delete;

    // 0 means rejected. Starts metadata-only work; Ready must be drained or
    // cancelled before starting another job. A new token invalidates old polls.
    Token start(Request request, QString* error = nullptr);
    Snapshot snapshot() const;

    // Call only after releasing old volume owners (slice handle first, then
    // Host storage, including any in-flight 3D readers). Opens the read gate.
    bool confirmRetired(Token token, QString* error = nullptr);

    // Transfers the new volume once, to an empty destination, without copying
    // bytes. Until this or cancel, Ready owns the only job result.
    bool takeResult(Token token, RawVolumeData* emptyDestination, QString* error = nullptr);
    bool takeProjectionResult(Token token, AppProjectionInput::Owner* emptyDestination,
                              QString* error = nullptr);

    // Synchronous barriers: request cancellation, join and discard any result.
    // An in-progress OS read may have to return before cancellation finishes.
    bool cancel(Token token) noexcept;
    void cancelAndWait() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vg::app
