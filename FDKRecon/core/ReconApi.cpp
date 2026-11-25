#include "ReconApi.h"
#include "ReconGeometry.h"
#include "ReconCudaABI.h"
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace {
thread_local std::string createError;
struct CudaFunctions {
    decltype(&RSCuda_Create) create=nullptr;
    decltype(&RSCuda_Destroy) destroy=nullptr;
    decltype(&RSCuda_SlabDepth) slabDepth=nullptr;
    decltype(&RSCuda_Begin) begin=nullptr;
    decltype(&RSCuda_Frame) frame=nullptr;
    decltype(&RSCuda_Filter) filter=nullptr;
    decltype(&RSCuda_AccumulateHost) accumulateHost=nullptr;
    decltype(&RSCuda_Synchronize) synchronize=nullptr;
    decltype(&RSCuda_Read) read=nullptr;
    void load(){
#if defined(FDKRECON_HAS_CUDA)
        create=&RSCuda_Create;destroy=&RSCuda_Destroy;slabDepth=&RSCuda_SlabDepth;
        begin=&RSCuda_Begin;frame=&RSCuda_Frame;read=&RSCuda_Read;
        filter=&RSCuda_Filter;accumulateHost=&RSCuda_AccumulateHost;
        synchronize=&RSCuda_Synchronize;
#else
        throw std::runtime_error("this DLL was built CPU-only; set ReconEnableCuda=true for CUDA execution");
#endif
    }
};
}

struct ReconContext {
    ReconParam param;
    recon::Geometry geom;
    recon::FFT fft;
    std::vector<std::complex<double>> kernel;
    bool useCuda;
    CudaFunctions cuda;
    void* session=nullptr;
    std::mutex runMutex;
    std::atomic<bool> cancelled{false};
    unsigned int pushed=0;
    bool initialized=false,invalid=false;
    std::vector<double> accum;
    std::vector<float> line,filtered,completedCuda;
    std::string error;
    explicit ReconContext(const ReconParam& p,bool gpu):param(p),geom(p),fft(geom.fftLength),kernel(recon::ramp(fft,p.PxSize)),useCuda(gpu){
        if(gpu){
            if(p.deviceId<0)throw std::invalid_argument("negative CUDA device index");
            cuda.load();std::vector<double> re(fft.n),im(fft.n);
            for(uint32_t i=0;i<fft.n;++i){re[i]=kernel[i].real();im[i]=kernel[i].imag();}
            char message[512]={};
            if(cuda.create(p.deviceId,p.ImageWidth,p.ImageHeight,geom.width,geom.height,fft.n,
                p.Rxn,p.Ryn,p.Rzn,geom.lutCol.data(),geom.lutRow.data(),geom.weight.data(),re.data(),im.data(),
                geom.u0,geom.v0,p.PxSize,p.PySize,geom.idealDistance,geom.axisDistance,p.lightImage,
                &session,message,sizeof(message))!=0)throw std::runtime_error(message);
        }
    }
    ~ReconContext(){if(session)cuda.destroy(session);}
};

