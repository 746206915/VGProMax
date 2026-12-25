#include "CalibModel.h"

#include <algorithm>
#include <cmath>
#include <climits>
#include <limits>
#include <numeric>
#include <unordered_set>

namespace calib {
namespace {

struct Extrema {
  std::vector<double> sAmp, sMid, wAmp, wMid;
};
struct StartGuess {
  std::array<double, 13> parameters{};
  double startAngleDeg = 0.0;
  int shapeMirror = 1;
};

bool getExtrema(const Problem &problem, double eta, Extrema &out) {
  const double us = std::cos(eta), uc = -std::sin(eta), vs = std::sin(eta),
               vc = std::cos(eta);
  std::vector<double> sMin(problem.ballCount, INFINITY),
      sMax(problem.ballCount, -INFINITY);
  std::vector<double> wMin(problem.ballCount, INFINITY),
      wMax(problem.ballCount, -INFINITY);
  for (const auto &sample : problem.samples) {
    const double x = -(sample.u - (problem.config.ImageWidth - 1) * 0.5) *
                     problem.config.PxSize;
    const double y = -(sample.v - (problem.config.ImageHeight - 1) * 0.5) *
                     problem.config.PySize;
    const double s = x * us + y * uc, w = x * vs + y * vc;
    sMin[sample.ball] = std::min(sMin[sample.ball], s);
    sMax[sample.ball] = std::max(sMax[sample.ball], s);
    wMin[sample.ball] = std::min(wMin[sample.ball], w);
    wMax[sample.ball] = std::max(wMax[sample.ball], w);
  }
  out.sAmp.resize(problem.ballCount);
  out.sMid.resize(problem.ballCount);
  out.wAmp.resize(problem.ballCount);
  out.wMid.resize(problem.ballCount);
  for (uint32_t ball : problem.initializationBalls) {
    if (!std::isfinite(sMin[ball]) || !std::isfinite(wMin[ball]))
      return false;
    out.sAmp[ball] = (sMax[ball] - sMin[ball]) * 0.5;
    out.sMid[ball] = (sMax[ball] + sMin[ball]) * 0.5;
    out.wAmp[ball] = (wMax[ball] - wMin[ball]) * 0.5;
    out.wMid[ball] = (wMax[ball] + wMin[ball]) * 0.5;
  }
  return true;
}

bool buildMeasuredProblem(const CalibConfig &config, uint32_t ballCount,
                          const CalibCenterSample *samples, size_t sampleCount,
                          bool requireCompleteFrames, bool allowUnobservedTargets,
                          Problem &out,
                          std::string &error, ProblemBuildError *status) {
  out = Problem{};
  error.clear();
  if (status)
    *status = ProblemBuildError::None;
  if (!samples || sampleCount == 0 ||
      sampleCount > static_cast<size_t>(INT_MAX / 2) ||
      config.ImageWidth < 2 ||
      config.ImageHeight < 2 || config.ImageQuantity == 0 ||
      !(config.PxSize > 0) || !(config.PySize > 0) ||
      !std::isfinite(config.PxSize) || !std::isfinite(config.PySize) ||
      !(config.AngleExtent > 0) || !std::isfinite(config.AngleExtent) ||
      config.RotateDirection < 0 || config.RotateDirection > 1) {
    error = "invalid config or empty center samples";
    if (status)
      *status = ProblemBuildError::InvalidArgument;
    return false;
  }
  std::vector<uint32_t> perBall(ballCount, 0),
      perFrame(config.ImageQuantity, 0);
  std::vector<std::vector<uint32_t>> perBallFrames(ballCount);
  std::unordered_set<uint64_t> identities;
  identities.reserve(sampleCount);
  out.config = config;
  out.ballCount = ballCount;
  out.phantom.resize(ballCount);
  out.samples.reserve(sampleCount);
  out.angles.assign(config.ImageQuantity, 0.0);
  const int orderSign = config.RotateDirection == 1 ? 1 : -1;
  for (size_t i = 0; i < sampleCount; ++i) {
    const auto &sample = samples[i];
    if (sample.frameIndex >= config.ImageQuantity ||
        sample.ballIndex >= ballCount || !std::isfinite(sample.centerXpx) ||
        !std::isfinite(sample.centerYpx) || sample.centerXpx < 0 ||
        sample.centerYpx < 0 || sample.centerXpx >= config.ImageWidth ||
        sample.centerYpx >= config.ImageHeight) {
      error = "center sample index or coordinate is invalid";
      if (status)
        *status = ProblemBuildError::InvalidArgument;
      return false;
    }
    const uint64_t identity =
        static_cast<uint64_t>(sample.frameIndex) * ballCount + sample.ballIndex;
    if (!identities.insert(identity).second) {
      error = "duplicate center sample for a frame and ball";
      if (status)
        *status = ProblemBuildError::InvalidArgument;
      return false;
    }
    out.samples.push_back({sample.frameIndex, sample.ballIndex,
                           sample.centerXpx, sample.centerYpx});
    ++perBall[sample.ballIndex];
    ++perFrame[sample.frameIndex];
    perBallFrames[sample.ballIndex].push_back(sample.frameIndex);
    out.angles[sample.frameIndex] =
        orderSign * static_cast<double>(sample.frameIndex) *
        config.AngleExtent * pi / (180.0 * config.ImageQuantity);
  }
  for (uint32_t ball = 0; ball < ballCount; ++ball) {
    const uint32_t count = perBall[ball];
    if (count == 0 && allowUnobservedTargets)
      continue;
    if (count < 8) {
      error = "each ball requires at least 8 measured frames";
      if (status)
        *status = ProblemBuildError::NotEnoughSamples;
      return false;
    }
    out.initializationBalls.push_back(ball);
  }
  if (allowUnobservedTargets) {
    out.initializationBalls.clear();
    // Partial tracks contribute to the final reprojection fit, but their
    // truncated arcs can bias the analytic trajectory initializer. Keep the
    // initializer on tracks covering most of the scan with no large cyclic
    // gap. The admissible gap is scaled by the observed sampling cadence, so a
    // regular frame-skipping stride still counts as full coverage while a
    // genuinely missing chunk of the scan stays rejected.
    std::vector<uint32_t> observedFrames;
    observedFrames.reserve(config.ImageQuantity);
    for (uint32_t frame = 0; frame < config.ImageQuantity; ++frame)
      if (perFrame[frame] > 0) observedFrames.push_back(frame);
    double typicalGap = 1.0;
    if (observedFrames.size() >= 2) {
      std::vector<double> gaps;
      gaps.reserve(observedFrames.size());
      for (size_t index = 1; index < observedFrames.size(); ++index)
        gaps.push_back(static_cast<double>(observedFrames[index] -
                                           observedFrames[index - 1]));
      const auto middle = gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2);
      std::nth_element(gaps.begin(), middle, gaps.end());
      typicalGap = std::max(1.0, *middle);
    }
    const uint32_t expectedSamples = static_cast<uint32_t>(
        std::max(1.0, std::ceil(config.ImageQuantity / typicalGap)));
    const uint32_t highCoverageMinimum = std::max<uint32_t>(
        8, static_cast<uint32_t>(std::ceil(expectedSamples * 0.75)));
    const uint32_t maximumFrameGap = std::max<uint32_t>(
        {8u, config.ImageQuantity / 20,
         static_cast<uint32_t>(std::ceil(2.0 * typicalGap))});
    for (uint32_t ball = 0; ball < ballCount; ++ball) {
      auto &frames = perBallFrames[ball];
      if (frames.size() < highCoverageMinimum)
        continue;
      std::sort(frames.begin(), frames.end());
      uint32_t largestGap = frames.front() + config.ImageQuantity - frames.back();
      for (size_t index = 1; index < frames.size(); ++index)
        largestGap = std::max(largestGap, frames[index] - frames[index - 1]);
      if (largestGap <= maximumFrameGap)
        out.initializationBalls.push_back(ball);
    }
    if (out.initializationBalls.size() < 3) {
      error = "sparse multi-ball calibration requires at least 3 target points "
              "with high-coverage rotation tracks for initialization";
      if (status)
        *status = ProblemBuildError::NotEnoughSamples;
      return false;
    }
  }
  if (requireCompleteFrames) {
    for (uint32_t count : perFrame)
      if (count != 0 && count != ballCount) {
        error = "multi-ball frames must contain every target exactly once; "
                "omit incomplete frames to preserve Y-order identity";
        if (status)
          *status = ProblemBuildError::InvalidArgument;
        return false;
      }
  }
  return true;
}

bool physical(const Problem &problem, const double *p, int mirror) {
  for (int i = 0; i < 13; ++i)
    if (!std::isfinite(p[i]))
      return false;
  const Unpacked g = unpack(p);
  const Vec3 sourceToAxis = g.source - g.axisPoint;
  const Vec3 perpendicular =
      sourceToAxis - g.axisDirection * dot(sourceToAxis, g.axisDirection);
  const double sod = norm(perpendicular);
  if (!(g.source.z > 0 && sod > 0 && std::isfinite(sod)))
    return false;
  const Mat3 pose = rodrigues(g.phantomRotation);
  for (const auto &sample : problem.samples) {
    Vec3 phantom = problem.phantom[sample.ball];
    if (mirror < 0)
      phantom.x = -phantom.x;
    const Vec3 q = pose * phantom + g.phantomTranslation;
    const Vec3 point =
        rotate(q - g.axisPoint, g.axisDirection, problem.angles[sample.frameIndex]) +
        g.axisPoint;
    if (!(point.z > 0 && point.z < g.source.z))
      return false;
  }
  return true;
}

} // namespace

