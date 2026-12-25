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
    BALL_DETECTION_OUT_OF_MEMORY = 5,
    BALL_DETECTION_MODEL_UNAVAILABLE = 6,
    BALL_DETECTION_INFERENCE_FAILED = 7
} BallDetectionStatus;

typedef enum BallDetectionCandidateStatus {
    BALL_DETECTION_CANDIDATE_VALID = 0,
    BALL_DETECTION_CANDIDATE_LOW_CONFIDENCE = 1,
    BALL_DETECTION_CANDIDATE_TRUNCATED = 2
} BallDetectionCandidateStatus;

#pragma pack(push, 8)
typedef struct BallDetectionForestCandidate {
    double x;
    double y;
    double radius;
    double quality;
    int32_t status;
    double edgeCoverage;
    double radialSnr;
    double fitRmsOverRadius;
} BallDetectionForestCandidate;

#pragma pack(pop)

typedef int32_t(BALL_DETECTION_CALL* BallDetectionCancelCallback)(void* userContext);
typedef void(BALL_DETECTION_CALL* BallDetectionProgressCallback)(float progress, void* userContext);

/* ForestHybrid, full-frame UInt16 detection. strideBytes is the byte distance
 * between rows and may exceed width*2. Coordinates are full-frame pixel-center
 * coordinates with (0,0) at the centre of the top-left source pixel. */
BALL_DETECTION_API BallDetectionStatus BALL_DETECTION_CALL BallDetection_Detect(
    const uint16_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t strideBytes,
    BallDetectionForestCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity);

/* ROI-aware calibration detection. The ROI specifies valid ball-center
 * coordinates. Edge processing expands it by the selected maximum radius so
 * balls near an ROI boundary retain their full edge context. */
BALL_DETECTION_API BallDetectionStatus BALL_DETECTION_CALL BallDetection_DetectRoi(
    const uint16_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t strideBytes,
    uint32_t roiLeft,
    uint32_t roiTop,
    uint32_t roiWidth,
    uint32_t roiHeight,
    double minimumRadiusPx,
    double maximumRadiusPx,
    BallDetectionForestCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity);
