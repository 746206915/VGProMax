#include "ReconGeometry.h"

namespace recon {
namespace {
struct BpVec {float x,y,z;};
BpVec operator+(BpVec a,BpVec b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
BpVec operator-(BpVec a,BpVec b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
BpVec operator*(BpVec a,float s){return {a.x*s,a.y*s,a.z*s};}
float bpDot(BpVec a,BpVec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
BpVec bpCross(BpVec a,BpVec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
BpVec bpRotate(BpVec v,BpVec axis,float angle){
    const float c=std::cos(angle),s=std::sin(angle);
    return v*c+bpCross(axis,v)*s+axis*(bpDot(axis,v)*(1.0f-c));
}
BpVec bpEuler(BpVec v,float x,float y,float z){
    v=bpRotate(v,{1,0,0},x);v=bpRotate(v,{0,1,0},y);return bpRotate(v,{0,0,1},z);
}
float bpFloat(double value){
    if(!(std::abs(value)<=std::numeric_limits<float>::max()))
        throw std::invalid_argument("backprojection geometry exceeds Float32 range");
    return static_cast<float>(value);
}
BpVec bpVector(V3 v){return {bpFloat(v.x),bpFloat(v.y),bpFloat(v.z)};}

#if defined(FDKRECON_LEGACY_FFT_PADDING)
constexpr bool kUseLegacyFftPadding=true;
#else
constexpr bool kUseLegacyFftPadding=false;
#endif

uint32_t filterFftLength(uint32_t width){
    const uint64_t padded=kUseLegacyFftPadding?uint64_t(width)*2u:uint64_t(width);
    const uint64_t required=std::max<uint64_t>(64u,padded);
    if(required>0x80000000ull)throw std::invalid_argument("FFT length overflow");
    // 2026-12-02 RTX 4060 U16 full-volume gate: 4096 vs legacy 8192
    // max abs 1.5585e-3, RMS 4.4281e-4, correlation 0.9999697;
    // output 8-voxel boundary RMS/interior RMS ratio was 0.914.
    return nextPow2(static_cast<uint32_t>(required));
}
}

Geometry::Geometry(const ReconParam& p,bool enableParkerWeighting){
    const float values[]={p.StartAngle,p.AngleExtent,p.SDD,p.SOD,p.DetectorOffsetH,p.DetectorOffsetV,
        p.AxisRotateX,p.AxisRotateY,p.AxisOffsetH,p.PxSize,p.PySize,p.RxStep,p.RyStep,p.RzStep,
        p.VoxelxOffset,p.VoxelyOffset,p.VoxelzOffset,p.VoxelxRotate,p.VoxelyRotate,p.VoxelzRotate};
    for(float x:values)if(!std::isfinite(x))throw std::invalid_argument("non-finite parameter");
    if(p.ImageWidth<2||p.ImageHeight<2||p.ImageWidth!=p.ImageFullWidth||p.ImageHeight!=p.ImageFullHeight)
        throw std::invalid_argument("full detector dimensions required; projection ROI is unsupported");
    if(!p.ImageQuantity||!p.Rxn||!p.Ryn||!p.Rzn||p.RotateDirection<0||p.RotateDirection>1||
       (p.DataType != RECON_DATA_FLOAT32 && p.DataType != RECON_DATA_UINT16))
        throw std::invalid_argument("invalid count, rotation direction or output type");
    if(!(p.SDD>p.SOD&&p.SOD>0&&p.PxSize>0&&p.PySize>0&&p.AngleExtent>0&&p.RxStep>0&&p.RyStep>0&&p.RzStep>0))
        throw std::invalid_argument("distances, angle extent and voxel/pixel steps must be positive; SDD > SOD");
    if(!(std::abs(p.AxisOffsetH)<p.SOD))throw std::invalid_argument("abs(AxisOffsetH) must be less than center-distance SOD");
    rawPixels=checked(p.ImageWidth,p.ImageHeight);
    checked(checked(rawPixels,p.ImageQuantity),sizeof(uint16_t));
    voxels=checked(checked(p.Rxn,p.Ryn),p.Rzn);checked(voxels,sizeof(float));
    double ax=p.AxisRotateX*pi/180,ay=p.AxisRotateY*pi/180;
    const V3 axis=unit(euler({0,0,1},ax,ay,0));
    if(!(axis.z>1e-4))throw std::invalid_argument("axis must point toward nominal +Z and intersect the reference midplane");
    double beamDepth=std::sqrt(double(p.SOD)*p.SOD-double(p.AxisOffsetH)*p.AxisOffsetH);
    const V3 source{0,-beamDepth,0},axisPoint{p.AxisOffsetH,0,0};
    V3 foot=axisPoint+axis*dot(source-axisPoint,axis);
    const double filterAxisDistance=norm(foot-source);
    const V3 ray=unit(foot-source);
    if(!(ray.y>1e-4))throw std::invalid_argument("central ray cannot intersect detector");
    const double filterDistance=p.SDD/ray.y;
    const V3 u=unit(cross(ray,axis)),v=axis;
    // Physical detector y = source.y + SDD. Columns and rows increase toward -X/-Z,
    // matching the existing project's SX=SY=-1 convention after a proper axis change.
    // Public offsets are detector-center minus central-ray piercing point,
    // not detector-center coordinates relative to the source frame.
    V3 piercing=source+ray*filterDistance;
    V3 detector=piercing+V3{p.DetectorOffsetH,0,p.DetectorOffsetV};
    double umin=std::numeric_limits<double>::infinity(),umax=-umin,vmin=umin,vmax=-umin;
    for(unsigned col:{0u,p.ImageWidth-1})for(unsigned row:{0u,p.ImageHeight-1}){
        V3 pt=detector+V3{-(double(col)-(p.ImageWidth-1)*.5)*p.PxSize,0,
            -(double(row)-(p.ImageHeight-1)*.5)*p.PySize};
        V3 e=pt-source;double l=dot(ray,e);
        if(!(l>1e-6))throw std::invalid_argument("detector crosses source plane in ideal geometry");
        double pu=filterDistance*dot(e,u)/l,pv=filterDistance*dot(e,v)/l;
        umin=std::min(umin,pu);umax=std::max(umax,pu);vmin=std::min(vmin,pv);vmax=std::max(vmax,pv);
    }
    // Align the ideal-grid phase to the native detector-center pixel lattice.
    // Round each lower coverage bound outward so every projected physical
    // detector corner remains covered after the origin snap.
    const double detectorCenterCol=(double(p.ImageWidth)-1.0)*0.5;
    const double detectorCenterRow=(double(p.ImageHeight)-1.0)*0.5;
    const double originIndexCol=std::ceil(detectorCenterCol-umin/double(p.PxSize));
    const double originIndexRow=std::ceil(detectorCenterRow-vmin/double(p.PySize));
    umin=(detectorCenterCol-originIndexCol)*double(p.PxSize);
    vmin=(detectorCenterRow-originIndexRow)*double(p.PySize);
    double nw=std::ceil((umax-umin)/p.PxSize-1e-10)+1,nh=std::ceil((vmax-vmin)/p.PySize-1e-10)+1;
    if(!(nw>=2&&nh>=2&&nw<0x40000000&&nh<0x40000000))throw std::invalid_argument("ideal detector dimensions overflow");
    width=uint32_t(nw);height=uint32_t(nh);
    fftLength=filterFftLength(width);
    size_t count=checked(width,height);checked(checked(fftLength,height),sizeof(std::complex<double>));
    lutCol.resize(count);lutRow.resize(count);weight.resize(count);
    parallel(height,[&](uint32_t lo,uint32_t hi){for(uint32_t row=lo;row<hi;++row)for(uint32_t col=0;col<width;++col){
        double pu=umin+col*double(p.PxSize),pv=vmin+row*double(p.PySize);
        V3 e=ray*filterDistance+u*pu+v*pv;
        size_t i=size_t(row)*width+col;
        if(!(e.y>1e-9)){lutCol[i]=lutRow[i]=-1;weight[i]=0;continue;}
        V3 hit=source+e*(p.SDD/e.y);
        lutCol[i]=float((p.ImageWidth-1)*.5-(hit.x-detector.x)/p.PxSize);
        lutRow[i]=float((p.ImageHeight-1)*.5-(hit.z-detector.z)/p.PySize);
        weight[i]=float(filterDistance/std::sqrt(filterDistance*filterDistance+pu*pu+pv*pv));
    }});

    parkerEnabled=enableParkerWeighting&&p.AngleExtent<360.0f;
    if(parkerEnabled){
        const double gammaMax=std::atan(std::max(std::abs(umin),std::abs(umax))/filterDistance);
        const double extent=double(p.AngleExtent)*pi/180.0;
        if(extent+1e-10<pi+2.0*gammaMax)
            throw std::invalid_argument("Parker weighting requires AngleExtent >= 180 degrees + twice the maximum fan angle");
        parkerWeights.resize(checked(p.ImageQuantity,width));
        const double alpha=(extent-pi)*0.5;
        const double betaStep=extent/double(p.ImageQuantity);
        const double directionSign=p.RotateDirection==1?1.0:-1.0;
        for(uint32_t frame=0;frame<p.ImageQuantity;++frame){
            const double beta=double(frame)*betaStep;
            for(uint32_t col=0;col<width;++col){
                const double detectorU=umin+double(col)*double(p.PxSize);
                if(detectorU<umin||detectorU>umax){
                    parkerWeights[size_t(frame)*width+col]=0.0f;
                    continue;
                }
                const double gamma=directionSign*std::atan2(detectorU,filterDistance);
                double parker=0.0;
                if(beta>=0.0&&beta<2.0*(alpha-gamma)){
                    const double s=std::sin((pi/2.0)*beta/(2.0*(alpha-gamma)));
                    parker=2.0*s*s;
                }else if(beta<=pi-2.0*gamma){
                    parker=2.0;
                }else if(beta<pi+2.0*alpha){
                    const double s=std::sin((pi/2.0)*(pi+2.0*alpha-beta)/(2.0*(alpha+gamma)));
                    parker=2.0*s*s;
                }
                parkerWeights[size_t(frame)*width+col]=static_cast<float>(parker);
            }
        }
    }

    // Preserve the filter grid and remap above. Narrow the common calibrated
    // detector geometry once, then generate all backprojection values in FP32.
    axisDistance=bpFloat(filterAxisDistance);idealDistance=bpFloat(filterDistance);
    u0=bpFloat(umin);v0=bpFloat(vmin);px=static_cast<float>(p.PxSize);py=static_cast<float>(p.PySize);
    const auto src=bpVector(source),pivot=bpVector(axisPoint),tilt=bpVector(axis);
    const auto beam=bpVector(ray),ud=bpVector(u),vd=bpVector(v);
    constexpr float radians=static_cast<float>(pi/180.0);
    const float tax=static_cast<float>(p.AxisRotateX)*radians,tay=static_cast<float>(p.AxisRotateY)*radians;
    const float rx=static_cast<float>(p.VoxelxRotate)*radians,ry=static_cast<float>(p.VoxelyRotate)*radians,
                rz=static_cast<float>(p.VoxelzRotate)*radians;
    const BpVec ex=bpEuler(bpEuler({1,0,0},tax,tay,0.0f),rx,ry,rz)*static_cast<float>(p.RxStep);
    const BpVec ey=bpEuler(bpEuler({0,1,0},tax,tay,0.0f),rx,ry,rz)*static_cast<float>(p.RyStep);
    const BpVec ez=bpEuler(tilt,rx,ry,rz)*static_cast<float>(p.RzStep);
    const BpVec center=pivot+BpVec{static_cast<float>(p.VoxelxOffset),static_cast<float>(p.VoxelyOffset),static_cast<float>(p.VoxelzOffset)};
    const BpVec origin=center-ex*(static_cast<float>(p.Rxn-1)*0.5f)-ey*(static_cast<float>(p.Ryn-1)*0.5f)-
                        ez*(static_cast<float>(p.Rzn-1)*0.5f);
    const float delta=(static_cast<float>(p.AngleExtent)*radians)/static_cast<float>(p.ImageQuantity);
    // Detector-coordinate ramp contributes 1/M. Standard full-circle FDK uses M/2.
    // Parker weighting only changes the projection data before filtering; keep
    // this global FDK scale unchanged so each redundant ray pair sums to one.
    scale=delta*(idealDistance/axisDistance)*0.5f;
    if(!std::isfinite(scale))throw std::invalid_argument("backprojection scale exceeds Float32 range");
    const float start=static_cast<float>(p.StartAngle)*radians;
    // Apply the sign in floating point. In particular, never multiply -1 by
    // an unsigned frame number before the conversion (wraps on clockwise scans).
    const float signedDelta=p.RotateDirection==1?delta:-delta;
    coefficients.resize(p.ImageQuantity);
    for(uint32_t k=0;k<p.ImageQuantity;++k){
        const float angle=start+static_cast<float>(k)*signedDelta;
        const BpVec axes[]={pivot+bpRotate(origin-pivot,tilt,angle)-src,
            bpRotate(ex,tilt,angle),bpRotate(ey,tilt,angle),bpRotate(ez,tilt,angle)};
        auto& b=coefficients[k];
        for(unsigned j=0;j<4;++j){b[j]=bpDot(beam,axes[j]);b[4+j]=bpDot(ud,axes[j]);b[8+j]=bpDot(vd,axes[j]);}
        if(!std::all_of(b.begin(),b.end(),[](float x){return std::isfinite(x);}))
            throw std::invalid_argument("backprojection coefficients exceed Float32 range");
    }
}
}