bool buildProblem(const CalibConfig &config, const CalibCenterSample *samples,
                  size_t sampleCount, Problem &out, std::string &error,
                  ProblemBuildError *status) {
  return buildMeasuredProblem(config, 2, samples, sampleCount, false, false, out,
                              error, status);
}

bool buildMultiProblem(const CalibConfig &config, uint32_t ballCount,
                       const CalibCenterSample *samples, size_t sampleCount,
                       Problem &out, std::string &error,
                       ProblemBuildError *status) {
  if (status)
    *status = ProblemBuildError::None;
  if (ballCount < 3 || ballCount > CALIB_MAX_TARGETS) {
    error = "multi-ball calibration requires 3 to 32 target points";
    if (status)
      *status = ProblemBuildError::InvalidArgument;
    return false;
  }
  return buildMeasuredProblem(config, ballCount, samples, sampleCount, true, false,
                              out, error, status);
}

bool buildMultiProblemSparse(const CalibConfig &config, uint32_t ballCount,
                             const CalibCenterSample *samples, size_t sampleCount,
                             Problem &out, std::string &error,
                             ProblemBuildError *status) {
  if (status)
    *status = ProblemBuildError::None;
  if (ballCount < 3 || ballCount > CALIB_MAX_TARGETS) {
    error = "sparse multi-ball calibration requires 3 to 32 target points";
    if (status)
      *status = ProblemBuildError::InvalidArgument;
    return false;
  }
  return buildMeasuredProblem(config, ballCount, samples, sampleCount, false, true,
                              out, error, status);
}

