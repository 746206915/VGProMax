#include "CalibApi.h"
#include "CalibModel.h"

#include <exception>
#include <string>

namespace {

thread_local std::string lastError;

CalibStatus fail(CalibStatus code, const char* message) {
  lastError = message;
  return code;
}

CalibStatus mapBuildError(calib::ProblemBuildError status) {
  return status == calib::ProblemBuildError::NotEnoughSamples
             ? CALIB_NOT_ENOUGH_SAMPLES
             : CALIB_INVALID_ARGUMENT;
}

template <typename Result, typename Function>
CalibStatus runApi(Result* output, Function&& function) noexcept {
  if (output)
    *output = Result{};
  try {
    return function();
  } catch (const std::bad_alloc&) {
    return fail(CALIB_NUMERICAL_ERROR, "out of memory");
  } catch (const std::exception& exception) {
    return fail(CALIB_NUMERICAL_ERROR, exception.what());
  } catch (...) {
    // The C ABI must not let a foreign exception cross the DLL boundary.
    return fail(CALIB_NUMERICAL_ERROR, "unknown calibration failure");
  }
}

CalibStatus runMultiProblem(calib::Problem& problem, CalibMultiResult& result) {
  std::string error;
  calib::InitialEstimate initial{};
  if (!calib::estimateInitialGeometry(problem, initial, error))
    return fail(CALIB_NOT_CONVERGED, error.c_str());
  calib::FitResult fit{};
  if (!calib::fitGeometry(problem, initial, 24, fit, error))
    return fail(CALIB_NOT_CONVERGED, error.c_str());
  if (fit.shapeMirror < 0)
    for (auto& point : problem.phantom)
      point.x = -point.x;
  calib::GeometryResult geometry{};
  if (!calib::convertToReconGeometry(fit, geometry, error))
    return fail(CALIB_NUMERICAL_ERROR, error.c_str());
  result.SDD = geometry.SDD;
  result.SOD = geometry.SOD;
  result.DetectorOffsetH = geometry.DetectorOffsetH;
  result.DetectorOffsetV = geometry.DetectorOffsetV;
  result.AxisRotateX = geometry.AxisRotateX;
  result.AxisRotateY = geometry.AxisRotateY;
  result.AxisOffsetH = geometry.AxisOffsetH;
  calib::calculateMultiQuality(problem, fit, result);
  lastError.clear();
  return CALIB_SUCCESS;
}

} // namespace

CALIB_API CalibStatus CALIB_CALL Calib_Run(
    const CalibConfig* config, double ballCenterDistanceMm,
    const CalibCenterSample* samples, size_t sampleCount,
    CalibResult* outResult) {
  return runApi(outResult, [&] {
    if (!config || !samples || !sampleCount || !outResult)
      return fail(CALIB_INVALID_ARGUMENT, "null config, samples, or result");
    calib::Problem problem;
    std::string error;
    calib::ProblemBuildError buildStatus = calib::ProblemBuildError::None;
    if (!calib::buildProblem(*config, samples, sampleCount, problem, error, &buildStatus))
      return fail(mapBuildError(buildStatus), error.c_str());
    if (!calib::buildTwoBallShape(problem, ballCenterDistanceMm, error))
      return fail(CALIB_INVALID_ARGUMENT, error.c_str());
    calib::InitialEstimate initial{};
    if (!calib::estimateInitialGeometry(problem, initial, error))
      return fail(CALIB_NOT_CONVERGED, error.c_str());
    calib::FitResult fit{};
    if (!calib::fitGeometry(problem, initial, 48, fit, error))
      return fail(CALIB_NOT_CONVERGED, error.c_str());
    calib::GeometryResult geometry{};
    if (!calib::convertToReconGeometry(fit, geometry, error))
      return fail(CALIB_NUMERICAL_ERROR, error.c_str());
    CalibResult result{};
    result.SDD = geometry.SDD;
    result.SOD = geometry.SOD;
    result.DetectorOffsetH = geometry.DetectorOffsetH;
    result.DetectorOffsetV = geometry.DetectorOffsetV;
    result.AxisRotateX = geometry.AxisRotateX;
    result.AxisRotateY = geometry.AxisRotateY;
    result.AxisOffsetH = geometry.AxisOffsetH;
    calib::calculateQuality(problem, fit, result);
    *outResult = result;
    lastError.clear();
    return CALIB_SUCCESS;
  });
}

