#pragma once

#include "CalibApi.h"
#include "CalibMath.h"

#include <array>
#include <string>
#include <vector>

namespace calib {

struct Sample {
    uint32_t frameIndex=0;
    uint32_t ball=0;
    double u=0.0;
    double v=0.0;
};

struct Problem {
    CalibConfig config{};
    uint32_t ballCount=2;
    std::vector<Vec3> phantom = std::vector<Vec3>(2);
    bool distanceBased=false;
    double distanceRmsMm=0.0;
    double distanceMaxAbsMm=0.0;
    std::vector<double> angles;
    std::vector<uint32_t> initializationBalls;
    std::vector<Sample> samples;
};

struct Unpacked {
    Vec3 source;
    Vec3 axisPoint;
    Vec3 axisDirection;
    Vec3 phantomRotation;
    Vec3 phantomTranslation;
};

struct InitialEstimate {
    double sod=0.0;
    double sdd=0.0;
    double pierceX=0.0;
    double pierceY=0.0;
    double axisInPlaneDeg=0.0;
};

struct FitResult {
    std::array<double,13> parameters{};
    double rms=0.0;
    double bestStartAngleDeg=0.0;
    int shapeMirror=1;
};

enum class ProblemBuildError { None, InvalidArgument, NotEnoughSamples };

struct GeometryResult {
    double SDD=0.0;
    double SOD=0.0;
    double DetectorOffsetH=0.0;
    double DetectorOffsetV=0.0;
    double AxisRotateX=0.0;
    double AxisRotateY=0.0;
    double AxisOffsetH=0.0;
};

bool buildProblem(const CalibConfig& config,const CalibCenterSample* samples,size_t sampleCount,
                  Problem& out,std::string& error,
                  ProblemBuildError* status=nullptr);
bool buildTwoBallShape(Problem& problem,double distanceMm,std::string& error);
bool buildMultiProblem(const CalibConfig& config,uint32_t ballCount,
                       const CalibCenterSample* samples,size_t sampleCount,
                       Problem& out,std::string& error,
                       ProblemBuildError* status=nullptr);
bool buildMultiProblemSparse(const CalibConfig& config,uint32_t ballCount,
                             const CalibCenterSample* samples,size_t sampleCount,
                             Problem& out,std::string& error,
                             ProblemBuildError* status=nullptr);
bool buildMultiShape(Problem& problem,const CalibTargetPoint* targets,std::string& error);
bool buildDistanceShape(Problem& problem,const double* distances,double toleranceMm,std::string& error);
bool estimateInitialGeometry(const Problem& problem,InitialEstimate& out,std::string& error);
Unpacked unpack(const double* parameters);
void residuals(const Problem& problem,const double* parameters,double* outResiduals);
ResidualFunction makeResidual(const Problem& problem);
bool fitGeometry(const Problem& problem,const InitialEstimate& initial,int startCount,FitResult& out,std::string& error);
bool convertToReconGeometry(const FitResult& fit,GeometryResult& out,std::string& error);
void calculateQuality(const Problem& problem,const FitResult& fit,CalibResult& out);
void calculateMultiQuality(const Problem& problem,const FitResult& fit,CalibMultiResult& out);

} // namespace calib
