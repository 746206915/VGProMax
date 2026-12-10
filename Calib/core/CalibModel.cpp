#include "CalibModel.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace calib {
namespace {

struct Extrema { std::array<double,2> sAmp{},sMid{},wAmp{},wMid{}; };
struct StartGuess { std::array<double,13> parameters{}; double startAngleDeg=0.0; int shapeMirror=1; };

bool getExtrema(const Problem& problem,double eta,Extrema& out) {
    const double us=std::cos(eta),uc=-std::sin(eta),vs=std::sin(eta),vc=std::cos(eta);
    double sMin[2]={INFINITY,INFINITY},sMax[2]={-INFINITY,-INFINITY},wMin[2]={INFINITY,INFINITY},wMax[2]={-INFINITY,-INFINITY};
    for(const auto& sample:problem.samples){
        const double x=-(sample.u-(problem.config.ImageWidth-1)*0.5)*problem.config.PxSize;
        const double y=-(sample.v-(problem.config.ImageHeight-1)*0.5)*problem.config.PySize;
        const double s=x*us+y*uc,w=x*vs+y*vc;
        sMin[sample.ball]=std::min(sMin[sample.ball],s);sMax[sample.ball]=std::max(sMax[sample.ball],s);
        wMin[sample.ball]=std::min(wMin[sample.ball],w);wMax[sample.ball]=std::max(wMax[sample.ball],w);
    }
    for(int ball=0;ball<2;++ball){
        if(!std::isfinite(sMin[ball])||!std::isfinite(wMin[ball]))return false;
        out.sAmp[ball]=(sMax[ball]-sMin[ball])*0.5;out.sMid[ball]=(sMax[ball]+sMin[ball])*0.5;
        out.wAmp[ball]=(wMax[ball]-wMin[ball])*0.5;out.wMid[ball]=(wMax[ball]+wMin[ball])*0.5;
    }
    return true;
}

bool helixCenter(const Problem& problem,double out[2]) {
    const Vec3 a=problem.phantom[0],b=problem.phantom[1];
    const double dx=b.x-a.x,dy=b.y-a.y,dz=b.z-a.z;
    const double denominator=dx*dx+dy*dy;
    if(denominator<1e-14)return false;
    const double determinant=dx*(b.y*b.y-a.y*a.y)-dy*(b.x*b.x-a.x*a.x);
    out[0]=determinant/(2.0*denominator);
    out[1]=(dx*(b.x*b.x-a.x*a.x)-dy*(b.y*b.y-a.y*a.y))/(2.0*denominator);
    (void)dz;
    return std::isfinite(out[0])&&std::isfinite(out[1]);
}

bool physical(const Problem& problem,const double* p,int mirror) {
    for(int i=0;i<13;++i)if(!std::isfinite(p[i]))return false;
    const Unpacked g=unpack(p);const Vec3 sourceToAxis=g.source-g.axisPoint;
    const Vec3 perpendicular=sourceToAxis-g.axisDirection*dot(sourceToAxis,g.axisDirection);
    const double sod=norm(perpendicular);
    if(!(g.source.z>0&&sod>0&&std::isfinite(sod)))return false;
    const Mat3 pose=rodrigues(g.phantomRotation);
    for(const auto& sample:problem.samples){
        Vec3 phantom=problem.phantom[sample.ball];if(mirror<0)phantom.x=-phantom.x;
        const Vec3 q=pose*phantom+g.phantomTranslation;
        const Vec3 point=rotate(q-g.axisPoint,g.axisDirection,problem.angles[sample.frame])+g.axisPoint;
        if(!(point.z>0&&point.z<g.source.z))return false;
    }
    return true;
}

} // namespace

