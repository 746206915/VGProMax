#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define CALIB_EXTERN_C extern "C"
#else
#define CALIB_EXTERN_C extern
#endif

#ifdef CALIB_EXPORTS
#define CALIB_API CALIB_EXTERN_C __declspec(dllexport)
#else
#define CALIB_API CALIB_EXTERN_C __declspec(dllimport)
#endif

#define CALIB_CALL __stdcall

typedef enum CalibStatus {
    CALIB_SUCCESS = 0,
    CALIB_INVALID_ARGUMENT = 1,
    CALIB_NOT_ENOUGH_SAMPLES = 2,
    CALIB_NOT_CONVERGED = 3,
    CALIB_NUMERICAL_ERROR = 4
} CalibStatus;

typedef struct CalibConfig {
    double PxSize;
    double PySize;
    uint32_t ImageWidth;
    uint32_t ImageHeight;
    double AngleExtent;
    uint32_t ImageQuantity;
    int RotateDirection; // FDKRecon: 0 clockwise, 1 counterclockwise.
} CalibConfig;

typedef struct CalibCenterSample {
    uint32_t frameIndex; // Original projection frame index.
    uint32_t ballIndex;  // 0 = top ball, 1 = bottom ball.
    double centerXpx;
    double centerYpx;
} CalibCenterSample;

typedef struct CalibResult {
    double SDD;
    double SOD;
    double DetectorOffsetH;
    double DetectorOffsetV;
    double AxisRotateX;
    double AxisRotateY;
    double AxisOffsetH;

    double rmsPx;
    double maxAbsResidualPx;
    double ballRmsPx[2];
    uint32_t sampleCount;
    uint32_t ballSampleCount[2];
    uint32_t framesWithBothBalls;
    uint32_t framesWithOneBall;
    uint32_t emptyFrames;
} CalibResult;

CALIB_API CalibStatus CALIB_CALL Calib_Run(
    const CalibConfig* config,
    double ballCenterDistanceMm,
    const CalibCenterSample* samples,
    size_t sampleCount,
    CalibResult* outResult);

CALIB_API const char* CALIB_CALL Calib_GetLastError(void);

// CalibResult 的几何字段可复制到 FDKRecon::ReconParam。StartAngle 来自采集配置，不由球心距标定给出。