bool buildMultiShape(Problem &problem, const CalibTargetPoint *targets,
                     std::string &error) {
  if (!targets) {
    error = "target coordinates are null";
    return false;
  }
  Vec3 mean{};
  for (uint32_t i = 0; i < problem.ballCount; ++i) {
    const auto &p = targets[i];
    if (!std::isfinite(p.xMm) || !std::isfinite(p.yMm) ||
        !std::isfinite(p.zMm)) {
      error = "target coordinates must be finite millimeters";
      return false;
    }
    problem.phantom[i] = {p.xMm, p.yMm, p.zMm};
    mean = mean + problem.phantom[i] / problem.ballCount;
  }
  for (auto &p : problem.phantom)
    p = p - mean;
  const Vec3 origin = problem.phantom[0];
  Vec3 longest{};
  double maxDistance = 0;
  for (const auto &p : problem.phantom) {
    const Vec3 delta = p - origin;
    if (norm(delta) > maxDistance) {
      longest = delta;
      maxDistance = norm(delta);
    }
  }
  double maxCross = 0;
  for (const auto &p : problem.phantom)
    maxCross = std::max(maxCross, norm(cross(longest, p - origin)));
  if (!(maxDistance > 0) || !std::isfinite(maxCross) ||
      maxCross <= maxDistance * maxDistance * 1e-8) {
    error = "target coordinates are coincident or collinear";
    return false;
  }
  for (uint32_t i = 0; i < problem.ballCount; ++i)
    for (uint32_t j = 0; j < i; ++j) {
      if (norm(problem.phantom[i] - problem.phantom[j]) <=
          maxDistance * 1e-10) {
        error = "target coordinates contain duplicate points";
        return false;
      }
    }
  error.clear();
  return true;
}

