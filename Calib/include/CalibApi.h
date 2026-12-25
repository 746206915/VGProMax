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
  uint32_t ballIndex;  // Calib_Run: 0 = top, 1 = bottom. Multi-ball: target
                       // array index.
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

#define CALIB_MAX_TARGETS 32

typedef struct CalibTargetPoint {
  double xMm;
  double yMm;
  double zMm;
} CalibTargetPoint;

typedef struct CalibMultiResult {
  double SDD;
  double SOD;
  double DetectorOffsetH;
  double DetectorOffsetV;
  double AxisRotateX;
  double AxisRotateY;
  double AxisOffsetH;

  double rmsPx;
  double maxAbsResidualPx;
  uint32_t ballCount;
  uint32_t sampleCount;
  uint32_t framesWithAllBalls;
  uint32_t framesWithSomeBalls;
  uint32_t emptyFrames;
  double distanceRmsMm;
  double distanceMaxAbsMm;
} CalibMultiResult;

// Extended sparse-observation result. The targetSampleCounts array reports
// measured samples for each original target ID, including zeros for target
// points that never enter the detector field of view.
typedef struct CalibSparseMultiResult {
  CalibMultiResult calibration;
  uint32_t targetSampleCounts[CALIB_MAX_TARGETS];
} CalibSparseMultiResult;

CALIB_API CalibStatus CALIB_CALL Calib_Run(const CalibConfig *config,
                                           double ballCenterDistanceMm,
                                           const CalibCenterSample *samples,
                                           size_t sampleCount,
                                           CalibResult *outResult);

// Known rigid target coordinates in mm, with z along the target's nominal axis.
// Target order must match ballIndex. Image-Y sorting belongs to the caller.
// Each submitted frame must contain every target exactly once. Empty frames are
// allowed and retain their original frameIndex for the acquisition angle.
CALIB_API CalibStatus CALIB_CALL
Calib_RunMulti(const CalibConfig *config, const CalibTargetPoint *targets,
               size_t targetCount, const CalibCenterSample *samples,
               size_t sampleCount, CalibMultiResult *outResult);

// Sparse-observation variant for a known rigid target whose points can enter
// and leave the field of view. The complete geometry remains in targets, while
// each nonempty sample frame may contain any subset of the original target IDs.
// Each observed ID needs at least 8 samples. Original frame indices preserve
// scan-angle timing when a target is absent from a frame.
CALIB_API CalibStatus CALIB_CALL Calib_RunMultiSparse(
    const CalibConfig *config, const CalibTargetPoint *targets,
    size_t targetCount, const CalibCenterSample *samples,
    size_t sampleCount, CalibSparseMultiResult *outResult);

// Row-major, symmetric ballCount x ballCount distance matrix in mm.
// Requires 4..CALIB_MAX_TARGETS non-collinear targets. toleranceMm = 0 uses
// 0.01 mm as the maximum distance reconstruction error. Matrix row order must
// match ballIndex and remains unchanged during rigid-shape reconstruction.
CALIB_API CalibStatus CALIB_CALL Calib_RunMultiDistances(
    const CalibConfig *config, const double *distancesMm, uint32_t ballCount,
    double toleranceMm, const CalibCenterSample *samples, size_t sampleCount,
    CalibMultiResult *outResult);

// Sparse-observation variant for a complete distance matrix in original target
// ID order. Unobserved points remain part of the supplied rigid target geometry.
CALIB_API CalibStatus CALIB_CALL Calib_RunMultiDistancesSparse(
    const CalibConfig *config, const double *distancesMm, uint32_t ballCount,
    double toleranceMm, const CalibCenterSample *samples, size_t sampleCount,
    CalibSparseMultiResult *outResult);

CALIB_API const char *CALIB_CALL Calib_GetLastError(void);

// CalibResult 的几何字段可复制到 FDKRecon::ReconParam。StartAngle
// 来自采集配置，不由球心距标定给出。
