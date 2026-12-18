#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define BALL_DETECTION_EXTERN_C extern "C"
#else
#define BALL_DETECTION_EXTERN_C extern
#endif

#if defined(_WIN32)
#define BALL_DETECTION_CALL __stdcall
#if defined(BALL_DETECTION_EXPORTS)
#define BALL_DETECTION_API BALL_DETECTION_EXTERN_C __declspec(dllexport)
#else
#define BALL_DETECTION_API BALL_DETECTION_EXTERN_C __declspec(dllimport)
#endif
#else
#define BALL_DETECTION_CALL
#define BALL_DETECTION_API BALL_DETECTION_EXTERN_C __attribute__((visibility("default")))
#endif

typedef enum BallDetectionStatus {
    BALL_DETECTION_SUCCESS = 0,
    BALL_DETECTION_INVALID_ARGUMENT = 1,
    BALL_DETECTION_BUFFER_TOO_SMALL = 2,
    BALL_DETECTION_INTERNAL_ERROR = 3,
    BALL_DETECTION_CANCELLED = 4,
    BALL_DETECTION_OUT_OF_MEMORY = 5
} BallDetectionStatus;

#pragma pack(push, 8)
typedef struct BallDetectionOptions {
    uint32_t roiLeft;
    uint32_t roiTop;
    uint32_t roiWidth;
    uint32_t roiHeight;
    double minimumRadiusPx;
    double maximumRadiusPx;
    double maximumEdgeFitRmsPx;
    uint32_t maximumCandidates;
} BallDetectionOptions;

typedef struct BallDetectionCandidate {
    double x;
    double y;
    double radius;
    double score;
    double edgeRmsPx;
    double edgeCoverage;
    int32_t edgeRefined;
} BallDetectionCandidate;
#pragma pack(pop)

typedef int32_t(BALL_DETECTION_CALL* BallDetectionCancelCallback)(void* userContext);
typedef void(BALL_DETECTION_CALL* BallDetectionProgressCallback)(float progress, void* userContext);

/* Synchronously detects circular edges in a borrowed, native-endian UInt16
 * frame. Pixels are tightly packed, with columns changing fastest. The source
 * must contain at least width*height elements and remain readable and unchanged
 * until this call returns. Dimensions and the selected ROI must each be at
 * least 3 pixels. The library retains no source or callback pointers.
 *
 * NULL options selects radii 55..110 px, edge RMS limit 3.5 px and at most 32
 * candidates. A zero ROI extent uses the remaining width/height after its
 * origin. Supplied radii and RMS must be finite and positive, maximum radius
 * must exceed minimum radius, and maximumCandidates must be positive.
 *
 * Candidate coordinates are zero-based source pixel-center coordinates,
 * including the ROI offset. score is an uncalibrated quality value. edgeRmsPx
 * and edgeCoverage describe the accepted fitted edge. edgeRefined is 0 or 1.
 *
 * Caller-owned candidates are written only on SUCCESS. On BUFFER_TOO_SMALL,
 * outCandidateCount receives the required capacity and candidates stay intact.
 * NULL candidates with zero capacity is a capacity query. Other failures set
 * outCandidateCount to zero. On SUCCESS it receives the number written.
 *
 * Callbacks are optional and run synchronously on the calling thread. Progress
 * is monotonic in [0,1]. A nonzero cancellation result cancels the entire call.
 * Callbacks must return normally. Calls can run concurrently with independent
 * buffers and user contexts. No global callback or last-error state is used.
 *
 * errorMessage is optional with zero capacity. A non-NULL buffer with positive
 * capacity receives NUL-terminated UTF-8 text, truncated to fit. Success clears
 * it. All descriptors, source and output buffers must be valid and disjoint.
 * The function contains C++ exceptions within the DLL boundary. */
BALL_DETECTION_API BallDetectionStatus BALL_DETECTION_CALL BallDetection_DetectUInt16(
    const uint16_t* pixels,
    size_t pixelCount,
    uint32_t width,
    uint32_t height,
    const BallDetectionOptions* options,
    BallDetectionCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity);