bool buildDistanceShape(Problem &problem, const double *distances,
                        double toleranceMm, std::string &error) {
  error.clear();
  const uint32_t count = problem.ballCount;
  if (!distances || count < 4 || count > CALIB_MAX_TARGETS ||
      !std::isfinite(toleranceMm) || toleranceMm < 0) {
    error = "distance-based calibration requires 4 to 32 balls and a finite "
            "non-negative tolerance";
    return false;
  }
  if (toleranceMm == 0)
    toleranceMm = 0.01;
  double maxDistance = 0;
  for (uint32_t row = 0; row < count; ++row)
    for (uint32_t col = 0; col < count; ++col) {
      const double value = distances[static_cast<size_t>(row) * count + col];
      if (!std::isfinite(value) || (row == col ? value != 0 : value <= 0)) {
        error = "distance matrix diagonal must be zero and off-diagonal values "
                "finite and positive";
        return false;
      }
      maxDistance = std::max(maxDistance, value);
    }
  std::vector<double> squared(static_cast<size_t>(count) * count),
      rowMean(count, 0.0);
  double grandMean = 0;
  for (uint32_t row = 0; row < count; ++row) {
    for (uint32_t col = 0; col < count; ++col) {
      const double value = distances[static_cast<size_t>(row) * count + col];
      if (std::abs(value - distances[static_cast<size_t>(col) * count + row]) >
          maxDistance * 1e-10) {
        error = "distance matrix must be symmetric";
        return false;
      }
      const double scaled =
          (0.5 * value +
           0.5 * distances[static_cast<size_t>(col) * count + row]) /
          maxDistance;
      squared[static_cast<size_t>(row) * count + col] = scaled * scaled;
      rowMean[row] += scaled * scaled / count;
    }
    grandMean += rowMean[row] / count;
  }
  std::vector<double> gram(squared.size()), vectors(squared.size(), 0.0);
  for (uint32_t row = 0; row < count; ++row)
    for (uint32_t col = 0; col < count; ++col) {
      gram[static_cast<size_t>(row) * count + col] =
          -.5 * (squared[static_cast<size_t>(row) * count + col] -
                 rowMean[row] - rowMean[col] + grandMean);
      vectors[static_cast<size_t>(row) * count + col] = row == col ? 1.0 : 0.0;
    }
  double scale = 0;
  for (double value : gram)
    scale = std::max(scale, std::abs(value));
  bool diagonalized = false;
  for (size_t iteration = 0; iteration < 100ull * count * count; ++iteration) {
    uint32_t p = 0, q = 1;
    double largest = 0;
    for (uint32_t row = 0; row < count; ++row)
      for (uint32_t col = row + 1; col < count; ++col) {
        const double magnitude =
            std::abs(gram[static_cast<size_t>(row) * count + col]);
        if (magnitude > largest) {
          largest = magnitude;
          p = row;
          q = col;
        }
      }
    if (largest <= scale * 1e-14) {
      diagonalized = true;
      break;
    }
    const double app = gram[static_cast<size_t>(p) * count + p],
                 aqq = gram[static_cast<size_t>(q) * count + q];
    const double angle =
        .5 *
        std::atan2(2 * gram[static_cast<size_t>(p) * count + q], aqq - app);
    const double c = std::cos(angle), s = std::sin(angle);
    for (uint32_t k = 0; k < count; ++k) {
      if (k != p && k != q) {
        const double kp = gram[static_cast<size_t>(k) * count + p],
                     kq = gram[static_cast<size_t>(k) * count + q];
        gram[static_cast<size_t>(k) * count + p] =
            gram[static_cast<size_t>(p) * count + k] = c * kp - s * kq;
        gram[static_cast<size_t>(k) * count + q] =
            gram[static_cast<size_t>(q) * count + k] = s * kp + c * kq;
      }
      const double vp = vectors[static_cast<size_t>(k) * count + p],
                   vq = vectors[static_cast<size_t>(k) * count + q];
      vectors[static_cast<size_t>(k) * count + p] = c * vp - s * vq;
      vectors[static_cast<size_t>(k) * count + q] = s * vp + c * vq;
    }
    gram[static_cast<size_t>(p) * count + p] =
        c * c * app - 2 * s * c * gram[static_cast<size_t>(p) * count + q] +
        s * s * aqq;
    gram[static_cast<size_t>(q) * count + q] =
        s * s * app + 2 * s * c * gram[static_cast<size_t>(p) * count + q] +
        c * c * aqq;
    gram[static_cast<size_t>(p) * count + q] =
        gram[static_cast<size_t>(q) * count + p] = 0;
  }
  if (!diagonalized) {
    error = "distance matrix eigendecomposition did not converge";
    return false;
  }
  std::vector<uint32_t> order(count);
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    return gram[static_cast<size_t>(a) * count + a] >
           gram[static_cast<size_t>(b) * count + b];
  });
  const double largestEigenvalue =
      gram[static_cast<size_t>(order[0]) * count + order[0]];
  if (!(largestEigenvalue > 0) ||
      gram[static_cast<size_t>(order[1]) * count + order[1]] <
          largestEigenvalue * 1e-10) {
    error = "distance matrix represents coincident or collinear targets";
    return false;
  }
  problem.phantom.assign(count, Vec3{});
  for (uint32_t axis = 0; axis < 3; ++axis) {
    const uint32_t eigenIndex = order[axis];
    const double eigenvalue =
        gram[static_cast<size_t>(eigenIndex) * count + eigenIndex];
    const double length = std::sqrt(std::max(0.0, eigenvalue)) * maxDistance;
    for (uint32_t ball = 0; ball < count; ++ball)
      problem.phantom[ball][axis] =
          vectors[static_cast<size_t>(ball) * count + eigenIndex] * length;
  }
  double squaredError = 0;
  problem.distanceMaxAbsMm = 0;
  for (uint32_t row = 0; row < count; ++row)
    for (uint32_t col = 0; col < row; ++col) {
      const double delta = norm(problem.phantom[row] - problem.phantom[col]) -
                           distances[static_cast<size_t>(row) * count + col];
      squaredError += delta * delta;
      problem.distanceMaxAbsMm =
          std::max(problem.distanceMaxAbsMm, std::abs(delta));
    }
  const uint32_t pairCount = count * (count - 1) / 2;
  problem.distanceRmsMm = std::sqrt(squaredError / pairCount);
  if (!std::isfinite(problem.distanceMaxAbsMm) ||
      problem.distanceMaxAbsMm > toleranceMm + maxDistance * 1e-12) {
    error = "distance matrix cannot be reconstructed as a 3D rigid target "
            "within the requested tolerance";
    return false;
  }

  std::vector<double> meanHeight(count, 0.0), observations(count, 0.0);
  for (const auto &sample : problem.samples) {
    const double y = -(sample.v - (problem.config.ImageHeight - 1) * .5) *
                     problem.config.PySize;
    meanHeight[sample.ball] += y;
    observations[sample.ball] += 1;
  }
  double averageHeight = 0;
  for (uint32_t ball : problem.initializationBalls) {
    if (observations[ball] == 0) {
      error = "each initialization target requires at least one measured frame";
      return false;
    }
    meanHeight[ball] /= observations[ball];
    averageHeight += meanHeight[ball] / problem.initializationBalls.size();
  }
  Vec3 axis{};
  for (int dimension = 0; dimension < 3; ++dimension) {
    double variance = 0, covariance = 0;
    for (uint32_t ball : problem.initializationBalls) {
      variance +=
          problem.phantom[ball][dimension] * problem.phantom[ball][dimension];
      covariance +=
          problem.phantom[ball][dimension] * (meanHeight[ball] - averageHeight);
    }
    if (variance > largestEigenvalue * maxDistance * maxDistance * 1e-10)
      axis[dimension] = covariance / variance;
  }
  if (!(norm(axis) > 1e-8)) {
    error = "target trajectories do not determine a stable axial orientation";
    return false;
  }
  const Vec3 ez = unit(axis),
             seed = std::abs(ez.x) < .8 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
  const Vec3 ex = unit(seed - ez * dot(seed, ez)), ey = cross(ez, ex);
  for (Vec3 &point : problem.phantom)
    point = {dot(point, ex), dot(point, ey), dot(point, ez)};
  problem.distanceBased = true;
  error.clear();
  return true;
}