CALIB_API CalibStatus CALIB_CALL Calib_RunMulti(
    const CalibConfig* config, const CalibTargetPoint* targets,
    size_t targetCount, const CalibCenterSample* samples, size_t sampleCount,
    CalibMultiResult* outResult) {
  return runApi(outResult, [&] {
    if (!config || !targets || !samples || !sampleCount || !outResult ||
        targetCount < 3 || targetCount > CALIB_MAX_TARGETS)
      return fail(CALIB_INVALID_ARGUMENT,
                  "multi-ball calibration requires config, 3 to 32 target "
                  "points, samples, and result");
    calib::Problem problem;
    std::string error;
    calib::ProblemBuildError buildStatus = calib::ProblemBuildError::None;
    if (!calib::buildMultiProblem(*config, static_cast<uint32_t>(targetCount),
                                  samples, sampleCount, problem, error,
                                  &buildStatus))
      return fail(mapBuildError(buildStatus), error.c_str());
    if (!calib::buildMultiShape(problem, targets, error))
      return fail(CALIB_INVALID_ARGUMENT, error.c_str());
    CalibMultiResult result{};
    const CalibStatus status = runMultiProblem(problem, result);
    if (status == CALIB_SUCCESS)
      *outResult = result;
    return status;
  });
}

CALIB_API CalibStatus CALIB_CALL Calib_RunMultiSparse(
    const CalibConfig* config, const CalibTargetPoint* targets,
    size_t targetCount, const CalibCenterSample* samples, size_t sampleCount,
    CalibSparseMultiResult* outResult) {
  return runApi(outResult, [&] {
    if (!config || !targets || !samples || !sampleCount || !outResult ||
        targetCount < 3 || targetCount > CALIB_MAX_TARGETS)
      return fail(CALIB_INVALID_ARGUMENT,
                  "sparse multi-ball calibration requires config, 3 to 32 "
                  "target points, samples, and result");
    calib::Problem problem;
    std::string error;
    calib::ProblemBuildError buildStatus = calib::ProblemBuildError::None;
    if (!calib::buildMultiProblemSparse(
            *config, static_cast<uint32_t>(targetCount), samples, sampleCount,
            problem, error, &buildStatus))
      return fail(mapBuildError(buildStatus), error.c_str());
    if (!calib::buildMultiShape(problem, targets, error))
      return fail(CALIB_INVALID_ARGUMENT, error.c_str());
    CalibMultiResult result{};
    const CalibStatus status = runMultiProblem(problem, result);
    if (status != CALIB_SUCCESS)
      return status;
    outResult->calibration = result;
    for (const auto& sample : problem.samples)
      ++outResult->targetSampleCounts[sample.ball];
    return CALIB_SUCCESS;
  });
}

CALIB_API CalibStatus CALIB_CALL Calib_RunMultiDistances(
    const CalibConfig* config, const double* distancesMm, uint32_t ballCount,
    double toleranceMm, const CalibCenterSample* samples, size_t sampleCount,
    CalibMultiResult* outResult) {
  return runApi(outResult, [&] {
    if (!config || !distancesMm || !samples || !sampleCount || !outResult ||
        ballCount < 4 || ballCount > CALIB_MAX_TARGETS)
      return fail(CALIB_INVALID_ARGUMENT,
                  "distance-based calibration requires config, a 4 to 32 ball "
                  "matrix, samples, and result");
    calib::Problem problem;
    std::string error;
    calib::ProblemBuildError buildStatus = calib::ProblemBuildError::None;
    if (!calib::buildMultiProblem(*config, ballCount, samples, sampleCount,
                                  problem, error, &buildStatus))
      return fail(mapBuildError(buildStatus), error.c_str());
    if (!calib::buildDistanceShape(problem, distancesMm, toleranceMm, error))
      return fail(CALIB_INVALID_ARGUMENT, error.c_str());
    CalibMultiResult result{};
    const CalibStatus status = runMultiProblem(problem, result);
    if (status == CALIB_SUCCESS)
      *outResult = result;
    return status;
  });
}

CALIB_API CalibStatus CALIB_CALL Calib_RunMultiDistancesSparse(
    const CalibConfig* config, const double* distancesMm, uint32_t ballCount,
    double toleranceMm, const CalibCenterSample* samples, size_t sampleCount,
    CalibSparseMultiResult* outResult) {
  return runApi(outResult, [&] {
    if (!config || !distancesMm || !samples || !sampleCount || !outResult ||
        ballCount < 4 || ballCount > CALIB_MAX_TARGETS)
      return fail(CALIB_INVALID_ARGUMENT,
                  "sparse distance-based calibration requires config, a 4 to "
                  "32 ball matrix, samples, and result");
    calib::Problem problem;
    std::string error;
    calib::ProblemBuildError buildStatus = calib::ProblemBuildError::None;
    if (!calib::buildMultiProblemSparse(*config, ballCount, samples, sampleCount,
                                        problem, error, &buildStatus))
      return fail(mapBuildError(buildStatus), error.c_str());
    if (!calib::buildDistanceShape(problem, distancesMm, toleranceMm, error))
      return fail(CALIB_INVALID_ARGUMENT, error.c_str());
    CalibMultiResult result{};
    const CalibStatus status = runMultiProblem(problem, result);
    if (status != CALIB_SUCCESS)
      return status;
    outResult->calibration = result;
    for (const auto& sample : problem.samples)
      ++outResult->targetSampleCounts[sample.ball];
    return CALIB_SUCCESS;
  });
}

CALIB_API const char* CALIB_CALL Calib_GetLastError(void) {
  return lastError.c_str();
}
