#include "CalibApi.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr double pi = 3.14159265358979323846;

struct Point {
  double x;
  double y;
  double z;
};

Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Point operator*(Point a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(Point a) { return std::sqrt(dot(a, a)); }
Point cross(Point a, Point b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Point normalized(Point p) { return p * (1.0 / length(p)); }
Point rotated(Point p, Point axis, double angle) {
  return p * std::cos(angle) + cross(axis, p) * std::sin(angle) +
         axis * (dot(axis, p) * (1 - std::cos(angle)));
}

struct SyntheticCase {
  CalibConfig config{.2, .2, 2048, 2048, 360, 48, 1};
  Point source{5, -3, 800};
  Point axisPoint{6, 0, 400};
  Point axisDirection = normalized({.008, 1, -.006});
  Point targetRotationVector{};
  Point translation{7, 1, 400};
  std::vector<CalibTargetPoint> targets{
      {-12, 1, 20}, {-3, 11, 7}, {8, -9, -6}, {10, 6, -21}};
  std::vector<CalibCenterSample> samples;

  void generate(bool noise = false) {
    samples.clear();
    for (uint32_t frame = 0; frame < config.ImageQuantity; ++frame) {
      const double sign = config.RotateDirection == 1 ? 1.0 : -1.0;
      const double angle = sign * frame * config.AngleExtent * pi /
                           (180.0 * config.ImageQuantity);
      for (uint32_t ball = 0; ball < targets.size(); ++ball) {
        const auto &target = targets[ball];
        Point p{target.xMm, target.yMm, target.zMm};
        const double targetAngle = length(targetRotationVector);
        if (targetAngle > 0) {
          p = rotated(p, targetRotationVector * (1 / targetAngle), targetAngle);
        } else {
          p = rotated(p, {1, 0, 0}, -pi / 2);
          p = rotated(p, {0, 0, 1}, .008);
          p = rotated(p, {0, 1, 0}, .18);
        }
        const Point world =
            rotated(p + translation - axisPoint, axisDirection, angle) +
            axisPoint;
        const double magnification = source.z / (source.z - world.z);
        const Point detector = source + (world - source) * magnification;
        double u = (config.ImageWidth - 1) * .5 - detector.x / config.PxSize;
        double v = (config.ImageHeight - 1) * .5 - detector.y / config.PySize;
        if (noise) {
          u += .025 * std::sin(1.9 * frame + 2.3 * ball);
          v += .025 * std::cos(1.3 * frame + 1.1 * ball);
        }
        samples.push_back({frame, ball, u, v});
      }
    }
  }

  std::vector<double> distances() const {
    std::vector<double> result;
    for (const auto &a : targets)
      for (const auto &b : targets)
        result.push_back(length({a.xMm - b.xMm, a.yMm - b.yMm, a.zMm - b.zMm}));
    return result;
  }
};

int passed = 0;
int failed = 0;

void check(bool success, const char *description) {
  std::printf("%s %s\n", success ? "PASS" : "FAIL", description);
  if (success)
    ++passed;
  else
    ++failed;
}

template <class Function>
Function importFunction(HMODULE library, const char *name) {
  const auto address = GetProcAddress(library, name);
  if (!address)
    throw std::runtime_error(std::string("Missing export ") + name);
  Function function{};
  static_assert(sizeof(function) == sizeof(address));
  memcpy(&function, &address, sizeof(function));
  return function;
}

void verifyGeometry(const SyntheticCase &input, const CalibResult &actual,
                    double distanceTolerance) {
  const Point d = input.axisDirection;
  const Point reference =
      input.axisPoint + d * ((input.source.y - input.axisPoint.y) / d.y);
  const double h = reference.x - input.source.x;
  const double depth = input.source.z - reference.z;
  const double expectedSod = std::hypot(h, depth);
  const Point dNew{d.x, -d.z, d.y};
  const Point sourceNew{0, -depth, 0};
  const Point referenceNew{h, 0, 0};
  const Point perpendicular =
      referenceNew - sourceNew - dNew * dot(referenceNew - sourceNew, dNew);
  const Point piercing =
      sourceNew + perpendicular * (input.source.z / perpendicular.y);
  const Point detectorCenter{-input.source.x, reference.z, -input.source.y};
  check(std::abs(actual.SDD - input.source.z) < distanceTolerance,
        "multi-ball SDD matches synthetic geometry");
  check(std::abs(actual.SOD - expectedSod) < distanceTolerance,
        "multi-ball SOD matches synthetic geometry");
  check(std::abs(actual.AxisOffsetH - h) < distanceTolerance,
        "multi-ball axis offset matches synthetic geometry");
  check(std::abs(actual.DetectorOffsetH - (detectorCenter.x - piercing.x)) <
            distanceTolerance,
        "multi-ball horizontal detector offset matches synthetic geometry");
  check(std::abs(actual.DetectorOffsetV - (detectorCenter.z - piercing.z)) <
            distanceTolerance,
        "multi-ball vertical detector offset matches synthetic geometry");
  const double actualAxisTolerance = distanceTolerance > .01 ? .02 : .002;
  check(std::abs(actual.AxisRotateX - std::asin(d.z) * 180 / pi) <
            actualAxisTolerance,
        "multi-ball axis X rotation matches synthetic geometry");
  check(std::abs(actual.AxisRotateY - std::atan2(d.x, d.y) * 180 / pi) < .002,
        "multi-ball axis Y rotation matches synthetic geometry");
}

} // namespace

int wmain(int argc, wchar_t **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "Usage: CalibApiTests.exe Calib.dll\n");
    return 2;
  }
  HMODULE library = LoadLibraryW(argv[1]);
  if (!library) {
    std::fprintf(stderr, "Could not load calibration DLL, win32=%lu\n",
                 GetLastError());
    return 2;
  }
  try {
    const auto run = importFunction<decltype(&Calib_Run)>(library, "Calib_Run");
    const auto runMulti =
        importFunction<decltype(&Calib_RunMulti)>(library, "Calib_RunMulti");
    const auto runDistances =
        importFunction<decltype(&Calib_RunMultiDistances)>(
            library, "Calib_RunMultiDistances");
    const auto lastError = importFunction<decltype(&Calib_GetLastError)>(
        library, "Calib_GetLastError");
    SyntheticCase input;
    input.generate();
    CalibMultiResult result{};
    auto status =
        runMulti(&input.config, input.targets.data(), input.targets.size(),
                 input.samples.data(), input.samples.size(), &result);
    std::printf("XYZ status=%d error=%s rms=%.12g SDD=%.9f SOD=%.9f\n", status,
                lastError(), result.rmsPx, result.SDD, result.SOD);
    check(status == CALIB_SUCCESS,
          "XYZ target with different orbit radii and phases converges");
    check(result.rmsPx < 1e-6,
          "exact XYZ target reprojection is below one millionth pixel");
    CalibResult geometry{};
    geometry.SDD = result.SDD;
    geometry.SOD = result.SOD;
    geometry.AxisOffsetH = result.AxisOffsetH;
    geometry.DetectorOffsetH = result.DetectorOffsetH;
    geometry.DetectorOffsetV = result.DetectorOffsetV;
    geometry.AxisRotateX = result.AxisRotateX;
    geometry.AxisRotateY = result.AxisRotateY;
    verifyGeometry(input, geometry, .002);
    check(result.framesWithAllBalls == 48 && result.sampleCount == 192 &&
              result.emptyFrames == 0,
          "multi-ball sample and frame counts are correct");
    check(std::string(lastError()).empty(),
          "successful fit clears the last error");

    const auto distances = input.distances();
    status = runDistances(&input.config, distances.data(), 4, 0,
                          input.samples.data(), input.samples.size(), &result);
    std::printf("DISTANCES status=%d error=%s rms=%.12g SDD=%.9f SOD=%.9f "
                "shapeMax=%.12g\n",
                status, lastError(), result.rmsPx, result.SDD, result.SOD,
                result.distanceMaxAbsMm);
    check(status == CALIB_SUCCESS,
          "distance matrix recovers rigid shape and geometry");
    check(result.rmsPx < 1e-6 && result.distanceMaxAbsMm < 1e-8,
          "distance mode retains subpixel and rigid-distance precision");
    geometry.SDD = result.SDD;
    geometry.SOD = result.SOD;
    geometry.AxisOffsetH = result.AxisOffsetH;
    geometry.DetectorOffsetH = result.DetectorOffsetH;
    geometry.DetectorOffsetV = result.DetectorOffsetV;
    geometry.AxisRotateX = result.AxisRotateX;
    geometry.AxisRotateY = result.AxisRotateY;
    verifyGeometry(input, geometry, .002);

    input.config.RotateDirection = 0;
    input.generate(true);
    std::erase_if(input.samples, [](const auto &sample) {
      return sample.frameIndex % 7 == 0;
    });
    status = runDistances(&input.config, distances.data(), 4, .01,
                          input.samples.data(), input.samples.size(), &result);
    std::printf("REVERSE_GAPS status=%d error=%s rms=%.12g SDD=%.9f SOD=%.9f\n",
                status, lastError(), result.rmsPx, result.SDD, result.SOD);
    check(status == CALIB_SUCCESS && result.rmsPx < .03,
          "clockwise observations with noise and omitted frames converge");
    geometry.SDD = result.SDD;
    geometry.SOD = result.SOD;
    geometry.AxisOffsetH = result.AxisOffsetH;
    geometry.DetectorOffsetH = result.DetectorOffsetH;
    geometry.DetectorOffsetV = result.DetectorOffsetV;
    geometry.AxisRotateX = result.AxisRotateX;
    geometry.AxisRotateY = result.AxisRotateY;
    verifyGeometry(input, geometry, .06);
    check(result.framesWithAllBalls == 41 && result.emptyFrames == 7,
          "omitted frames keep acquisition angle slots");

    auto invalidSamples = input.samples;
    invalidSamples.pop_back();
    status = runMulti(&input.config, input.targets.data(), 4,
                      invalidSamples.data(), invalidSamples.size(), &result);
    check(status == CALIB_INVALID_ARGUMENT &&
              std::string(lastError()).find("every target") !=
                  std::string::npos,
          "incomplete multi-ball frame is rejected before ambiguous Y "
          "reassignment");
    check(result.SDD == 0 && result.sampleCount == 0,
          "failure clears the output result");
    invalidSamples = input.samples;
    invalidSamples.push_back(invalidSamples.front());
    check(runMulti(&input.config, input.targets.data(), 4,
                   invalidSamples.data(), invalidSamples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "duplicate frame and target pair is rejected");
    invalidSamples = input.samples;
    invalidSamples.front().ballIndex = 4;
    check(runMulti(&input.config, input.targets.data(), 4,
                   invalidSamples.data(), invalidSamples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "out-of-range target index is rejected");
    invalidSamples.front() = input.samples.front();
    invalidSamples.front().centerYpx = std::numeric_limits<double>::quiet_NaN();
    check(runMulti(&input.config, input.targets.data(), 4,
                   invalidSamples.data(), invalidSamples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "non-finite center coordinate is rejected");
    invalidSamples.assign(input.samples.begin(), input.samples.begin() + 28);
    check(runMulti(&input.config, input.targets.data(), 4,
                   invalidSamples.data(), invalidSamples.size(),
                   &result) == CALIB_NOT_ENOUGH_SAMPLES,
          "fewer than eight observations per target reports insufficient "
          "samples");

    auto invalidTargets = input.targets;
    invalidTargets[0].xMm = std::numeric_limits<double>::infinity();
    check(runMulti(&input.config, invalidTargets.data(), 4,
                   input.samples.data(), input.samples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "non-finite target coordinate is rejected");
    for (size_t i = 0; i < invalidTargets.size(); ++i)
      invalidTargets[i] = {0, 0, static_cast<double>(i)};
    check(runMulti(&input.config, invalidTargets.data(), 4,
                   input.samples.data(), input.samples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "collinear multi-ball target is rejected");
    invalidTargets = input.targets;
    invalidTargets[1] = invalidTargets[0];
    check(runMulti(&input.config, invalidTargets.data(), 4,
                   input.samples.data(), input.samples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "duplicate target coordinate is rejected");

    auto invalidDistances = distances;
    invalidDistances[1] += 1;
    check(runDistances(&input.config, invalidDistances.data(), 4, 0,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "asymmetric distance matrix is rejected");
    invalidDistances = distances;
    invalidDistances[0] = 1;
    check(runDistances(&input.config, invalidDistances.data(), 4, 0,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "nonzero matrix diagonal is rejected");
    invalidDistances[0] = 0;
    invalidDistances[1] = invalidDistances[4] = -1;
    check(runDistances(&input.config, invalidDistances.data(), 4, 0,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "negative distance is rejected");
    invalidDistances = distances;
    invalidDistances[1] = invalidDistances[4] = 1000;
    check(runDistances(&input.config, invalidDistances.data(), 4, .01,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "non-rigid distance matrix is rejected");
    check(runDistances(&input.config, distances.data(), 4, -1,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "negative reconstruction tolerance is rejected");
    check(runDistances(&input.config, distances.data(), 3, 0,
                       input.samples.data(), input.samples.size(),
                       &result) == CALIB_INVALID_ARGUMENT,
          "distance matrix mode requires four targets");
    check(runMulti(nullptr, input.targets.data(), 4, input.samples.data(),
                   input.samples.size(), &result) == CALIB_INVALID_ARGUMENT,
          "null config is rejected");
    check(runMulti(&input.config, input.targets.data(), 33,
                   input.samples.data(), input.samples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "target count above ABI maximum is rejected");
    CalibConfig invalidConfig = input.config;
    invalidConfig.RotateDirection = 2;
    check(runMulti(&invalidConfig, input.targets.data(), 4,
                   input.samples.data(), input.samples.size(),
                   &result) == CALIB_INVALID_ARGUMENT,
          "invalid rotation direction is rejected");

    SyntheticCase twoBall;
    twoBall.targets = {{0, 0, 20}, {0, 0, -20}};
    twoBall.translation.x = 13;
    twoBall.generate();
    CalibResult twoResult{};
    status = run(&twoBall.config, 40, twoBall.samples.data(),
                 twoBall.samples.size(), &twoResult);
    std::printf("TWO_BALL status=%d error=%s rms=%.12g SDD=%.9f SOD=%.9f\n",
                status, lastError(), twoResult.rmsPx, twoResult.SDD,
                twoResult.SOD);
    check(status == CALIB_SUCCESS && twoResult.rmsPx < 1e-6,
          "existing two-ball ABI and exact-data fit remain operational");
    check(twoResult.ballSampleCount[0] == 48 &&
              twoResult.ballSampleCount[1] == 48 &&
              twoResult.framesWithBothBalls == 48,
          "existing two-ball quality layout remains operational");
    check(run(&twoBall.config, 0, twoBall.samples.data(),
              twoBall.samples.size(), &twoResult) == CALIB_INVALID_ARGUMENT,
          "existing two-ball distance validation remains operational");
    std::erase_if(twoBall.samples, [](const auto &sample) {
      return sample.frameIndex % 3 == 0;
    });
    status = run(&twoBall.config, 40, twoBall.samples.data(),
                 twoBall.samples.size(), &twoResult);
    check(status == CALIB_SUCCESS && twoResult.rmsPx < 1e-6 &&
              twoResult.framesWithOneBall == 0,
          "existing two-ball ABI handles matching missing frames without "
          "shifting acquisition angles");

    SyntheticCase certificate;
    certificate.config.ImageWidth = 3072;
    certificate.config.ImageHeight = 3060;
    certificate.config.PxSize = .139;
    certificate.config.PySize = .139;
    certificate.config.ImageQuantity = 360;
    certificate.config.AngleExtent = 360;
    certificate.config.RotateDirection = 0;
    certificate.source = {-15.588382606654548, -21.888317453671707,
                          717.9037247056502};
    certificate.axisPoint = {-13.874214598069045, 0, 664.5739598630922};
    certificate.axisDirection =
        normalized({.00016132800272553036, 1, .013841452082135506});
    certificate.targetRotationVector = {-4.689269789934511, -.13898476630955717,
                                        .1800095850011817};
    certificate.translation = {-13.277797589045798, -42.34552496237156,
                               665.2575443717058};
    certificate.targets = {
        {7.4378, 9.7198, -30.8888}, {4.3784, 11.4848, -27.5389},
        {.6128, 12.358, -24.0647},  {-4.1033, 11.6998, -20.4963},
        {-7.583, 9.8425, -16.73},   {-10.2795, 6.9981, -13.1191}};
    certificate.generate();
    CalibMultiResult certificateResult{};
    status = runMulti(&certificate.config, certificate.targets.data(),
                      certificate.targets.size(), certificate.samples.data(),
                      certificate.samples.size(), &certificateResult);
    std::printf(
        "CERTIFICATE_XYZ status=%d error=%s rms=%.12g SDD=%.9f SOD=%.9f\n",
        status, lastError(), certificateResult.rmsPx, certificateResult.SDD,
        certificateResult.SOD);
    check(status == CALIB_SUCCESS && certificateResult.rmsPx < 1e-6,
          "six-ball certificate input order with ascending Z and different "
          "phase converges");
    CalibResult certificateGeometry{};
    certificateGeometry.SDD = certificateResult.SDD;
    certificateGeometry.SOD = certificateResult.SOD;
    certificateGeometry.AxisOffsetH = certificateResult.AxisOffsetH;
    certificateGeometry.DetectorOffsetH = certificateResult.DetectorOffsetH;
    certificateGeometry.DetectorOffsetV = certificateResult.DetectorOffsetV;
    certificateGeometry.AxisRotateX = certificateResult.AxisRotateX;
    certificateGeometry.AxisRotateY = certificateResult.AxisRotateY;
    verifyGeometry(certificate, certificateGeometry, .002);
  } catch (const std::exception &exception) {
    std::fprintf(stderr, "%s\n", exception.what());
    FreeLibrary(library);
    return 2;
  }
  FreeLibrary(library);
  std::printf("TOTAL passed=%d failed=%d\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