bool buildTwoBallShape(Problem& problem,double distanceMm,std::string& error){
    if(!(distanceMm>0)||!std::isfinite(distanceMm)){error="ball center distance must be finite and positive";return false;}
    double means[2][2]{};uint32_t counts[2]{};
    for(const auto& sample:problem.samples){means[sample.ball][0]-=(sample.u-(problem.config.ImageWidth-1)*0.5)*problem.config.PxSize;means[sample.ball][1]-=(sample.v-(problem.config.ImageHeight-1)*0.5)*problem.config.PySize;++counts[sample.ball];}
    for(int ball=0;ball<2;++ball){means[ball][0]/=counts[ball];means[ball][1]/=counts[ball];}
    const double deltaY=means[1][1]-means[0][1],deltaX=means[1][0]-means[0][0];
    if(std::hypot(deltaX,deltaY)<1e-6){error="mean endpoint projections are coincident; the supplied distance is unobservable";return false;}
    const double axialSign=deltaY<=0?1.0:-1.0;
    problem.phantom[0]={0,0,-axialSign*distanceMm*0.5};
    problem.phantom[1]={0,0, axialSign*distanceMm*0.5};
    error.clear();return true;
}

bool estimateInitialGeometry(const Problem &problem, InitialEstimate &out,
                             std::string &error) {
  if (problem.ballCount != 2 && problem.initializationBalls.size() < 3) {
    error = "at least 3 high-coverage target trajectories are required for "
            "multi-ball initialization";
    return false;
  }
  constexpr int gridCount = 4001;
  const double span = pi / 6;
  double bestEta = 0, bestSpread = INFINITY;
  Extrema best{};
  for (int i = 0; i < gridCount; ++i) {
    const double eta = -span + 2 * span * i / (gridCount - 1);
    Extrema value{};
    if (!getExtrema(problem, eta, value))
      continue;
    double minimumMid = INFINITY;
    double maximumMid = -INFINITY;
    for (const uint32_t ball : problem.initializationBalls) {
      minimumMid = std::min(minimumMid, value.sMid[ball]);
      maximumMid = std::max(maximumMid, value.sMid[ball]);
    }
    const double spread = maximumMid - minimumMid;
    if (spread < bestSpread) {
      bestSpread = spread;
      bestEta = eta;
      best = value;
    }
  }
  if (!std::isfinite(bestSpread)) {
    error = "ball trajectories lack a measurable projected rotation axis";
    return false;
  }
  double minimumAmplitude = INFINITY;
  double maximumAmplitude = -INFINITY;
  for (const uint32_t ball : problem.initializationBalls) {
    minimumAmplitude = std::min(minimumAmplitude, best.sAmp[ball]);
    maximumAmplitude = std::max(maximumAmplitude, best.sAmp[ball]);
  }
  if (bestSpread >
      std::max(2.0, 0.08 * (maximumAmplitude - minimumAmplitude))) {
    error = "ball trajectories do not share a stable projected rotation axis";
    return false;
  }
  double u0 = 0, wMid = 0, zMean = 0;
  for (const uint32_t ball : problem.initializationBalls) {
    const double divisor = static_cast<double>(problem.initializationBalls.size());
    u0 += best.sMid[ball] / divisor;
    wMid += best.wMid[ball] / divisor;
    zMean += problem.phantom[ball].z / divisor;
  }
  std::vector<double> dz(problem.ballCount);
  for (uint32_t ball = 0; ball < problem.ballCount; ++ball)
    dz[ball] = problem.phantom[ball].z - zMean;
  ResidualFunction equations = [&](const double *q, double *r) {
    const double sod = q[0], sdd = q[1], w0 = q[2], center = q[3];
    for (size_t index = 0; index < problem.initializationBalls.size(); ++index) {
      const uint32_t ball = problem.initializationBalls[index];
      const double h = dz[ball] + center,
                   denom = std::abs(best.wMid[ball] - w0);
      double orbit = denom > 1e-9 ? sod * best.wAmp[ball] / denom : sod * .98;
      orbit = std::clamp(orbit, 1e-3, sod * .98);
      const double k2 = std::max(sod * sod - orbit * orbit, 1e-9),
                   k = std::sqrt(k2);
      r[index] = sdd * orbit / k - best.sAmp[ball];
      r[problem.initializationBalls.size() + index] =
          sdd * h * orbit / k2 - (h >= 0 ? 1 : -1) * best.wAmp[ball];
    }
  };
  double bestCost = INFINITY, bestParameters[4]{};
  for (double sodStart : {30.0, 55.0, 100.0, 200.0})
    for (double sddStart : {250.0, 500.0, 800.0, 1200.0})
      for (double centerStart : {-30.0, 0.0, 30.0}) {
        double q[4] = {sodStart, sddStart, wMid, centerStart};
        LmOptions options;
        options.maxIterations = 300;
        const auto report = levenbergMarquardt(
            equations, static_cast<int>(problem.initializationBalls.size()) * 2,
            4, q, options);
        if (report.cost < bestCost && q[0] > 0 && q[1] > q[0]) {
          bestCost = report.cost;
          std::copy(q, q + 4, bestParameters);
        }
      }
  if (!std::isfinite(bestCost)) {
    error = "analytic ball trajectory initialization failed";
    return false;
  }
  out.sod = bestParameters[0];
  out.sdd = bestParameters[1];
  out.pierceX = u0 * std::cos(bestEta) - bestParameters[2] * std::sin(bestEta);
  out.pierceY = -u0 * std::sin(bestEta) - bestParameters[2] * std::cos(bestEta);
  out.axisInPlaneDeg = bestEta * 180 / pi;
  return true;
}