bool buildProblem(const CalibConfig& config,const CalibCenterSample* samples,size_t sampleCount,
                  Problem& out,std::string& error){
    out=Problem{};error.clear();
    if(!samples||sampleCount==0||config.ImageWidth<2||config.ImageHeight<2||config.ImageQuantity==0||
       !(config.PxSize>0)||!(config.PySize>0)||!std::isfinite(config.PxSize)||!std::isfinite(config.PySize)||
       !(config.AngleExtent>0)||!std::isfinite(config.AngleExtent)||config.RotateDirection<0||config.RotateDirection>1){
        error="invalid config or empty center samples";return false;
    }
    std::array<uint32_t,2> perBall{};std::vector<uint8_t> frameMask(config.ImageQuantity,0);
    out.config=config;out.samples.reserve(sampleCount);out.angles.assign(config.ImageQuantity,0.0);const int orderSign=config.RotateDirection==1?1:-1;
    for(size_t i=0;i<sampleCount;++i){
        const auto& sample=samples[i];
        if(sample.frameIndex>=config.ImageQuantity||sample.ballIndex>1||
           !std::isfinite(sample.centerXpx)||!std::isfinite(sample.centerYpx)||
           sample.centerXpx<0||sample.centerYpx<0||sample.centerXpx>=config.ImageWidth||sample.centerYpx>=config.ImageHeight){
            error="center sample index or coordinate is invalid";return false;
        }
        for(size_t j=0;j<i;++j)if(samples[j].frameIndex==sample.frameIndex&&samples[j].ballIndex==sample.ballIndex){error="duplicate center sample for a frame and ball";return false;}
        out.samples.push_back({sample.frameIndex,sample.frameIndex,sample.ballIndex,sample.centerXpx,sample.centerYpx});
        ++perBall[sample.ballIndex];frameMask[sample.frameIndex]|=static_cast<uint8_t>(1u<<sample.ballIndex);
        out.angles[sample.frameIndex]=orderSign*static_cast<double>(sample.frameIndex)*config.AngleExtent*pi/(180.0*config.ImageQuantity);
    }
    if(perBall[0]<8||perBall[1]<8){error="each ball requires at least 8 measured frames";return false;}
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

bool estimateInitialGeometry(const Problem& problem,InitialEstimate& out,std::string& error){
    constexpr int gridCount=4001;const double span=pi/6;
    double bestEta=0,bestSpread=INFINITY;Extrema best{};
    for(int i=0;i<gridCount;++i){const double eta=-span+2*span*i/(gridCount-1);Extrema value{};
        if(!getExtrema(problem,eta,value))continue;
        const double spread=std::abs(value.sMid[0]-value.sMid[1]);
        if(spread<bestSpread){bestSpread=spread;bestEta=eta;best=value;}}
    if(!std::isfinite(bestSpread)||bestSpread>std::max(2.0,0.08*std::abs(best.sAmp[0]-best.sAmp[1]))){error="endpoint trajectories do not share a stable projected rotation axis";return false;}
    const double u0=(best.sMid[0]+best.sMid[1])*0.5,wMid=(best.wMid[0]+best.wMid[1])*0.5;
    const double zMean=(problem.phantom[0].z+problem.phantom[1].z)*0.5;
    const double dz[2]={problem.phantom[0].z-zMean,problem.phantom[1].z-zMean};
    ResidualFunction equations=[&](const double* q,double* r){
        const double sod=q[0],sdd=q[1],w0=q[2],center=q[3];
        for(int ball=0;ball<2;++ball){
            const double h=dz[ball]+center,denom=std::abs(best.wMid[ball]-w0);
            double orbit=denom>1e-9?sod*best.wAmp[ball]/denom:sod*.98;
            orbit=std::clamp(orbit,1e-3,sod*.98);
            const double k2=std::max(sod*sod-orbit*orbit,1e-9),k=std::sqrt(k2);
            r[ball]=sdd*orbit/k-best.sAmp[ball];
            r[2+ball]=sdd*h*orbit/k2-(h>=0?1:-1)*best.wAmp[ball];
        }
    };
    double bestCost=INFINITY,bestParameters[4]{};
    for(double sodStart:{30.0,55.0,100.0,200.0})for(double sddStart:{250.0,500.0,800.0,1200.0})for(double centerStart:{-30.0,0.0,30.0}){
        double q[4]={sodStart,sddStart,wMid,centerStart};LmOptions options;options.maxIterations=300;
        const auto report=levenbergMarquardt(equations,4,4,q,options);
        if(report.cost<bestCost&&q[0]>0&&q[1]>q[0]){bestCost=report.cost;std::copy(q,q+4,bestParameters);}}
    if(!std::isfinite(bestCost)){error="analytic two-ball trajectory initialization failed";return false;}
    out.sod=bestParameters[0];out.sdd=bestParameters[1];out.pierceX=u0*std::cos(bestEta)-bestParameters[2]*std::sin(bestEta);
    out.pierceY=-u0*std::sin(bestEta)-bestParameters[2]*std::cos(bestEta);out.axisInPlaneDeg=bestEta*180/pi;
    return true;
}

Unpacked unpack(const double* p){return {{p[0],p[1],p[2]},{p[3],0,p[4]},unit({p[5],1,p[6]}),{p[7],p[8],p[9]},{p[10],p[11],p[12]}};}

Vec3 projectWorldPoint(const Problem&,Vec3 point,double& depth){depth=point.z;return point;}

void residuals(const Problem& problem,const double* parameters,double* outResiduals){
    const Unpacked g=unpack(parameters);const Mat3 pose=rodrigues(g.phantomRotation);
    std::array<Vec3,2> q={pose*problem.phantom[0]+g.phantomTranslation,pose*problem.phantom[1]+g.phantomTranslation};
    const size_t count=problem.samples.size();
    for(size_t i=0;i<count;++i){
        const auto& sample=problem.samples[i];const Vec3 p=rotate(q[sample.ball]-g.axisPoint,g.axisDirection,problem.angles[sample.frame])+g.axisPoint;
        const double scale=g.source.z/(g.source.z-p.z);const double x=g.source.x+scale*(p.x-g.source.x),y=g.source.y+scale*(p.y-g.source.y);
        const double u=(problem.config.ImageWidth-1)*0.5-x/problem.config.PxSize;
        const double v=(problem.config.ImageHeight-1)*0.5-y/problem.config.PySize;
        outResiduals[i]=u-sample.u;outResiduals[count+i]=v-sample.v;
    }
}

ResidualFunction makeResidual(const Problem& problem){return [&problem](const double* p,double* r){residuals(problem,p,r);};}

bool fitGeometry(const Problem& problem,const InitialEstimate& initial,int startCount,FitResult& out,std::string& error){
    error.clear();if(startCount<=0)startCount=48;
    Mat3 frame{};const Vec3 direction=unit(problem.phantom[1]-problem.phantom[0]);const Vec3 seed=std::abs(direction.x)<.8?Vec3{1,0,0}:Vec3{0,1,0};const Vec3 ex=unit(seed-direction*dot(seed,direction)),ey=cross(direction,ex);
    for(int j=0;j<3;++j){frame.m[j][0]=ex[j];frame.m[j][1]=ey[j];frame.m[j][2]=direction[j];}
    double zMean=0;for(const auto&q:problem.phantom)zMean+=q.z*.5;
    const Vec3 sourceSeed{initial.pierceX,initial.pierceY,initial.sdd};const Vec3 axisSeed{initial.pierceX,0,initial.sdd-initial.sod};
    std::vector<StartGuess> starts;starts.reserve(static_cast<size_t>(startCount));
    for(int i=0;i<startCount;++i){
        const double theta=2*pi*i/startCount,c=std::cos(theta),s=std::sin(theta);Mat3 ry{};ry.m[0][0]=c;ry.m[0][2]=s;ry.m[1][1]=1;ry.m[2][0]=-s;ry.m[2][2]=c;
        const Mat3 base=ry*frame;
        double trace=(base.trace()-1)*.5;trace=std::clamp(trace,-1.0,1.0);const double angle=std::acos(trace);
        const Vec3 skew{base.m[2][1]-base.m[1][2],base.m[0][2]-base.m[2][0],base.m[1][0]-base.m[0][1]};
        Vec3 w=norm(skew)>1e-9?skew*(angle/norm(skew)):Vec3{};
        StartGuess guess{};auto& p=guess.parameters;
        p[0]=sourceSeed.x;p[1]=sourceSeed.y;p[2]=sourceSeed.z;p[3]=axisSeed.x;p[4]=axisSeed.z;
        p[5]=p[6]=0;p[7]=w.x;p[8]=w.y;p[9]=w.z;
        const Vec3 center=base*Vec3{0,0,zMean};
        p[10]=axisSeed.x-center.x;p[11]=-zMean-center.y;p[12]=axisSeed.z-center.z;
        guess.startAngleDeg=theta*180/pi;guess.shapeMirror=1;starts.push_back(guess);
    }
    const int residualCount=static_cast<int>(problem.samples.size()*2);double best=INFINITY;size_t bestIndex=static_cast<size_t>(-1);bool any=false;
    Problem mirrored=problem;for(auto&q:mirrored.phantom)q.x=-q.x;const auto normal=makeResidual(problem),reflected=makeResidual(mirrored);
    for(size_t index=0;index<starts.size();++index){
        auto p=starts[index].parameters;const auto& residual=starts[index].shapeMirror<0?reflected:normal;
        LmOptions options;options.maxIterations=600;const auto report=levenbergMarquardt(residual,residualCount,13,p.data(),options);
        if(!report.converged||!physical(problem,p.data(),starts[index].shapeMirror)||!std::isfinite(report.rms))continue;
        if(report.rms<best){best=report.rms;bestIndex=index;out.parameters=p;out.rms=report.rms;any=true;}
    }
    if(!any){error="no physical two-ball geometry solution converged";return false;}
    out.bestStartAngleDeg=starts[bestIndex].startAngleDeg;out.shapeMirror=starts[bestIndex].shapeMirror;
    return true;
}

bool convertToReconGeometry(const Problem& problem,const FitResult& fit,GeometryResult& out,std::string& error){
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
    (void)problem;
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

} // namespace calib
