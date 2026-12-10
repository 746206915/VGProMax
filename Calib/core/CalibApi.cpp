#include "CalibApi.h"
#include "CalibModel.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <string>
#include <vector>

namespace {
thread_local std::string lastError;

CalibStatus fail(CalibStatus code,const char* message){lastError=message;return code;}

} // namespace

CALIB_API CalibStatus CALIB_CALL Calib_Run(const CalibConfig* config,double ballCenterDistanceMm,
                                            const CalibCenterSample* samples,size_t sampleCount,
                                            CalibResult* outResult){
    if(outResult)*outResult=CalibResult{};
    if(!config||!samples||!sampleCount||!outResult)return fail(CALIB_INVALID_ARGUMENT,"null config, samples, or result");
    try{
        calib::Problem problem;std::string error;
        if(!calib::buildProblem(*config,samples,sampleCount,problem,error))
            return fail(error.find("8 measured")!=std::string::npos?CALIB_NOT_ENOUGH_SAMPLES:CALIB_INVALID_ARGUMENT,error.c_str());
        if(!calib::buildTwoBallShape(problem,ballCenterDistanceMm,error))return fail(CALIB_INVALID_ARGUMENT,error.c_str());
        calib::InitialEstimate initial{};
        if(!calib::estimateInitialGeometry(problem,initial,error))return fail(CALIB_NOT_CONVERGED,error.c_str());
        calib::FitResult fit{};
        if(!calib::fitGeometry(problem,initial,48,fit,error))return fail(CALIB_NOT_CONVERGED,error.c_str());
        calib::GeometryResult geometry{};
        if(!calib::convertToReconGeometry(problem,fit,geometry,error))return fail(CALIB_NUMERICAL_ERROR,error.c_str());
        CalibResult result{};
        result.SDD=geometry.SDD;result.SOD=geometry.SOD;result.DetectorOffsetH=geometry.DetectorOffsetH;
        result.DetectorOffsetV=geometry.DetectorOffsetV;result.AxisRotateX=geometry.AxisRotateX;
        result.AxisRotateY=geometry.AxisRotateY;result.AxisOffsetH=geometry.AxisOffsetH;
        calib::calculateQuality(problem,fit,result);
        *outResult=result;lastError.clear();return CALIB_SUCCESS;
    }catch(const std::bad_alloc&){return fail(CALIB_NUMERICAL_ERROR,"out of memory");}
    catch(const std::exception& exception){return fail(CALIB_NUMERICAL_ERROR,exception.what());}
    catch(...){return fail(CALIB_NUMERICAL_ERROR,"unknown calibration failure");}
}

CALIB_API const char* CALIB_CALL Calib_GetLastError(void){return lastError.c_str();}