Unpacked unpack(const double* p){return {{p[0],p[1],p[2]},{p[3],0,p[4]},unit({p[5],1,p[6]}),{p[7],p[8],p[9]},{p[10],p[11],p[12]}};}

void residuals(const Problem &problem, const double *parameters,
               double *outResiduals) {
  const Unpacked g = unpack(parameters);
  const Mat3 pose = rodrigues(g.phantomRotation);
  std::vector<Vec3> q(problem.ballCount);
  for (uint32_t ball = 0; ball < problem.ballCount; ++ball)
    q[ball] = pose * problem.phantom[ball] + g.phantomTranslation;
  const size_t count = problem.samples.size();
  for (size_t i = 0; i < count; ++i) {
    const auto &sample = problem.samples[i];
    const Vec3 p = rotate(q[sample.ball] - g.axisPoint, g.axisDirection,
                          problem.angles[sample.frameIndex]) +
                   g.axisPoint;
    const double scale = g.source.z / (g.source.z - p.z);
    const double x = g.source.x + scale * (p.x - g.source.x),
                 y = g.source.y + scale * (p.y - g.source.y);
    const double u =
        (problem.config.ImageWidth - 1) * 0.5 - x / problem.config.PxSize;
    const double v =
        (problem.config.ImageHeight - 1) * 0.5 - y / problem.config.PySize;
    outResiduals[i] = u - sample.u;
    outResiduals[count + i] = v - sample.v;
  }
}

ResidualFunction makeResidual(const Problem& problem){return [&problem](const double* p,double* r){residuals(problem,p,r);};}