namespace {
float interpolate(const float* image,uint32_t w,uint32_t h,double col,double row){
    // Account for roundoff at physical edges; never replicate outside physical coverage.
    constexpr double eps=2e-4;
    if(col<-eps||row<-eps||col>w-1+eps||row>h-1+eps)return 0;
    col=std::clamp(col,0.0,double(w-1));row=std::clamp(row,0.0,double(h-1));
    uint32_t c=uint32_t(col),r=uint32_t(row),c1=std::min(c+1,w-1),r1=std::min(r+1,h-1);
    double fc=col-c,fr=row-r;
    double top=image[size_t(r)*w+c]*(1-fc)+image[size_t(r)*w+c1]*fc;
    double bot=image[size_t(r1)*w+c]*(1-fc)+image[size_t(r1)*w+c1]*fc;
    return float(top*(1-fr)+bot*fr);
}
void filterFrame(ReconContext& c,const uint16_t* raw,std::vector<float>& line,std::vector<float>& filtered){
    auto& p=c.param;auto& g=c.geom;
    recon::parallel(p.ImageHeight,[&](uint32_t lo,uint32_t hi){
        for(size_t i=size_t(lo)*p.ImageWidth;i<size_t(hi)*p.ImageWidth;++i){
            double i0=p.lightImage?std::max(1.0,double(p.lightImage[i])):65535;
            double value=std::min(std::max(1.0,double(raw[i])),i0);line[i]=float(-std::log(value/i0));
        }
    });
    recon::parallel(g.height,[&](uint32_t lo,uint32_t hi){
        std::vector<std::complex<double>> row(c.fft.n);
        for(uint32_t r=lo;r<hi;++r){
            std::fill(row.begin(),row.end(),0);
            for(uint32_t col=0;col<g.width;++col){size_t i=size_t(r)*g.width+col;
                float sample=interpolate(line.data(),p.ImageWidth,p.ImageHeight,g.lutCol[i],g.lutRow[i]);
                row[col]=float(double(sample)*g.weight[i]);
            }
            c.fft.run(row.data(),false);for(uint32_t i=0;i<c.fft.n;++i)row[i]*=c.kernel[i];
            c.fft.run(row.data(),true);
            for(uint32_t col=0;col<g.width;++col)filtered[size_t(r)*g.width+col]=float(row[col].real());
        }
    });
}
void backproject(ReconContext& c,const float* filtered,const double* b,double* accum){
    auto& p=c.param;auto& g=c.geom;
    recon::parallel(p.Rzn,[&](uint32_t lo,uint32_t hi){for(uint32_t z=lo;z<hi;++z)for(uint32_t y=0;y<p.Ryn;++y){
        double l=b[0]+b[2]*y+b[3]*z,nu=b[4]+b[6]*y+b[7]*z,nv=b[8]+b[10]*y+b[11]*z;
        size_t base=(size_t(z)*p.Ryn+y)*p.Rxn;
        for(uint32_t x=0;x<p.Rxn;++x,l+=b[1],nu+=b[5],nv+=b[9]){
            if(!(l>1e-9))continue;
            double col=(g.idealDistance*nu/l-g.u0)/p.PxSize,row=(g.idealDistance*nv/l-g.v0)/p.PySize;
            double sample=interpolate(filtered,g.width,g.height,col,row),w=g.axisDistance/l;
            accum[base+x]+=sample*w*w;
        }
    }});
}
ReconResult fail(ReconContext& c,ReconResult code,const std::string& message,bool invalidate=false){
    c.error=message;if(invalidate)c.invalid=true;return code;
}
void reset(ReconContext& c){
    c.pushed=0;c.initialized=false;c.invalid=false;c.cancelled=false;
    c.accum.clear();c.line.clear();c.filtered.clear();c.completedCuda.clear();c.error.clear();
}
ReconResult checkState(ReconContext& c){
    if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset before pushing again",true);
    if(c.invalid)return fail(c,RECON_INVALID_ARGUMENT,"reconstruction state is invalid; call Recon_Reset");
    return RECON_SUCCESS;
}
// 调用者持有 runMutex；执行失败会使本轮状态失效，非法输入不改变已接收的帧数。
ReconResult push(ReconContext& c,const uint16_t* input,unsigned int count){
    auto& p=c.param;auto& g=c.geom;
    if(!input||!count||count>p.ImageQuantity-c.pushed)
        return fail(c,RECON_INVALID_ARGUMENT,"null projections, zero count or count exceeds remaining frames");
    auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
    char message[512]={};
    if(!c.initialized){
        if(c.useCuda&&c.cuda.slabDepth(c.session)>=p.Rzn){
            if(c.cuda.begin(c.session,0,p.Rzn,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
        }else{
            c.accum.assign(g.voxels,0);
            if(!c.useCuda){c.line.resize(g.rawPixels);c.filtered.resize(size_t(g.width)*g.height);}
        }
        c.initialized=true;
    }
    for(unsigned int i=0;i<count;++i){
        if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
        const uint16_t* raw=input+size_t(i)*g.rawPixels;
        const double* coefficients=g.coefficients[c.pushed].data();
        if(!c.useCuda){
            filterFrame(c,raw,c.line,c.filtered);backproject(c,c.filtered.data(),coefficients,c.accum.data());
        }else if(c.accum.empty()){
            if(c.cuda.frame(c.session,raw,coefficients,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
        }else{
            // 单帧只滤波一次；逐块更新主机 double 累加器，不缓存或回放投影。
            if(c.cuda.filter(c.session,raw,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
            const uint32_t slab=c.cuda.slabDepth(c.session);
            if(!slab)return fail(c,RECON_CUDA_ERROR,"invalid CUDA slab plan",true);
            for(uint32_t z0=0;z0<p.Rzn;){
                if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
                uint32_t depth=std::min(slab,p.Rzn-z0);size_t start=size_t(z0)*p.Rxn*p.Ryn;
                if(c.cuda.accumulateHost(c.session,z0,depth,coefficients,c.accum.data()+start,message,sizeof(message)))
                    return fail(c,RECON_CUDA_ERROR,message,true);
                z0+=depth;
            }
        }
        ++c.pushed;
    }
    return checkState(c);
}
ReconResult getOutput(ReconContext& c,void* output){
    if(!output)return fail(c,RECON_INVALID_ARGUMENT,"output is null");
    auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
    if(!c.pushed)return fail(c,RECON_INVALID_ARGUMENT,"no projections have been pushed");
    auto& p=c.param;auto& g=c.geom;
    if(!c.useCuda){
        if(p.DataType==0){auto* dst=static_cast<float*>(output);for(size_t i=0;i<g.voxels;++i)dst[i]=float(c.accum[i]*g.scale);}
        else{float lo,hi;recon::autoWindow(c.accum.data(),c.accum.size(),g.scale,lo,hi);
            auto* dst=static_cast<uint16_t*>(output);for(size_t i=0;i<g.voxels;++i)dst[i]=recon::toU16(c.accum[i]*g.scale,lo,hi);
            c.error="uint16 automatic window ["+std::to_string(lo)+", "+std::to_string(hi)+"]";
        }
    }else{
        std::vector<float> temporary;
        float* values=p.DataType==0?static_cast<float*>(output):(temporary.resize(g.voxels),temporary.data());
        if(!c.completedCuda.empty())std::copy(c.completedCuda.begin(),c.completedCuda.end(),values);
        else if(!c.accum.empty())for(size_t i=0;i<g.voxels;++i)values[i]=float(c.accum[i]*g.scale);
        else{char message[512]={};if(c.cuda.read(c.session,values,g.scale,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);}
        if(p.DataType==1){float lo,hi;recon::autoWindow(values,g.voxels,1,lo,hi);
            auto* dst=static_cast<uint16_t*>(output);for(size_t i=0;i<g.voxels;++i)dst[i]=recon::toU16(values[i],lo,hi);
            c.error="uint16 automatic window ["+std::to_string(lo)+", "+std::to_string(hi)+"]";
        }
    }
    return checkState(c);
}
// 连续输入的离线重建保留逐 Z 块处理全部投影的方式，减少主机/显卡间体数据传输。
ReconResult run(ReconContext& c,const uint16_t* input,void* output){
    if(!input||!output)return fail(c,RECON_INVALID_ARGUMENT,"projections/output is null");
    reset(c);auto& p=c.param;auto& g=c.geom;
    uint32_t slab=c.useCuda?c.cuda.slabDepth(c.session):p.Rzn;
    if(!slab)return fail(c,RECON_CUDA_ERROR,"invalid CUDA slab plan",true);
    if(!c.useCuda||slab>=p.Rzn){auto rc=push(c,input,p.ImageQuantity);if(rc!=RECON_SUCCESS)return rc;}
    else{
        c.completedCuda.resize(g.voxels);char message[512]={};
        for(uint32_t z0=0;z0<p.Rzn;){
            uint32_t depth=std::min(slab,p.Rzn-z0);
            if(c.cuda.begin(c.session,z0,depth,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
            for(unsigned int k=0;k<p.ImageQuantity;++k){
                if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
                if(c.cuda.frame(c.session,input+size_t(k)*g.rawPixels,g.coefficients[k].data(),message,sizeof(message)))
                    return fail(c,RECON_CUDA_ERROR,message,true);
            }
            if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
            if(c.cuda.read(c.session,c.completedCuda.data()+size_t(z0)*p.Rxn*p.Ryn,g.scale,message,sizeof(message)))
                return fail(c,RECON_CUDA_ERROR,message,true);
            z0+=depth;
        }
        c.pushed=p.ImageQuantity;c.initialized=true;
    }
    return getOutput(c,output);
}
template<class F> ReconResult operate(ReconHandle c,F&& action){
    if(!c)return RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(c->runMutex,std::try_to_lock);if(!lock.owns_lock())return RECON_BUSY;
    c->error.clear();
    ReconResult result;
    try{result=action(*c);}
    catch(const std::bad_alloc&){result=fail(*c,RECON_OUT_OF_MEMORY,"allocation failed; call Recon_Reset",true);}
    catch(const std::exception& e){result=fail(*c,RECON_INTERNAL_ERROR,e.what(),true);}
    catch(...){result=fail(*c,RECON_INTERNAL_ERROR,"unknown runtime failure; call Recon_Reset",true);}
    // CUDA 出错时也等待已提交的传输结束，返回后不再引用调用方输入或输出内存。
    if(result!=RECON_SUCCESS&&c->session)c->cuda.synchronize(c->session);
    return result;
}
}
extern "C" {
ReconResult RECON_CALL Recon_Create(const ReconParam* p,bool cuda,ReconHandle* out){
    createError.clear();if(out)*out=nullptr;
    if(!p||!out){createError="param/outHandle is null";return RECON_INVALID_ARGUMENT;}
    try{*out=new ReconContext(*p,cuda);return RECON_SUCCESS;}
    catch(const std::invalid_argument& e){createError=e.what();return RECON_INVALID_ARGUMENT;}
    catch(const std::bad_alloc&){createError="allocation failed during Create";return RECON_OUT_OF_MEMORY;}
    catch(const std::exception& e){createError=e.what();return cuda?RECON_CUDA_ERROR:RECON_INTERNAL_ERROR;}
    catch(...){createError="unknown Create failure";return RECON_INTERNAL_ERROR;}
}
ReconResult RECON_CALL Recon_Run(ReconHandle c,const uint16_t* input,void* output){
    return operate(c,[&](ReconContext& context){return run(context,input,output);});
}
ReconResult RECON_CALL Recon_PushProjections(ReconHandle c,const uint16_t* input,unsigned int count){
    return operate(c,[&](ReconContext& context){return push(context,input,count);});
}
ReconResult RECON_CALL Recon_GetOutput(ReconHandle c,void* output){
    return operate(c,[&](ReconContext& context){return getOutput(context,output);});
}
ReconResult RECON_CALL Recon_Reset(ReconHandle c){
    return operate(c,[](ReconContext& context){reset(context);return RECON_SUCCESS;});
}
void RECON_CALL Recon_Cancel(ReconHandle c){if(c)c->cancelled=true;}
const char* RECON_CALL Recon_GetLastError(ReconHandle c){return c?c->error.c_str():createError.c_str();}
void RECON_CALL Recon_Destroy(ReconHandle c){delete c;}
}
