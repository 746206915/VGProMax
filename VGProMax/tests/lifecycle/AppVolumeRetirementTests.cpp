#include "../../app/AppVolumeLoadJob.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <tiffio.h>

#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using Job = vg::app::AppVolumeLoadJob;
using Phase = Job::Phase;
using namespace std::chrono_literals;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

Job::Snapshot waitFor(Job& job, Job::Token token, Phase phase) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    for (;;) {
        auto state = job.snapshot();
        CHECK(state.token == token);
        if (state.phase == phase) return state;
        if (state.phase == Phase::Failed || state.phase == Phase::Cancelled || state.phase == Phase::Ready ||
            std::chrono::steady_clock::now() >= deadline) {
            std::cerr << "token=" << token << " expected phase=" << static_cast<int>(phase)
                      << " observed=" << static_cast<int>(state.phase) << ' ' << state.error.toStdString() << '\n';
            throw std::runtime_error("unexpected import state");
        }
        std::this_thread::sleep_for(1ms);
    }
}

void writeRaw(const QString& path, const QByteArray& payload) {
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    CHECK(file.write(payload) == payload.size());
    CHECK(file.flush());
}

void writeTiff(const QString& path, const QByteArray& payload, std::uint32_t width) {
    CHECK(payload.size() == width);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> file(TIFFOpenW(path.toStdWString().c_str(), "w"), TIFFClose);
    CHECK(file);
    CHECK(TIFFSetField(file.get(), TIFFTAG_IMAGEWIDTH, width));
    CHECK(TIFFSetField(file.get(), TIFFTAG_IMAGELENGTH, 1u));
    CHECK(TIFFSetField(file.get(), TIFFTAG_BITSPERSAMPLE, 8));
    CHECK(TIFFSetField(file.get(), TIFFTAG_SAMPLESPERPIXEL, 1));
    CHECK(TIFFSetField(file.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK));
    CHECK(TIFFSetField(file.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG));
    CHECK(TIFFSetField(file.get(), TIFFTAG_ROWSPERSTRIP, 1u));
    auto row = payload;
    CHECK(TIFFWriteScanline(file.get(), row.data(), 0, 0) == 1);
    CHECK(TIFFWriteDirectory(file.get()) == 1);
}

void writeFixture(const Job::Request& request, const QByteArray& payload) {
    if (request.format == Job::Format::Tiff) writeTiff(request.path, payload, request.width);
    else writeRaw(request.path, payload);
}

void checkGate(Job& job, Job::Token token) {
    const auto state = waitFor(job, token, Phase::AwaitingRetirement);
    CHECK(state.volumeBytes == 4 && state.completed == 0 && state.total == 0);
}

void testGenerations(const Job::Request& request) {
    Job job;
    QString error;
    RawVolumeData destination;

    const auto bad = job.start(request);
    CHECK(bad != 0);
    CHECK(!waitFor(job, bad, Phase::Failed).error.isEmpty());
    CHECK(!job.confirmRetired(bad, &error) && !error.isEmpty());
    CHECK(!job.takeResult(bad, &destination) && destination.bytes.isEmpty());

    writeFixture(request, "1111");
    const auto cancelled = job.start(request);
    CHECK(cancelled > bad);
    checkGate(job, cancelled);
    CHECK(job.cancel(cancelled) && job.snapshot().phase == Phase::Cancelled);
    CHECK(!job.confirmRetired(cancelled));

    const auto token = job.start(request);
    CHECK(token > cancelled);
    checkGate(job, token);
    CHECK(!job.confirmRetired(cancelled));
    CHECK(!job.cancel(cancelled));
    CHECK(!job.takeResult(token, &destination) && destination.bytes.isEmpty());
    CHECK(!job.start(request, &error) && !error.isEmpty());

    // Change only the payload after probe (same metadata). A worker that
    // decoded/cached the first generation will not return these new bytes.
    const QByteArray newBytes = QByteArray::fromHex("00fe7f91");
    writeFixture(request, newBytes);
    checkGate(job, token);
    CHECK(job.confirmRetired(token, &error) && error.isEmpty());
    CHECK(!job.confirmRetired(token));
    const auto ready = waitFor(job, token, Phase::Ready);
    CHECK(ready.completed == 4 && ready.total == 4);
    CHECK(!job.start(request));
    CHECK(!job.takeResult(cancelled, &destination));
    CHECK(!job.takeResult(token, nullptr));
    destination.bytes = "incumbent";
    CHECK(!job.takeResult(token, &destination) && destination.bytes == "incumbent");
    destination = {};
    CHECK(job.takeResult(token, &destination));
    CHECK(destination.bytes == newBytes && destination.bytes.capacity() > 0);
    CHECK(destination.width == 4 && destination.height == 1 && destination.depth == 1);
    CHECK(destination.spacingX == 1.5 && destination.spacingY == 2.5 && destination.spacingZ == 3.5);
    CHECK(destination.type == RawScalarType::UInt8 && destination.sourcePath == request.path);
    CHECK(job.snapshot().phase == Phase::Idle);
    RawVolumeData second;
    CHECK(!job.takeResult(token, &second) && second.bytes.isEmpty());

    const auto lost = job.start(request);
    CHECK(lost > token);
    checkGate(job, lost);
    if (request.format == Job::Format::Tiff) {
        // Valid TIFF, different metadata: the post-ack reader must reject it.
        writeTiff(request.path, "12345", 5);
    } else {
        writeRaw(request.path, "x");
    }
    checkGate(job, lost);
    CHECK(job.confirmRetired(lost));
    CHECK(!waitFor(job, lost, Phase::Failed).error.isEmpty());
    CHECK(!job.takeResult(lost, &second) && second.bytes.isEmpty());

    writeFixture(request, "2222");
    const auto abandoned = job.start(request);
    CHECK(abandoned > lost);
    checkGate(job, abandoned);
    CHECK(job.confirmRetired(abandoned));
    waitFor(job, abandoned, Phase::Ready);
    CHECK(job.cancel(abandoned));
    CHECK(!job.takeResult(abandoned, &second) && second.bytes.isEmpty());
    CHECK(destination.bytes == newBytes); // A later job cannot mutate a taken result.

    const auto closing = job.start(request);
    CHECK(closing > abandoned);
    checkGate(job, closing);
    // Destructor must wake and join the awaiting worker without a confirmation.
}
} // namespace

int main(int argc, char** argv) {
    const QCoreApplication app(argc, argv);
    try {
        const QTemporaryDir data;
        CHECK(data.isValid());
        Job::Request request;
        request.path = data.filePath("volume.raw");
        request.width = 4;
        request.height = request.depth = 1;
        request.type = RawScalarType::UInt8;
        request.spacingX = 1.5;
        request.spacingY = 2.5;
        request.spacingZ = 3.5;
        testGenerations(request);
        std::cout << "PASS RAW retire gate, token isolation, one take, failures, cancel and close\n";
        request.path = data.filePath("volume.tif");
        request.format = Job::Format::Tiff;
        testGenerations(request);
        std::cout << "PASS TIFF retire gate, token isolation, one take, failures, cancel and close\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "AppVolumeRetirementTests: " << exception.what() << '\n';
        return 1;
    }
}
