#include "ReconGeometry.h"

namespace recon {
Geometry::Geometry(const ReconParam& p){
    const float values[]={p.StartAngle,p.AngleExtent,p.SDD,p.SOD,p.DetectorOffsetH,p.DetectorOffsetV,
        p.AxisRotateX,p.AxisRotateY,p.AxisOffsetH,p.PxSize,p.PySize,p.RxStep,p.RyStep,p.RzStep,
        p.VoxelxOffset,p.VoxelyOffset,p.VoxelzOffset,p.VoxelxRotate,p.VoxelyRotate,p.VoxelzRotate};
    for(float x:values)if(!std::isfinite(x))throw std::invalid_argument("non-finite parameter");
    if(p.ImageWidth<2||p.ImageHeight<2||p.ImageWidth!=p.ImageFullWidth||p.ImageHeight!=p.ImageFullHeight)
        throw std::invalid_argument("full detector dimensions required; projection ROI is unsupported");
    if(!p.ImageQuantity||!p.Rxn||!p.Ryn||!p.Rzn||p.RotateDirection<0||p.RotateDirection>1||p.DataType<0||p.DataType>1)
        throw std::invalid_argument("invalid count, rotation direction or output type");
    if(!(p.SDD>p.SOD&&p.SOD>0&&p.PxSize>0&&p.PySize>0&&p.AngleExtent>0&&p.RxStep>0&&p.RyStep>0&&p.RzStep>0))
        throw std::invalid_argument("distances, angle extent and voxel/pixel steps must be positive; SDD > SOD");
    if(!(std::abs(p.AxisOffsetH)<p.SOD))throw std::invalid_argument("abs(AxisOffsetH) must be less than center-distance SOD");
    rawPixels=checked(p.ImageWidth,p.ImageHeight);
    checked(checked(rawPixels,p.ImageQuantity),sizeof(uint16_t));
    voxels=checked(checked(p.Rxn,p.Ryn),p.Rzn);checked(voxels,sizeof(double));
    double ax=p.AxisRotateX*pi/180,ay=p.AxisRotateY*pi/180;
    axis=unit(euler({0,0,1},ax,ay,0));
    if(!(axis.z>1e-4))throw std::invalid_argument("axis must point toward nominal +Z and intersect the reference midplane");
    double beamDepth=std::sqrt(double(p.SOD)*p.SOD-double(p.AxisOffsetH)*p.AxisOffsetH);
    source={0,-beamDepth,0};axisPoint={p.AxisOffsetH,0,0};
    V3 foot=axisPoint+axis*dot(source-axisPoint,axis);
    axisDistance=norm(foot-source);ray=unit(foot-source);
    if(!(ray.y>1e-4))throw std::invalid_argument("central ray cannot intersect detector");
    idealDistance=p.SDD/ray.y;
    u=unit(cross(ray,axis));v=axis;
    // Physical detector y = source.y + SDD. Columns and rows increase toward -X/-Z,
    // matching the existing project's SX=SY=-1 convention after a proper axis change.
    // Public offsets are detector-center minus central-ray piercing point,
    // not detector-center coordinates relative to the source frame.
    V3 piercing=source+ray*idealDistance;
    V3 detector=piercing+V3{p.DetectorOffsetH,0,p.DetectorOffsetV};
    double umin=std::numeric_limits<double>::infinity(),umax=-umin,vmin=umin,vmax=-umin;
    for(unsigned col:{0u,p.ImageWidth-1})for(unsigned row:{0u,p.ImageHeight-1}){
        V3 pt=detector+V3{-(double(col)-(p.ImageWidth-1)*.5)*p.PxSize,0,
            -(double(row)-(p.ImageHeight-1)*.5)*p.PySize};
        V3 e=pt-source;double l=dot(ray,e);
        if(!(l>1e-6))throw std::invalid_argument("detector crosses source plane in ideal geometry");
        double pu=idealDistance*dot(e,u)/l,pv=idealDistance*dot(e,v)/l;
        umin=std::min(umin,pu);umax=std::max(umax,pu);vmin=std::min(vmin,pv);vmax=std::max(vmax,pv);
    }
    double nw=std::ceil((umax-umin)/p.PxSize-1e-10)+1,nh=std::ceil((vmax-vmin)/p.PySize-1e-10)+1;
    if(!(nw>=2&&nh>=2&&nw<0x40000000&&nh<0x40000000))throw std::invalid_argument("ideal detector dimensions overflow");
    width=uint32_t(nw);height=uint32_t(nh);u0=umin;v0=vmin;
    fftLength=nextPow2(std::max(64u,width*2));
    size_t count=checked(width,height);checked(checked(fftLength,height),sizeof(std::complex<double>));
    lutCol.resize(count);lutRow.resize(count);weight.resize(count);
    parallel(height,[&](uint32_t lo,uint32_t hi){for(uint32_t row=lo;row<hi;++row)for(uint32_t col=0;col<width;++col){
        double pu=u0+col*double(p.PxSize),pv=v0+row*double(p.PySize);
        V3 e=ray*idealDistance+u*pu+v*pv;
        size_t i=size_t(row)*width+col;
        if(!(e.y>1e-9)){lutCol[i]=lutRow[i]=-1;weight[i]=0;continue;}
        V3 hit=source+e*(p.SDD/e.y);
        lutCol[i]=float((p.ImageWidth-1)*.5-(hit.x-detector.x)/p.PxSize);
        lutRow[i]=float((p.ImageHeight-1)*.5-(hit.z-detector.z)/p.PySize);
        weight[i]=float(idealDistance/std::sqrt(idealDistance*idealDistance+pu*pu+pv*pv));
    }});
    ex=euler({1,0,0},ax,ay,0);ey=euler({0,1,0},ax,ay,0);ez=axis;
    double rx=p.VoxelxRotate*pi/180,ry=p.VoxelyRotate*pi/180,rz=p.VoxelzRotate*pi/180;
    ex=euler(ex,rx,ry,rz)*p.RxStep;ey=euler(ey,rx,ry,rz)*p.RyStep;ez=euler(ez,rx,ry,rz)*p.RzStep;
    V3 center=axisPoint+V3{p.VoxelxOffset,p.VoxelyOffset,p.VoxelzOffset};
    origin=center-ex*((p.Rxn-1)*.5)-ey*((p.Ryn-1)*.5)-ez*((p.Rzn-1)*.5);
    double delta=p.AngleExtent*pi/180/p.ImageQuantity;
    // Detector-coordinate ramp contributes 1/M. Standard full-circle FDK uses M/2.
    // No Parker weights and no renormalization of short/limited-angle scans.
    scale=delta*idealDistance/axisDistance*.5;
    coefficients.resize(p.ImageQuantity);
    for(uint32_t k=0;k<p.ImageQuantity;++k){
        double angle=p.StartAngle*pi/180+(p.RotateDirection==1?1:-1)*k*delta;
        V3 b=axisPoint+rotate(origin-axisPoint,axis,angle)-source;
        V3 dx=rotate(ex,axis,angle),dy=rotate(ey,axis,angle),dz=rotate(ez,axis,angle);
        V3 axes[]={b,dx,dy,dz};
        for(unsigned j=0;j<4;++j){coefficients[k][j]=dot(ray,axes[j]);coefficients[k][4+j]=dot(u,axes[j]);coefficients[k][8+j]=dot(v,axes[j]);}
    }
}
}