bool fitGeometry(const Problem &problem, const InitialEstimate &initial,
                 int startCount, FitResult &out, std::string &error) {
  error.clear();
  if (startCount <= 0)
    startCount = 48;
  Mat3 frame{};
  if (problem.ballCount == 2) {
    const Vec3 direction = unit(problem.phantom[1] - problem.phantom[0]);
    const Vec3 seed =
        std::abs(direction.x) < .8 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    const Vec3 ex = unit(seed - direction * dot(seed, direction)),
               ey = cross(direction, ex);
    for (int j = 0; j < 3; ++j) {
      frame.m[j][0] = ex[j];
      frame.m[j][1] = ey[j];
      frame.m[j][2] = direction[j];
    }
  } else {
    frame.m[0][0] = 1;
    frame.m[0][1] = 0;
    frame.m[0][2] = 0;
    frame.m[1][0] = 0;
    frame.m[1][1] = 0;
    frame.m[1][2] = 1;
    frame.m[2][0] = 0;
    frame.m[2][1] = -1;
    frame.m[2][2] = 0;
  }
  Vec3 targetCenter{};
  for (const auto &point : problem.phantom)
    targetCenter = targetCenter + point / problem.ballCount;
  if (problem.ballCount > 2) {
    std::vector<double> matrix, values;
    matrix.reserve(problem.ballCount * 3);
    values.reserve(problem.ballCount);
    for (const auto &point : problem.phantom) {
      matrix.insert(matrix.end(), {point.x, point.y, 1.0});
      values.push_back(point.x * point.x + point.y * point.y);
    }
    double circle[3]{};
    if (solveLeastSquares(matrix, values, static_cast<int>(problem.ballCount),
                          3, circle)) {
      targetCenter.x = circle[0] * .5;
      targetCenter.y = circle[1] * .5;
    }
  }
  const Vec3 sourceSeed{initial.pierceX, initial.pierceY, initial.sdd};
  const Vec3 axisSeed{initial.pierceX, 0, initial.sdd - initial.sod};
  const int mirrorCount = problem.distanceBased ? 2 : 1;
  const int axialSignCount =
      problem.ballCount > 2 && !problem.distanceBased ? 2 : 1;
  std::vector<StartGuess> starts;
  starts.reserve(
      static_cast<size_t>(startCount * mirrorCount * axialSignCount));
  for (int mirror : {1, -1}) {
    if (mirror < 0 && !problem.distanceBased)
      continue;
    for (int axialSign : {1, -1}) {
      if (axialSign < 0 && axialSignCount == 1)
        continue;
      for (int i = 0; i < startCount; ++i) {
        const double theta = 2 * pi * i / startCount, c = std::cos(theta),
                     s = std::sin(theta);
        Mat3 ry{};
        ry.m[0][0] = c;
        ry.m[0][2] = s;
        ry.m[1][1] = 1;
        ry.m[2][0] = -s;
        ry.m[2][2] = c;
        Mat3 axialFlip{};
        axialFlip.m[1][1] = static_cast<double>(axialSign);
        axialFlip.m[2][2] = static_cast<double>(axialSign);
        const Mat3 base = ry * frame * axialFlip;
        double trace = (base.trace() - 1) * .5;
        trace = std::clamp(trace, -1.0, 1.0);
        const double angle = std::acos(trace);
        const Vec3 skew{base.m[2][1] - base.m[1][2],
                        base.m[0][2] - base.m[2][0],
                        base.m[1][0] - base.m[0][1]};
        Vec3 w = norm(skew) > 1e-9 ? skew * (angle / norm(skew)) : Vec3{};
        StartGuess guess{};
        auto &p = guess.parameters;
        p[0] = sourceSeed.x;
        p[1] = sourceSeed.y;
        p[2] = sourceSeed.z;
        p[3] = axisSeed.x;
        p[4] = axisSeed.z;
        p[5] = p[6] = 0;
        p[7] = w.x;
        p[8] = w.y;
        p[9] = w.z;
        const Vec3 center = base * Vec3{targetCenter.x * mirror, targetCenter.y,
                                        targetCenter.z};
        p[10] = axisSeed.x - center.x;
        p[11] = -center.y;
        p[12] = axisSeed.z - center.z;
        guess.startAngleDeg = theta * 180 / pi;
        guess.shapeMirror = mirror;
        starts.push_back(guess);
      }
    }
  }
  const int residualCount = static_cast<int>(problem.samples.size() * 2);
  double best = INFINITY;
  size_t bestIndex = static_cast<size_t>(-1);
  bool any = false;
  Problem mirrored = problem;
  for (auto &q : mirrored.phantom)
    q.x = -q.x;
  const auto normal = makeResidual(problem), reflected = makeResidual(mirrored);
  for (size_t index = 0; index < starts.size(); ++index) {
    auto p = starts[index].parameters;
    const auto &residual = starts[index].shapeMirror < 0 ? reflected : normal;
    LmOptions options;
    options.maxIterations = 600;
    const auto report =
        levenbergMarquardt(residual, residualCount, 13, p.data(), options);
    if (!report.converged ||
        !physical(problem, p.data(), starts[index].shapeMirror) ||
        !std::isfinite(report.rms))
      continue;
    if (report.rms < best) {
      best = report.rms;
      bestIndex = index;
      out.parameters = p;
      out.rms = report.rms;
      any = true;
    }
  }
  if (!any) {
    error = "no physical ball geometry solution converged";
    return false;
  }
  out.bestStartAngleDeg = starts[bestIndex].startAngleDeg;
  out.shapeMirror = starts[bestIndex].shapeMirror;
  return true;
}

