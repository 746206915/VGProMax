#include "CalibApi.h"
#include "ReconApi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr double pi=3.1415926535897932384626433832795;
struct V3{double x,y,z;};
V3 add(V3 a,V3 b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
V3 sub(V3 a,V3 b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
V3 mul(V3 a,double k){return {a.x*k,a.y*k,a.z*k};}
double dot(V3 a,V3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
V3 cross(V3 a,V3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
V3 unit(V3 a){return mul(a,1.0/std::sqrt(dot(a,a)));}
V3 rotate(V3 v,V3 d,double angle){const double c=std::cos(angle),s=std::sin(angle);return add(add(mul(v,c),mul(cross(d,v),s)),mul(d,dot(d,v)*(1-c)));}
}

int main(){
    CalibConfig config{};
    config.PxSize=.139;config.PySize=.139;config.ImageWidth=3072;config.ImageHeight=3060;
    config.ImageQuantity=36;config.AngleExtent=360;config.RotateDirection=0;
    const double distance=5.3839;
    const V3 source{0.0,0.0,719.0},axisPoint{0.0,0.0,665.0},axis{0.0,1.0,0.0};
    std::vector<CalibCenterSample> samples;samples.reserve(config.ImageQuantity*2);
    for(uint32_t frame=0;frame<config.ImageQuantity;++frame){
        const double angle=-double(frame)*config.AngleExtent*pi/(180.0*config.ImageQuantity);
        for(uint32_t index=0;index<2;++index){
            const V3 targetPoint{10.0,index==0?-distance*.5:distance*.5,0.0};
            const V3 world=add(axisPoint,rotate(targetPoint,axis,angle));
            if(!(source.z>world.z))return 2;
            const double scale=source.z/(source.z-world.z);
            const double x=source.x+scale*(world.x-source.x),y=source.y+scale*(world.y-source.y);
            const double u=(config.ImageWidth-1)*.5-x/config.PxSize,v=(config.ImageHeight-1)*.5-y/config.PySize;
            samples.push_back({frame,index,u,v});
        }
    }
    CalibResult result{};
    const CalibStatus status=Calib_Run(&config,distance,samples.data(),samples.size(),&result);
    if(status!=CALIB_SUCCESS){std::printf("Calib_Run failed %d: %s\n",status,Calib_GetLastError());return 3;}
    std::printf("rms %.6f px max %.6f px samples %u SOD %.6f SDD %.6f axis %.6f %.6f off %.6f %.6f\n",
                result.rmsPx,result.maxAbsResidualPx,result.sampleCount,result.SOD,result.SDD,
                result.AxisRotateX,result.AxisRotateY,result.DetectorOffsetH,result.DetectorOffsetV);
    if(result.rmsPx>1.0||result.maxAbsResidualPx>3.0||!(result.SDD>result.SOD&&result.SOD>0))return 4;
    ReconParam recon{};
    recon.ImageHeight=config.ImageHeight;recon.ImageWidth=config.ImageWidth;
    recon.ImageFullHeight=config.ImageHeight;recon.ImageFullWidth=config.ImageWidth;
    recon.RotateDirection=config.RotateDirection;recon.StartAngle=0;
    recon.AngleExtent=static_cast<float>(config.AngleExtent);recon.ImageQuantity=config.ImageQuantity;
    recon.SDD=static_cast<float>(result.SDD);recon.SOD=static_cast<float>(result.SOD);
    recon.DetectorOffsetH=static_cast<float>(result.DetectorOffsetH);recon.DetectorOffsetV=static_cast<float>(result.DetectorOffsetV);
    recon.AxisRotateX=static_cast<float>(result.AxisRotateX);recon.AxisRotateY=static_cast<float>(result.AxisRotateY);
    recon.AxisOffsetH=static_cast<float>(result.AxisOffsetH);
    recon.PxSize=static_cast<float>(config.PxSize);recon.PySize=static_cast<float>(config.PySize);
    recon.Rxn=recon.Ryn=recon.Rzn=8;recon.RxStep=recon.RyStep=recon.RzStep=1.0f;
    ReconHandle handle=nullptr;const ReconResult reconStatus=Recon_Create(&recon,false,&handle);
    if(reconStatus!=RECON_SUCCESS){std::printf("Recon_Create rejected calibrated geometry: %d %s\n",reconStatus,Recon_GetLastError(nullptr));return 5;}
    Recon_Destroy(handle);
    std::puts("FDKRecon accepted calibrated geometry");
    return 0;
}