bool convertToReconGeometry(const FitResult& fit,GeometryResult& out,std::string& error){
    error.clear();const Unpacked g=unpack(fit.parameters.data());
    const double dnorm=norm(g.axisDirection);if(!(dnorm>1e-12)){error="invalid fitted axis direction";return false;}
    const Vec3 d=g.axisDirection/dnorm;
    if(std::abs(d.y)<1e-8){error="fitted rotation axis is parallel to FDK reference midplane";return false;}
    const Vec3 reference=g.axisPoint+d*((g.source.y-g.axisPoint.y)/d.y);
    const double h=reference.x-g.source.x,depth=g.source.z-reference.z;
    if(!(g.source.z>0&&depth>0)){error="fitted source/axis reference has invalid orientation for FDK";return false;}
    const Vec3 dNew{d.x,-d.z,d.y};
    const double axisX=std::asin(std::clamp(-dNew.y,-1.0,1.0));
    const double axisY=std::atan2(dNew.x,dNew.z);
    const Vec3 sourceNew{0,-depth,0},referenceNew{h,0,0};
    const Vec3 perpendicular=(referenceNew-sourceNew)-dNew*dot(referenceNew-sourceNew,dNew);
    if(!(perpendicular.y>1e-9)){error="central ray does not point toward the FDK detector plane";return false;}
    const Vec3 piercing=sourceNew+perpendicular*(g.source.z/perpendicular.y);
    const Vec3 detectorCenter{-g.source.x,reference.z,-g.source.y};
    out.SOD=std::hypot(h,depth);out.SDD=g.source.z;
    out.DetectorOffsetH=detectorCenter.x-piercing.x;
    out.DetectorOffsetV=detectorCenter.z-piercing.z;
    out.AxisOffsetH=h;out.AxisRotateX=axisX*180/pi;out.AxisRotateY=axisY*180/pi;
    if(!(out.SDD>out.SOD&&out.SOD>0)||!std::isfinite(out.DetectorOffsetH)||!std::isfinite(out.DetectorOffsetV)){
        error="converted VGPro FDK geometry is invalid";return false;
    }
    return true;
}
void calculateQuality(const Problem& problem,const FitResult& fit,CalibResult& out){
    std::vector<double> r(problem.samples.size()*2);residuals(problem,fit.parameters.data(),r.data());
    double sum=0,maxAbs=0,ballSum[2]={0,0};size_t counts[2]={0,0};
    for(size_t i=0;i<problem.samples.size();++i){const double eu=r[i],ev=r[problem.samples.size()+i],sq=eu*eu+ev*ev;sum+=sq;maxAbs=std::max({maxAbs,std::abs(eu),std::abs(ev)});ballSum[problem.samples[i].ball]+=sq;++counts[problem.samples[i].ball];}
    out.sampleCount=static_cast<uint32_t>(problem.samples.size());out.rmsPx=std::sqrt(sum/(2.0*problem.samples.size()));out.maxAbsResidualPx=maxAbs;
    for(int ball=0;ball<2;++ball){out.ballSampleCount[ball]=static_cast<uint32_t>(counts[ball]);out.ballRmsPx[ball]=std::sqrt(ballSum[ball]/(2.0*counts[ball]));}
    std::vector<uint8_t> masks(problem.config.ImageQuantity,0);for(const auto& s:problem.samples)masks[s.frameIndex]|=static_cast<uint8_t>(1u<<s.ball);
    for(uint8_t mask:masks){if(mask==3)++out.framesWithBothBalls;else if(mask)++out.framesWithOneBall;else ++out.emptyFrames;}
}


void calculateMultiQuality(const Problem &problem, const FitResult &fit,
                           CalibMultiResult &out) {
  std::vector<double> residual(problem.samples.size() * 2);
  residuals(problem, fit.parameters.data(), residual.data());
  double sum = 0, maxAbs = 0;
  for (double value : residual) {
    sum += value * value;
    maxAbs = std::max(maxAbs, std::abs(value));
  }
  out.rmsPx = std::sqrt(sum / residual.size());
  out.maxAbsResidualPx = maxAbs;
  out.ballCount = problem.ballCount;
  out.sampleCount = static_cast<uint32_t>(problem.samples.size());
  out.distanceRmsMm = problem.distanceRmsMm;
  out.distanceMaxAbsMm = problem.distanceMaxAbsMm;
  std::vector<uint32_t> frameCounts(problem.config.ImageQuantity, 0);
  for (const auto &sample : problem.samples)
    ++frameCounts[sample.frameIndex];
  for (uint32_t count : frameCounts) {
    if (count == problem.ballCount)
      ++out.framesWithAllBalls;
    else if (count)
      ++out.framesWithSomeBalls;
    else
      ++out.emptyFrames;
  }
}

} // namespace calib
