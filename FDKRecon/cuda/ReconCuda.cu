// All string literals ASCII for nvcc/MSVC source-codepage portability.
#include <cuda_runtime.h>
#include <cuda.h>
#include <cufft.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "ReconCudaBatch.h"
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef _WIN32
#define RC_EXPORT
#else
#define RC_EXPORT __attribute__((visibility("hidden")))
#endif
namespace {
constexpr int buildCapabilityFloor(){
    // CUDA defines this from the virtual architectures actually passed to nvcc.
    constexpr int targets[]={__CUDA_ARCH_LIST__};
    int floor=targets[0];
    for(int arch:targets)if(arch<floor)floor=arch;
    return floor;
}
bool belowFloor(const cudaDeviceProp& p){return p.major*100+p.minor*10<buildCapabilityFloor();}
constexpr uint32_t maxBatch=32;
constexpr unsigned threads=256;
struct Coeff {float q[12];};
// Kept below the legacy 4 KiB kernel argument limit, including other args.
struct BatchGeometry {Coeff view[maxBatch];};
static_assert(sizeof(BatchGeometry)+128<=4096,"backprojection launch argument limit");
enum class Accumulation : uint8_t { Writable, Finalized, Invalid };
struct Session {
    int device;
    uint32_t rw,rh,w,h,n,nx,ny,nz,viewCount,slab,z0,depth;
    uint32_t batchCapacity,pending;
    size_t framePixels,planePixels;
    size_t outputVoxels;
    bool uint16Output;
    bool ownsOutputUInt16;
    bool accumIsSharedOutput;
    bool uint16WindowPass;
    bool uint16StorePass;
    bool convertedUInt16Output;
    uint32_t uint16WrittenZ;
    bool workspaceReleased;
    bool legacyFiltered;
    bool subvoxelSupersampling;
    Accumulation accumulation;
    float finalizedScale;
    float u0,v0,px,py,distance,axisDistance,verticalSmoothing;
    cudaStream_t stream;
    cufftHandle fftForward,fftInverse;
    uint16_t *raw,*light;
    float *line,*col,*row,*weight,*parker,*filtered,*filteredTail,*accum;
    uint16_t* outputUInt16;
    void* sharedOutput;
    size_t sharedOutputBytes;
    int sharedOutputType;
    bool sharedOutputHostMapped;
    float* sampleScratch;
    size_t sampleScratchCount;
    float2 *a,*aParker,*kernel,*kernelParker;
    const float *hostCol,*hostRow,*hostWeight,*hostParkerWeights;
    const double *hostKernelReal,*hostKernelImag,*hostKernelParkerReal,*hostKernelParkerImag;
    const uint16_t* hostLight;
    BatchGeometry geometry;
};
void releaseWorkspace(Session* s){
    if(!s)return;
    if(s->stream)cudaStreamSynchronize(s->stream);
    cudaFree(s->raw);s->raw=nullptr;
    cudaFree(s->light);s->light=nullptr;
    cudaFree(s->line);s->line=nullptr;
    cudaFree(s->col);s->col=nullptr;
    cudaFree(s->row);s->row=nullptr;
    cudaFree(s->weight);s->weight=nullptr;
    cudaFree(s->parker);s->parker=nullptr;
    cudaFree(s->filtered);s->filtered=nullptr;
    cudaFree(s->filteredTail);s->filteredTail=nullptr;
    cudaFree(s->a);s->a=nullptr;
    cudaFree(s->aParker);s->aParker=nullptr;
    cudaFree(s->kernel);s->kernel=nullptr;
    cudaFree(s->kernelParker);s->kernelParker=nullptr;
    if(!s->accumIsSharedOutput)cudaFree(s->accum);
    s->accum=nullptr;s->accumIsSharedOutput=false;
    cudaFree(s->sampleScratch);s->sampleScratch=nullptr;s->sampleScratchCount=0;
    if(s->fftForward)cufftDestroy(s->fftForward);
    if(s->fftInverse)cufftDestroy(s->fftInverse);
    s->fftForward=s->fftInverse=0;
    if(s->stream)cudaStreamDestroy(s->stream);
    s->stream=nullptr;
    s->pending=0;s->batchCapacity=0;s->slab=0;s->depth=0;s->z0=0;
    s->uint16WindowPass=false;
    if(!s->uint16Output||s->uint16WrittenZ!=s->nz)s->uint16StorePass=false;
    if(!s->uint16Output)s->accumulation=Accumulation::Invalid;
    s->workspaceReleased=true;
}
int validateSharedOutput(Session* s,void* output,void* hostAddress,size_t byteLength,
    int dataType,bool hostMapped,char* message,size_t cap){
    if(!s||!output||(dataType!=RC_OUTPUT_FLOAT32&&dataType!=RC_OUTPUT_UINT16)||
       hostMapped!=static_cast<bool>(hostAddress)){
        snprintf(message,cap,"invalid shared CUDA output arguments");return 1;
    }
    const size_t scalarBytes=dataType==RC_OUTPUT_UINT16?sizeof(uint16_t):sizeof(float);
    if(s->outputVoxels>SIZE_MAX/scalarBytes||byteLength!=s->outputVoxels*scalarBytes||
       reinterpret_cast<uintptr_t>(output)%scalarBytes){
        snprintf(message,cap,"shared CUDA output size or alignment does not match the volume");return 1;
    }
    const cudaError_t selected=cudaSetDevice(s->device);
    if(selected!=cudaSuccess){snprintf(message,cap,"select CUDA device: %s",cudaGetErrorString(selected));return 1;}
    const auto address=reinterpret_cast<CUdeviceptr>(output);
    if(hostMapped){
        if(reinterpret_cast<uintptr_t>(hostAddress)>UINTPTR_MAX-(byteLength-1)||
           reinterpret_cast<uintptr_t>(output)>UINTPTR_MAX-(byteLength-1)){
            snprintf(message,cap,"shared host output has an invalid host range");return 1;
        }
        cudaPointerAttributes attributes{},lastAttributes{};
        void* mappedAlias=nullptr;
        void* mappedLastAlias=nullptr;
        const auto lastHostByte=reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(hostAddress)+byteLength-1);
        if(cudaPointerGetAttributes(&attributes,hostAddress)!=cudaSuccess||
           attributes.type!=cudaMemoryTypeHost||
           cudaPointerGetAttributes(&lastAttributes,lastHostByte)!=cudaSuccess||
           lastAttributes.type!=cudaMemoryTypeHost||
           cudaHostGetDevicePointer(&mappedAlias,hostAddress,0)!=cudaSuccess||mappedAlias!=output||
           cudaHostGetDevicePointer(&mappedLastAlias,lastHostByte,0)!=cudaSuccess||
           reinterpret_cast<uintptr_t>(mappedLastAlias)!=reinterpret_cast<uintptr_t>(mappedAlias)+byteLength-1){
            snprintf(message,cap,"shared host output must be mapped pinned memory for the reconstruction device");return 1;
        }
    }else{
        cudaPointerAttributes attributes{};
        unsigned ordinal=~0u,managed=0,memoryType=0;
        CUdeviceptr allocationBase=0;
        size_t allocationBytes=0;
        if(cudaPointerGetAttributes(&attributes,output)!=cudaSuccess||
           attributes.type!=cudaMemoryTypeDevice||attributes.device!=s->device||
           cuPointerGetAttribute(&ordinal,CU_POINTER_ATTRIBUTE_DEVICE_ORDINAL,address)!=CUDA_SUCCESS||
           ordinal!=static_cast<unsigned>(s->device)||
           cuPointerGetAttribute(&managed,CU_POINTER_ATTRIBUTE_IS_MANAGED,address)!=CUDA_SUCCESS||managed||
           cuPointerGetAttribute(&memoryType,CU_POINTER_ATTRIBUTE_MEMORY_TYPE,address)!=CUDA_SUCCESS||
           memoryType!=CU_MEMORYTYPE_DEVICE||
           cuPointerGetAttribute(&allocationBase,CU_POINTER_ATTRIBUTE_RANGE_START_ADDR,address)!=CUDA_SUCCESS||
           cuPointerGetAttribute(&allocationBytes,CU_POINTER_ATTRIBUTE_RANGE_SIZE,address)!=CUDA_SUCCESS||
           address<allocationBase||address-allocationBase>allocationBytes||
           byteLength>allocationBytes-(address-allocationBase)){
            snprintf(message,cap,"shared CUDA output must be device memory on the reconstruction device");return 1;
        }
    }
    s->sharedOutput=output;
    s->sharedOutputBytes=byteLength;
    s->sharedOutputType=dataType;
    s->sharedOutputHostMapped=hostMapped;
    return 0;
}
int err(cudaError_t e,const char* where,char* message,size_t cap){
    if(e==cudaSuccess)return 0;
    if(cap)snprintf(message,cap,"%s: %s",where,cudaGetErrorString(e));return 1;
}
#define CHECK(call) do { if(err((call),#call,message,cap))return 1; } while(0)
bool checkedMul(size_t a,size_t b,size_t& result){
    if(b&&a>SIZE_MAX/b)return false;
    result=a*b;return true;
}
size_t blocks(size_t n){return n/threads+(n%threads!=0);}
unsigned grid(size_t n){return unsigned(blocks(n));} // Allocation validates all launch sizes.
size_t budgetFor(size_t available){return (available/4)*3+(available%4)*3/4;}
uint32_t internalLimit(const char* name,uint32_t upper){
    // Windows DLL and caller can have separate static CRT environment caches.
#ifdef _WIN32
    char buffer[32]={};
    const DWORD size=GetEnvironmentVariableA(name,buffer,sizeof(buffer));
    const char* value=(size>0&&size<sizeof(buffer))?buffer:nullptr;
#else
    const char* value=getenv(name);
#endif
    if(!value||*value<'0'||*value>'9')return upper;
    char* end=nullptr;
    const unsigned long limit=strtoul(value,&end,10);
    return !*end&&limit&&limit<upper?uint32_t(limit):upper;
}
uint32_t sharedSlabLimit(uint32_t nz,uint32_t slab){
    if(slab>=nz&&nz>1)return nz-1;
    return slab;
}
__device__ float2 mul(float2 a,float2 b){return make_float2(a.x*b.x-a.y*b.y,a.x*b.y+a.y*b.x);}
__global__ void lineIntegral(const uint16_t* raw,const uint16_t* light,float* line,size_t count){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    double i0=light?(double(light[i])>1?double(light[i]):1):65535;
    double v=raw[i];if(v<1)v=1;if(v>i0)v=i0;line[i]=float(-log(v/i0));
}
__device__ float samplePhysicalProjection(const float* data,uint32_t w,uint32_t h,double col,double row){
    if(col<0.0||row<0.0||col>double(w-1)||row>double(h-1))return 0;
    uint32_t c=uint32_t(col),r=uint32_t(row),c1=c+1<w?c+1:c,r1=r+1<h?r+1:r;
    double fc=col-c,fr=row-r;
    double top=double(data[size_t(r)*w+c])*(1-fc)+double(data[size_t(r)*w+c1])*fc;
    double bot=double(data[size_t(r1)*w+c])*(1-fc)+double(data[size_t(r1)*w+c1])*fc;
    return float(top*(1-fr)+bot*fr);
}
__global__ void prepare(const float* line,uint32_t rw,uint32_t rh,const float* col,const float* row,
    const float* weight,const float* parker,uint32_t frameIndex,float2* a,uint32_t w,uint32_t h,uint32_t n){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(n)*h)return;
    uint32_t x=uint32_t(i%n),y=uint32_t(i/n);float q=0;
    // Preserve the FP32 interpolation output boundary on the filtering path.
    if(x<w){size_t p=size_t(y)*w+x;float v=samplePhysicalProjection(line,rw,rh,col[p],row[p]);q=float(double(v)*weight[p]);
        if(parker)q=float(double(q)*parker[size_t(frameIndex)*w+x]);}
    a[size_t(y)*n+x]=make_float2(q,0);
}
__global__ void prepareSplit(const float* line,uint32_t rw,uint32_t rh,const float* col,const float* row,
    const float* weight,const float* parker,uint32_t frameIndex,float2* aUnweighted,float2* aParker,
    uint32_t w,uint32_t h,uint32_t n){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(n)*h)return;
    uint32_t x=uint32_t(i%n),y=uint32_t(i/n);float qu=0,qp=0;
    if(x<w){size_t p=size_t(y)*w+x;float v=samplePhysicalProjection(line,rw,rh,col[p],row[p]);
        qu=float(double(v)*weight[p]);qp=float(double(qu)*parker[size_t(frameIndex)*w+x]);}
    const size_t dst=size_t(y)*n+x;
    aUnweighted[dst]=make_float2(qu,0);
    aParker[dst]=make_float2(qp,0);
}
__global__ void multiplySpectrum(float2* a,const float2* kernel,size_t count,uint32_t n){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    a[i]=mul(a[i],kernel[i%n]);
}
__global__ void combineSpectrum(float2* aUnweighted,const float2* aParker,
    const float2* kernelUnweighted,const float2* kernelParker,size_t count,uint32_t n){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    const uint32_t k=uint32_t(i%n);
    const float2 u=mul(aUnweighted[i],kernelUnweighted[k]);
    const float2 p=mul(aParker[i],kernelParker[k]);
    aUnweighted[i]=make_float2(u.x+p.x,u.y+p.y);
}
__global__ void extract(const float2* b,float* filtered,uint32_t w,uint32_t h,uint32_t n,float verticalSmoothing){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(w)*h)return;
    const uint32_t r=uint32_t(i/w),c=uint32_t(i%w);
    if(verticalSmoothing>0.0f){
        const uint32_t rPrev=r>0?r-1:0;
        const uint32_t rNext=r+1<h?r+1:h-1;
        const float invN=1.0f/float(n);
        const float center=1.0f-2.0f*verticalSmoothing;
        const float prev=b[size_t(rPrev)*n+c].x*invN;
        const float curr=b[size_t(r)*n+c].x*invN;
        const float next=b[size_t(rNext)*n+c].x*invN;
        filtered[i]=verticalSmoothing*prev+center*curr+verticalSmoothing*next;
    }else{
        filtered[i]=b[size_t(r)*n+c].x/n;
    }
}
// Separate from filter interpolation: each BP operation rounds to FP32.
// Explicit rounding prevents implicit multiply/add contraction at the field
// and detector boundaries without changing compiler flags for filtering.
__device__ __forceinline__ float affine32(const float* coeff,float x,float y,float z){
    return __fadd_rn(__fadd_rn(__fadd_rn(coeff[0],__fmul_rn(coeff[1],x)),
                              __fmul_rn(coeff[2],y)),__fmul_rn(coeff[3],z));
}
__device__ __forceinline__ float mix32(float a,float b,float t){
    return __fadd_rn(__fmul_rn(a,__fsub_rn(1.0f,t)),__fmul_rn(b,t));
}
__device__ __forceinline__ float sampleFilteredProjection(const float* data,uint32_t w,uint32_t h,float col,float row){
    const double maxCol=double(w-1),maxRow=double(h-1);
    if(!(col>=0.0f&&row>=0.0f&&double(col)<=maxCol&&double(row)<=maxRow))return 0.0f;
    // Cap integer neighbors as a safety guard at large FP32 image widths.
    const uint32_t ci=uint32_t(col),ri=uint32_t(row);
    const uint32_t c=ci<w?ci:w-1,r=ri<h?ri:h-1;
    const uint32_t c1=c<w-1?c+1:c,r1=r<h-1?r+1:r;
    const float fc=c<c1?__fsub_rn(col,float(c)):0.0f,fr=r<r1?__fsub_rn(row,float(r)):0.0f;
    const float top=mix32(data[size_t(r)*w+c],data[size_t(r)*w+c1],fc);
    const float bottom=mix32(data[size_t(r1)*w+c],data[size_t(r1)*w+c1],fc);
    return mix32(top,bottom,fr);
}
__device__ __forceinline__ float backprojectPoint(const float* pixels,uint32_t w,uint32_t h,
    const Coeff& c,float x,float y,float z,float distance,float axisDistance,
    float u0,float v0,float px,float py){
    const float l=affine32(c.q,x,y,z);
    if(!(l>1e-9f))return 0.0f;
    const float u=affine32(c.q+4,x,y,z),v=affine32(c.q+8,x,y,z);
    const float col=__fdiv_rn(__fsub_rn(__fdiv_rn(__fmul_rn(distance,u),l),u0),px);
    const float row=__fdiv_rn(__fsub_rn(__fdiv_rn(__fmul_rn(distance,v),l),v0),py);
    const float sample=sampleFilteredProjection(pixels,w,h,col,row),wt=__fdiv_rn(axisDistance,l);
    return __fmul_rn(__fmul_rn(sample,wt),wt);
}
template<bool Supersample>
__global__ void project(const float* filtered,const float* filteredTail,float* accum,uint32_t w,uint32_t h,
    uint32_t nx,uint32_t ny,uint32_t depth,uint32_t z0,uint32_t count,
    const __grid_constant__ BatchGeometry geometry,
    float distance,float axisDistance,float u0,float v0,float px,float py){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(nx)*ny*depth)return;
    const float x=float(i%nx),y=float((i/nx)%ny),z=float(i/(size_t(nx)*ny)+z0);
    const size_t framePixels=size_t(w)*h;
    float sum=accum[i];
    // One voxel per thread. Keep the angular order and use the same FP32
    // operations for a single view, a full batch and its tail.
    #pragma unroll 1
    for(uint32_t k=0;k<count;++k){
        const Coeff& c=geometry.view[k];
        const float* pixels=k?filteredTail+size_t(k-1)*framePixels:filtered;
        if constexpr(!Supersample){
            sum=__fadd_rn(sum,backprojectPoint(pixels,w,h,c,x,y,z,distance,axisDistance,u0,v0,px,py));
        }else{
            // Regular tetrahedron quadrature strictly inside [-0.5, 0.5]^3:
            // isotropic up to 2nd order with zero centroid shift.
            const float s0=backprojectPoint(pixels,w,h,c,x+0.25f,y+0.25f,z+0.25f,distance,axisDistance,u0,v0,px,py);
            const float s1=backprojectPoint(pixels,w,h,c,x+0.25f,y-0.25f,z-0.25f,distance,axisDistance,u0,v0,px,py);
            const float s2=backprojectPoint(pixels,w,h,c,x-0.25f,y+0.25f,z-0.25f,distance,axisDistance,u0,v0,px,py);
            const float s3=backprojectPoint(pixels,w,h,c,x-0.25f,y-0.25f,z+0.25f,distance,axisDistance,u0,v0,px,py);
            const float avg=__fmul_rn(__fadd_rn(__fadd_rn(s0,s1),__fadd_rn(s2,s3)),0.25f);
            sum=__fadd_rn(sum,avg);
        }
    }
    accum[i]=sum;
}
__global__ void finish(float* values,size_t n,float scale){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i<n)values[i]=__fmul_rn(values[i],scale);
}
__global__ void storeFloat32Slab(const float* values,float* output,size_t n,float scale,size_t outputOffset){
    const size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(i<n)output[outputOffset+i]=__fmul_rn(values[i],scale);
}
__global__ void finishToUInt16(const float* values,uint16_t* output,size_t n,float scale,
    float low,float high,size_t outputOffset){
    const size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(i<n){
        const float value=__fmul_rn(values[i],scale);
        if(!isfinite(value)){output[outputOffset+i]=0;return;}
        double t=(static_cast<double>(value)-static_cast<double>(low)) /
                 (static_cast<double>(high)-static_cast<double>(low));
        if(!(t>0.0))t=0.0;
        if(t>1.0)t=1.0;
        output[outputOffset+i]=static_cast<uint16_t>(floor(t*65535.0+0.5));
    }
}
__global__ void clearUInt16Output(uint16_t* output,size_t n){
    const size_t stride=size_t(gridDim.x)*blockDim.x;
    for(size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;i<n;i+=stride)
        output[i]=0;
}
__global__ void clearFloatOutput(float* output,size_t n){
    const size_t stride=size_t(gridDim.x)*blockDim.x;
    for(size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;i<n;i+=stride)
        output[i]=0.0f;
}
__global__ void gatherWindowSamples(const float* values,float* samples,size_t firstIndex,
    size_t stride,size_t sampleCount){
    const size_t index=size_t(blockIdx.x)*blockDim.x+threadIdx.x;
    if(index<sampleCount)samples[index]=values[firstIndex+index*stride];
}
int cufftErr(cufftResult e,const char* where,char* message,size_t cap){
    if(e==CUFFT_SUCCESS)return 0;
    if(cap)snprintf(message,cap,"%s: cuFFT error %d",where,int(e));return 1;
}
int allocate(Session* s,const float* col,const float* row,const float* weight,const float* parker,const double* re,const double* im,
    const double* reParker,const double* imParker,
    const uint16_t* light,char* message,size_t cap){
    CHECK(cudaSetDevice(s->device));
    s->slab=s->z0=s->depth=s->batchCapacity=s->pending=s->uint16WrittenZ=0;
    s->uint16StorePass=false;
    s->accumulation=Accumulation::Invalid;
    int maxGrid=0;CHECK(cudaDeviceGetAttribute(&maxGrid,cudaDevAttrMaxGridDimX,s->device));
    size_t raw=0,ideal=0,fftCount=0,plane=0,perSlice=0;
    if(!checkedMul(s->rw,s->rh,raw)||raw>SIZE_MAX/sizeof(float)||
       !checkedMul(s->w,s->h,ideal)||ideal>SIZE_MAX/sizeof(float)||
       !checkedMul(s->n,s->h,fftCount)||fftCount>SIZE_MAX/sizeof(float2)||
       !checkedMul(s->nx,s->ny,plane)||!checkedMul(plane,sizeof(float),perSlice)){
        snprintf(message,cap,"CUDA reconstruction buffer size overflow");return 1;
    }
    if(maxGrid<=0||blocks(raw)>size_t(maxGrid)||blocks(ideal)>size_t(maxGrid)||
       blocks(fftCount)>size_t(maxGrid)||blocks(plane)>size_t(maxGrid)){
        snprintf(message,cap,"CUDA reconstruction exceeds the device's 1D launch limit");return 1;
    }
    s->framePixels=ideal;s->planePixels=plane;
    const size_t frameBytes=ideal*sizeof(float);
    CHECK(cudaStreamCreateWithFlags(&s->stream,cudaStreamNonBlocking));
    if(s->n>uint32_t(INT_MAX)||s->h>uint32_t(INT_MAX)){
        snprintf(message,cap,"cuFFT transform length or batch count exceeds INT_MAX");return 1;
    }
    if(cufftErr(cufftPlan1d(&s->fftForward,int(s->n),CUFFT_C2C,int(s->h)),"forward plan",message,cap)||
       cufftErr(cufftPlan1d(&s->fftInverse,int(s->n),CUFFT_C2C,int(s->h)),"inverse plan",message,cap))return 1;
    if(cufftErr(cufftSetStream(s->fftForward,s->stream),"forward stream",message,cap)||
       cufftErr(cufftSetStream(s->fftInverse,s->stream),"inverse stream",message,cap))return 1;
    CHECK(cudaMalloc((void**)&s->raw,raw*sizeof(uint16_t)));
    CHECK(cudaMalloc((void**)&s->line,raw*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->col,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->row,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->weight,ideal*sizeof(float)));
    if(parker){
        size_t parkerCount=0;
        if(!checkedMul(s->viewCount,s->w,parkerCount)||parkerCount>SIZE_MAX/sizeof(float)){
            snprintf(message,cap,"CUDA Parker table size overflow");return 1;
        }
        CHECK(cudaMalloc((void**)&s->parker,parkerCount*sizeof(float)));
        CHECK(cudaMemcpy(s->parker,parker,parkerCount*sizeof(float),cudaMemcpyHostToDevice));
    }
    // The mandatory slot comes first. Extra views may only use the remaining
    // budget after reserving the same slab depth as a single-view session.
    CHECK(cudaMalloc((void**)&s->filtered,frameBytes));
    CHECK(cudaMalloc((void**)&s->a,fftCount*sizeof(float2)));
    CHECK(cudaMalloc((void**)&s->kernel,s->n*sizeof(float2)));
    if(reParker&&imParker){
        CHECK(cudaMalloc((void**)&s->aParker,fftCount*sizeof(float2)));
        CHECK(cudaMalloc((void**)&s->kernelParker,s->n*sizeof(float2)));
    }
    CHECK(cudaMemcpy(s->col,col,ideal*sizeof(float),cudaMemcpyHostToDevice));
    CHECK(cudaMemcpy(s->row,row,ideal*sizeof(float),cudaMemcpyHostToDevice));
    CHECK(cudaMemcpy(s->weight,weight,ideal*sizeof(float),cudaMemcpyHostToDevice));
    if(light){CHECK(cudaMalloc((void**)&s->light,raw*sizeof(uint16_t)));CHECK(cudaMemcpy(s->light,light,raw*sizeof(uint16_t),cudaMemcpyHostToDevice));}
    float2* temp=(float2*)malloc(s->n*sizeof(float2));
    if(!temp){snprintf(message,cap,"host FFT coefficient allocation failed");return 1;}
    for(uint32_t i=0;i<s->n;++i)temp[i]=make_float2(float(re[i]),float(im[i]));
    cudaError_t e=cudaMemcpy(s->kernel,temp,s->n*sizeof(float2),cudaMemcpyHostToDevice);
    if(e==cudaSuccess&&reParker&&imParker){
        for(uint32_t i=0;i<s->n;++i)temp[i]=make_float2(float(reParker[i]),float(imParker[i]));
        e=cudaMemcpy(s->kernelParker,temp,s->n*sizeof(float2),cudaMemcpyHostToDevice);
    }
    if(e!=cudaSuccess){free(temp);return err(e,"kernel upload",message,cap);}
    free(temp);
    size_t available=0,total=0;CHECK(cudaMemGetInfo(&available,&total));
    size_t budget=budgetFor(available);
    if(s->uint16Output){
        if(!s->outputUInt16&&s->sharedOutputType==1)
            s->outputUInt16=static_cast<uint16_t*>(s->sharedOutput);
        if(!s->outputUInt16){
            CHECK(cudaMalloc((void**)&s->outputUInt16,s->outputVoxels*sizeof(uint16_t)));
            s->ownsOutputUInt16=true;
        }
        if(!s->sampleScratch){
            s->sampleScratchCount=size_t{1}<<20;
            CHECK(cudaMalloc((void**)&s->sampleScratch,s->sampleScratchCount*sizeof(float)));
        }
    }
    if(s->uint16Output&&s->outputUInt16&&!s->sharedOutput){
            const size_t requiredClearBlocks=blocks(s->outputVoxels);
            const unsigned clearBlocks=static_cast<unsigned>(requiredClearBlocks>size_t(maxGrid)
                ? size_t(maxGrid) : requiredClearBlocks);
            clearUInt16Output<<<clearBlocks,threads,0,s->stream>>>(s->outputUInt16,s->outputVoxels);
            CHECK(cudaGetLastError());
            CHECK(cudaStreamSynchronize(s->stream));
            CHECK(cudaMemGetInfo(&available,&total));
            budget=budgetFor(available);
    }
    const size_t maxLaunchPixels=size_t(maxGrid)>SIZE_MAX/threads?SIZE_MAX:size_t(maxGrid)*threads;
    size_t layers=budget/perSlice;
    if(s->sharedOutput&&s->sharedOutputType==RC_OUTPUT_FLOAT32&&!s->sharedOutputHostMapped)
        layers=s->nz;
    if(layers>maxLaunchPixels/plane)layers=maxLaunchPixels/plane;
    uint32_t plannedSlab=internalLimit("VGPROMAX_FDK_CUDA_MAX_SLAB_DEPTH",
        uint32_t(layers>s->nz?s->nz:layers));
    s->slab=s->sharedOutput&&(s->sharedOutputType==RC_OUTPUT_UINT16||s->sharedOutputHostMapped)
        ?sharedSlabLimit(s->nz,plannedSlab):plannedSlab;
    if(!s->slab){snprintf(message,cap,"insufficient VRAM for one reconstruction Z layer");return 1;}
    // Float32 resident mode uses the full allocation as the result. UInt16
    // resident mode uses a bounded FP32 accumulator slab and writes each
    // quantized slab into the full-volume UInt16 allocation.
    if(s->sharedOutput&&s->sharedOutputType==RC_OUTPUT_FLOAT32&&!s->sharedOutputHostMapped){
        s->accum=static_cast<float*>(s->sharedOutput);
        s->accumIsSharedOutput=true;
    }else{
        CHECK(cudaMalloc((void**)&s->accum,plane*s->slab*sizeof(float)));
    }
    const uint32_t upper=internalLimit("VGPROMAX_FDK_CUDA_MAX_BATCH",maxBatch);
    const size_t slabBudget=s->accumIsSharedOutput?0:perSlice*s->slab;
    const size_t extraBudget=budget>slabBudget?(budget-slabBudget)/frameBytes:0;
    uint32_t extra=extraBudget>=upper-1?upper-1:uint32_t(extraBudget);
    while(extra){
        e=cudaMalloc((void**)&s->filteredTail,size_t(extra)*frameBytes);
        if(e==cudaSuccess)break;
        if(e!=cudaErrorMemoryAllocation)return err(e,"CUDA extra filtered-view allocation",message,cap);
        // cudaMalloc may leave the expected OOM in this thread's launch error
        // slot. Clear only that error before trying a smaller allocation.
        const auto pendingError=cudaGetLastError();
        if(pendingError!=cudaSuccess&&pendingError!=cudaErrorMemoryAllocation)
            return err(pendingError,"CUDA extra filtered-view allocation retry",message,cap);
        s->filteredTail=nullptr;
        extra/=2;
    }
    s->batchCapacity=extra+1;
    s->workspaceReleased=false;
    return 0;
}

int enqueueFilter(Session* s,const uint16_t* raw,float* destination,uint32_t frameIndex,char* message,size_t cap){
    const size_t rawCount=size_t(s->rw)*s->rh;
    const size_t fftCount=size_t(s->n)*s->h;
    CHECK(cudaMemcpyAsync(s->raw,raw,rawCount*sizeof(uint16_t),cudaMemcpyHostToDevice,s->stream));
    lineIntegral<<<grid(rawCount),threads,0,s->stream>>>(s->raw,s->light,s->line,rawCount);
    CHECK(cudaGetLastError());
    if(s->aParker&&s->kernelParker&&s->parker){
        prepareSplit<<<grid(fftCount),threads,0,s->stream>>>(s->line,s->rw,s->rh,s->col,s->row,s->weight,
            s->parker,frameIndex,s->a,s->aParker,s->w,s->h,s->n);
        CHECK(cudaGetLastError());
        if(cufftErr(cufftExecC2C(s->fftForward,reinterpret_cast<cufftComplex*>(s->a),reinterpret_cast<cufftComplex*>(s->a),CUFFT_FORWARD),"forward FFT",message,cap))return 1;
        if(cufftErr(cufftExecC2C(s->fftForward,reinterpret_cast<cufftComplex*>(s->aParker),reinterpret_cast<cufftComplex*>(s->aParker),CUFFT_FORWARD),"forward Parker FFT",message,cap))return 1;
        combineSpectrum<<<grid(fftCount),threads,0,s->stream>>>(s->a,s->aParker,s->kernel,s->kernelParker,fftCount,s->n);
        CHECK(cudaGetLastError());
    }else{
        prepare<<<grid(fftCount),threads,0,s->stream>>>(s->line,s->rw,s->rh,s->col,s->row,s->weight,
            s->parker,s->parker?frameIndex:0,s->a,s->w,s->h,s->n);
        CHECK(cudaGetLastError());
        if(cufftErr(cufftExecC2C(s->fftForward,reinterpret_cast<cufftComplex*>(s->a),reinterpret_cast<cufftComplex*>(s->a),CUFFT_FORWARD),"forward FFT",message,cap))return 1;
        multiplySpectrum<<<grid(fftCount),threads,0,s->stream>>>(s->a,s->kernel,fftCount,s->n);
        CHECK(cudaGetLastError());
    }
    if(cufftErr(cufftExecC2C(s->fftInverse,reinterpret_cast<cufftComplex*>(s->a),reinterpret_cast<cufftComplex*>(s->a),CUFFT_INVERSE),"inverse FFT",message,cap))return 1;
    extract<<<grid(s->framePixels),threads,0,s->stream>>>(s->a,destination,s->w,s->h,s->n,s->verticalSmoothing);
    CHECK(cudaGetLastError());return 0;
}
int enqueueProject(Session* s,uint32_t z0,uint32_t depth,uint32_t count,const BatchGeometry& geometry,
    char* message,size_t cap){
    float* slabAccum=s->accumIsSharedOutput?s->accum+size_t(z0)*s->planePixels:s->accum;
    if(s->subvoxelSupersampling){
        project<true><<<grid(s->planePixels*depth),threads,0,s->stream>>>(s->filtered,s->filteredTail,slabAccum,s->w,s->h,
            s->nx,s->ny,depth,z0,count,geometry,s->distance,s->axisDistance,s->u0,s->v0,s->px,s->py);
    }else{
        project<false><<<grid(s->planePixels*depth),threads,0,s->stream>>>(s->filtered,s->filteredTail,slabAccum,s->w,s->h,
            s->nx,s->ny,depth,z0,count,geometry,s->distance,s->axisDistance,s->u0,s->v0,s->px,s->py);
    }
    CHECK(cudaGetLastError());return 0;
}
int flush(Session* s,char* message,size_t cap){
    if(s->pending){
        const auto count=s->pending;
        // This batch is consumed on submission, not eligible to retry after an error.
        s->pending=0;
        if(enqueueProject(s,s->z0,s->depth,count,s->geometry,message,cap)){
            s->accumulation=Accumulation::Invalid;return 1;
        }
    }
    if(err(cudaStreamSynchronize(s->stream),"CUDA batch synchronization",message,cap)){
        s->accumulation=Accumulation::Invalid;return 1;
    }
    return 0;
}
int validateOutput(const Session* s,float scale,char* message,size_t cap){
    if(!isfinite(scale)||s->accumulation==Accumulation::Invalid){
        snprintf(message,cap,"invalid CUDA output scale or accumulated volume");return 1;
    }
    // The public scale is fixed per reconstruction handle. A private caller
    // must not rescale the finalized volume (including a different signed zero).
    if(s->accumulation==Accumulation::Finalized&&memcmp(&scale,&s->finalizedScale,sizeof(scale))){
        snprintf(message,cap,"CUDA volume was finalized with a different scale");return 1;
    }
    return 0;
}
}
extern "C" {
RC_EXPORT bool RC_CALL RSCuda_GetBelowFloorPciAddress(int device,RSCudaPciAddress* address){
    cudaDeviceProp prop{};
    if(cudaGetDeviceProperties(&prop,device)!=cudaSuccess||!belowFloor(prop))return false;
    *address={prop.pciDomainID,prop.pciBusID,prop.pciDeviceID};
    return true;
}
RC_EXPORT RSCudaProbeResult RC_CALL RSCuda_Probe(int device,int* visibleCount,char* name,size_t nameCap,char* message,size_t cap){
    int count=0;
    const auto countStatus=cudaGetDeviceCount(&count);
    *visibleCount=countStatus==cudaSuccess?count:0;
    if(countStatus==cudaErrorNoDevice || (countStatus==cudaSuccess&&!count)){
        snprintf(message,cap,"CUDA runtime reports no visible device");
        return RC_PROBE_NO_DEVICE;
    }
    if(countStatus!=cudaSuccess){
        err(countStatus,"cudaGetDeviceCount",message,cap);
        return countStatus==cudaErrorInsufficientDriver||countStatus==cudaErrorInitializationError
            ?RC_PROBE_NO_DRIVER:RC_PROBE_ERROR;
    }
    if(device<0||device>=count){
        snprintf(message,cap,"invalid CUDA device index %d (visible devices=%d)",device,count);
        return RC_PROBE_BAD_DEVICE;
    }
    cudaDeviceProp prop{};
    if(err(cudaGetDeviceProperties(&prop,device),"cudaGetDeviceProperties",message,cap))return RC_PROBE_ERROR;
    if(belowFloor(prop)){
        constexpr int floor=buildCapabilityFloor();
        snprintf(message,cap,"CUDA device %d has compute capability %d.%d, below this FDK build's minimum %d.%d",
            device,prop.major,prop.minor,floor/100,(floor%100)/10);
        return RC_PROBE_BELOW_FLOOR;
    }
    int previous=-1;
    if(err(cudaGetDevice(&previous),"cudaGetDevice",message,cap))return RC_PROBE_ERROR;
    if(device!=previous&&err(cudaSetDevice(device),"cudaSetDevice",message,cap))return RC_PROBE_ERROR;
    cudaFuncAttributes attributes{};
    const auto kernelStatus=cudaFuncGetAttributes(&attributes,project<false>);
    const auto restoreStatus=device!=previous?cudaSetDevice(previous):cudaSuccess;
    if(err(kernelStatus,"FDK project kernel unavailable on selected CUDA device",message,cap)||
       err(restoreStatus,"restoring previous CUDA device",message,cap))return RC_PROBE_ERROR;
    snprintf(name,nameCap,"%s",prop.name);
    return RC_PROBE_READY;
}
RC_EXPORT void RC_CALL RSCuda_Synchronize(void* session){
    Session* s=(Session*)session;if(s){
        if(cudaSetDevice(s->device)==cudaSuccess&&s->stream)cudaStreamSynchronize(s->stream);
        s->pending=0;s->legacyFiltered=false;
    }
}
RC_EXPORT void RC_CALL RSCuda_Destroy(void* session){
    Session* s=(Session*)session;if(!s)return;cudaSetDevice(s->device);
    releaseWorkspace(s);if(s->ownsOutputUInt16)cudaFree(s->outputUInt16);s->outputUInt16=nullptr;free(s);
}
RC_EXPORT int RC_CALL RSCuda_Create(int device,uint32_t rw,uint32_t rh,uint32_t w,uint32_t h,uint32_t n,
    uint32_t nx,uint32_t ny,uint32_t nz,uint32_t viewCount,const float* col,const float* row,const float* weight,
    const float* parkerWeights,
    const double* re,const double* im,const double* reParker,const double* imParker,
    float u0,float v0,float px,float py,float distance,float axisDistance,
    float verticalSmoothing,int subvoxelSupersampling,
    const uint16_t* light,void* sharedOutput,void* hostAddress,size_t outputBytes,int outputType,int hostMapped,
    void** out,char* message,size_t cap){
    if(!out){snprintf(message,cap,"missing CUDA session output");return 1;}
    *out=nullptr;
    // w <= radix-2 n and h <= 2^31 keep clamped FP32 indices convertible.
    if(!rw||!rh||!w||!h||h>0x80000000u||n<2||(n&(n-1))||w>n||!nx||!ny||!nz||!viewCount||!col||!row||!weight||!re||!im||
       (static_cast<bool>(reParker)!=static_cast<bool>(imParker))||((reParker||imParker)&&!parkerWeights)){
        snprintf(message,cap,"invalid CUDA reconstruction dimensions or filter coefficients");return 1;
    }
    if(!isfinite(u0)||!isfinite(v0)||!isfinite(px)||!isfinite(py)||!isfinite(distance)||
       !isfinite(axisDistance)||!(px>0.0f)||!(py>0.0f)||
       !isfinite(verticalSmoothing)||verticalSmoothing<0.0f||verticalSmoothing>0.25f||
       (subvoxelSupersampling!=0&&subvoxelSupersampling!=1)){
        snprintf(message,cap,"invalid FP32 CUDA backprojection geometry");return 1;
    }
    int count=0;CHECK(cudaGetDeviceCount(&count));
    if(device<0||device>=count){snprintf(message,cap,"invalid CUDA device index %d (devices=%d)",device,count);return 1;}
    size_t outputPlane=0,outputVoxels=0;
    if(!checkedMul(nx,ny,outputPlane)||!checkedMul(outputPlane,nz,outputVoxels)){
        snprintf(message,cap,"CUDA output volume size overflow");return 1;
    }
    Session* s=(Session*)calloc(1,sizeof(Session));if(!s){snprintf(message,cap,"session allocation failed");return 1;}
    s->device=device;s->rw=rw;s->rh=rh;s->w=w;s->h=h;s->n=n;s->nx=nx;s->ny=ny;s->nz=nz;s->viewCount=viewCount;
    s->outputVoxels=outputVoxels;
    s->hostCol=col;s->hostRow=row;s->hostWeight=weight;s->hostParkerWeights=parkerWeights;
    s->hostKernelReal=re;s->hostKernelImag=im;
    s->hostKernelParkerReal=reParker;s->hostKernelParkerImag=imParker;
    s->hostLight=light;
    s->u0=u0;s->v0=v0;s->px=px;s->py=py;s->distance=distance;s->axisDistance=axisDistance;
    s->verticalSmoothing=verticalSmoothing;
    s->subvoxelSupersampling=subvoxelSupersampling!=0;
    if(sharedOutput&&validateSharedOutput(s,sharedOutput,hostAddress,outputBytes,outputType,
                                          hostMapped!=0,message,cap)){
        RSCuda_Destroy(s);return 1;
    }
    if(allocate(s,col,row,weight,parkerWeights,re,im,reParker,imParker,light,message,cap)){RSCuda_Destroy(s);return 1;}
    *out=s;return 0;
}
RC_EXPORT uint32_t RC_CALL RSCuda_SlabDepth(void* session){return ((Session*)session)->slab;}
RC_EXPORT uint32_t RC_CALL RSCuda_BatchCapacity(void* session){return session?((Session*)session)->batchCapacity:0;}
int bindOutput(Session* s,void* output,void* hostAddress,size_t byteLength,int dataType,bool hostMapped,
    char* message,size_t cap){
    if(!s||!output||(dataType!=0&&dataType!=1)||s->z0||s->depth||s->pending||s->uint16Output){
        snprintf(message,cap,"shared CUDA output must be bound before reconstruction starts");return 1;
    }
    if(validateSharedOutput(s,output,hostAddress,byteLength,dataType,hostMapped,message,cap))return 1;
    releaseWorkspace(s);
    if(allocate(s,s->hostCol,s->hostRow,s->hostWeight,s->hostParkerWeights,
                s->hostKernelReal,s->hostKernelImag,s->hostKernelParkerReal,s->hostKernelParkerImag,
                s->hostLight,message,cap)){
        releaseWorkspace(s);
        return 1;
    }
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_BindOutput(void* session,void* output,size_t byteLength,int dataType,
    char* message,size_t cap){
    return bindOutput((Session*)session,output,nullptr,byteLength,dataType,false,message,cap);
}
RC_EXPORT int RC_CALL RSCuda_BindHostOutput(void* session,void* hostAddress,void* deviceAlias,
    size_t byteLength,int dataType,
    char* message,size_t cap){
    return bindOutput((Session*)session,deviceAlias,hostAddress,byteLength,dataType,true,message,cap);
}
RC_EXPORT int RC_CALL RSCuda_StoreFloat32Slab(void* session,float scale,size_t outputOffset,
    char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    const size_t count=s->planePixels*s->depth;
    const bool lastSlab=s->depth==s->nz-s->z0;
    if(!s->sharedOutput||s->sharedOutputType!=0||!s->depth||s->pending||
       s->accumulation!=Accumulation::Writable||!isfinite(scale)||
       outputOffset!=size_t(s->z0)*s->planePixels||
       outputOffset>s->outputVoxels||count>s->outputVoxels-outputOffset){
        snprintf(message,cap,"invalid shared Float32 output slab state");return 1;
    }
    if(s->accumIsSharedOutput){
        finish<<<grid(count),threads,0,s->stream>>>(static_cast<float*>(s->sharedOutput)+outputOffset,count,scale);
    }else{
        storeFloat32Slab<<<grid(count),threads,0,s->stream>>>(s->accum,static_cast<float*>(s->sharedOutput),
            count,scale,outputOffset);
    }
    CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));
    s->accumulation=Accumulation::Finalized;
    s->finalizedScale=scale;
    if(lastSlab&&!s->workspaceReleased)releaseWorkspace(s);
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_EnableUInt16Output(void* session,char* message,size_t cap){
    Session* s=(Session*)session;
    if(!s){snprintf(message,cap,"missing CUDA session");return 1;}
    if(s->uint16Output)return 0;
    if(s->z0||s->depth||s->pending){snprintf(message,cap,"UInt16 output must be enabled before CUDA reconstruction begins");return 1;}
    releaseWorkspace(s);
    if(s->sharedOutput&&s->sharedOutputType!=1){snprintf(message,cap,"shared UInt16 output type does not match the reconstruction");return 1;}
    s->uint16Output=true;
    if(allocate(s,s->hostCol,s->hostRow,s->hostWeight,s->hostParkerWeights,s->hostKernelReal,s->hostKernelImag,
                s->hostKernelParkerReal,s->hostKernelParkerImag,s->hostLight,message,cap)){
        releaseWorkspace(s);
        return 1;
    }
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_Reinitialize(void* session,char* message,size_t cap){
    Session* s=(Session*)session;
    if(!s){snprintf(message,cap,"missing CUDA session");return 1;}
    CHECK(cudaSetDevice(s->device));
    if(!s->workspaceReleased){
        CHECK(cudaStreamSynchronize(s->stream));
        if(!s->uint16Output&&s->outputUInt16&&s->ownsOutputUInt16){
            CHECK(cudaFree(s->outputUInt16));
            s->outputUInt16=nullptr;
            s->ownsOutputUInt16=false;
        }
        s->pending=0;
        s->legacyFiltered=false;
        s->z0=0;
        s->depth=0;
        s->uint16WindowPass=false;
        s->uint16StorePass=false;
        s->uint16WrittenZ=0;
        s->convertedUInt16Output=false;
        s->accumulation=Accumulation::Invalid;
        s->finalizedScale=0.0f;
        return 0;
    }
    if(s->convertedUInt16Output){
        if(s->ownsOutputUInt16)CHECK(cudaFree(s->outputUInt16));
        s->outputUInt16=nullptr;
        s->ownsOutputUInt16=false;
        s->convertedUInt16Output=false;
    }
    if(allocate(s,s->hostCol,s->hostRow,s->hostWeight,s->hostParkerWeights,s->hostKernelReal,s->hostKernelImag,
                s->hostKernelParkerReal,s->hostKernelParkerImag,s->hostLight,message,cap)){
        releaseWorkspace(s);
        return 1;
    }
    s->uint16WrittenZ=0;
    s->uint16StorePass=false;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_Begin(void* session,uint32_t z0,uint32_t depth,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!depth||depth>s->slab||z0>s->nz-depth){snprintf(message,cap,"invalid CUDA slab");return 1;}
    if((s->uint16WindowPass||s->uint16StorePass)&&z0!=s->uint16WrittenZ){
        snprintf(message,cap,"UInt16 output slabs must be replayed in increasing Z order");return 1;
    }
    s->accumulation=Accumulation::Invalid;
    CHECK(cudaStreamSynchronize(s->stream));
    s->pending=0;s->legacyFiltered=false;
    float* slabAccum=s->accumIsSharedOutput?s->accum+size_t(z0)*s->planePixels:s->accum;
    const size_t slabValues=s->planePixels*depth;
    if(s->accumIsSharedOutput){
        clearFloatOutput<<<grid(slabValues),threads,0,s->stream>>>(slabAccum,slabValues);
        CHECK(cudaGetLastError());
    }else{
        CHECK(cudaMemsetAsync(slabAccum,0,slabValues*sizeof(float),s->stream));
    }
    s->z0=z0;s->depth=depth;s->accumulation=Accumulation::Writable;return 0;
}
RC_EXPORT int RC_CALL RSCuda_Filter(void* session,const uint16_t* raw,uint32_t frameIndex,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!raw||s->pending){snprintf(message,cap,"CUDA single-view filter needs valid input and no pending batch");return 1;}
    s->legacyFiltered=false;
    if(frameIndex>=s->viewCount){snprintf(message,cap,"CUDA Parker frame index is out of range");return 1;}
    if(enqueueFilter(s,raw,s->filtered,frameIndex,message,cap)){
        cudaStreamSynchronize(s->stream);return 1;
    }
    CHECK(cudaStreamSynchronize(s->stream));s->legacyFiltered=true;return 0;
}
RC_EXPORT int RC_CALL RSCuda_EnqueueFrame(void* session,const uint16_t* raw,const float* coefficients,uint32_t frameIndex,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!raw||!coefficients||!s->depth||frameIndex>=s->viewCount){snprintf(message,cap,"CUDA enqueue needs raw data, geometry, frame index and an active slab");return 1;}
    if(s->accumulation!=Accumulation::Writable){snprintf(message,cap,"CUDA volume is not writable; begin a new slab before enqueueing");return 1;}
    if(s->pending==s->batchCapacity){snprintf(message,cap,"CUDA batch is full; flush before enqueueing");return 1;}
    s->legacyFiltered=false;
    const auto slot=s->pending;
    float* destination=slot?s->filteredTail+size_t(slot-1)*s->framePixels:s->filtered;
    if(enqueueFilter(s,raw,destination,frameIndex,message,cap))return 1;
    memcpy(s->geometry.view[slot].q,coefficients,sizeof(Coeff));
    ++s->pending;return 0;
}
RC_EXPORT int RC_CALL RSCuda_Flush(void* session,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));return flush(s,message,cap);
}
RC_EXPORT int RC_CALL RSCuda_Frame(void* session,const uint16_t* raw,const float* coefficients,uint32_t frameIndex,char* message,size_t cap){
    Session* s=(Session*)session;
    if(s->pending){snprintf(message,cap,"CUDA single-frame path requires no pending batch");return 1;}
    if(RSCuda_EnqueueFrame(s,raw,coefficients,frameIndex,message,cap)||RSCuda_Flush(s,message,cap)){
        RSCuda_Synchronize(s);return 1;
    }
    s->legacyFiltered=true;return 0;
}
RC_EXPORT int RC_CALL RSCuda_AccumulateHost(void* session,uint32_t z0,uint32_t depth,
    const float* coefficients,float* accum,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!depth||depth>s->slab||z0>s->nz-depth){snprintf(message,cap,"invalid CUDA slab");return 1;}
    if(!coefficients||!accum||s->pending||!s->legacyFiltered||s->accumulation!=Accumulation::Writable){
        snprintf(message,cap,"CUDA host accumulation requires a single filtered view and a writable volume");return 1;
    }
    const size_t count=s->planePixels*depth;
    CHECK(cudaMemcpyAsync(s->accum,accum,count*sizeof(float),cudaMemcpyHostToDevice,s->stream));
    BatchGeometry geometry{};memcpy(geometry.view[0].q,coefficients,sizeof(Coeff));
    if(enqueueProject(s,z0,depth,1,geometry,message,cap)){cudaStreamSynchronize(s->stream);return 1;}
    CHECK(cudaMemcpyAsync(accum,s->accum,count*sizeof(float),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));return 0;
}
RC_EXPORT int RC_CALL RSCuda_Read(void* session,float* output,float scale,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!output||!s->depth){snprintf(message,cap,"CUDA read requires an active slab and destination");return 1;}
    if(validateOutput(s,scale,message,cap))return 1;
    if(s->pending&&flush(s,message,cap))return 1;
    const size_t count=s->planePixels*s->depth;
    // Host compatibility may read an incomplete scan and then append more
    // views. Scale the requested host snapshot in place, never the active sum.
    CHECK(cudaMemcpyAsync(output,s->accum,count*sizeof(float),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));
    if(s->accumulation==Accumulation::Writable)for(size_t i=0;i<count;++i)output[i]*=scale;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_GetOutputPointer(void* session,float scale,const void** output,char* message,size_t cap){
    if(!output){snprintf(message,cap,"missing CUDA output pointer destination");return 1;}
    *output=nullptr;
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(s->z0||s->depth!=s->nz){snprintf(message,cap,"complete volume is not contiguous in CUDA memory");return 1;}
    if(validateOutput(s,scale,message,cap))return 1;
    if(s->accumulation!=Accumulation::Finalized){
        if(s->pending&&flush(s,message,cap))return 1;
        const size_t count=s->planePixels*s->nz;
        // A failed in-place kernel may have modified part of the result.
        // Never retry scaling or publish that allocation until a new Begin.
        s->accumulation=Accumulation::Invalid;
        finish<<<grid(count),threads,0,s->stream>>>(s->accum,count,scale);
        CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));
        s->finalizedScale=scale;s->accumulation=Accumulation::Finalized;
    }
    *output=s->accum;return 0;
}
RC_EXPORT int RC_CALL RSCuda_BeginUInt16WindowPass(void* session,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16Output||!s->outputUInt16||s->workspaceReleased||s->z0||s->depth||s->pending){
        snprintf(message,cap,"invalid CUDA UInt16 window pass state");return 1;
    }
    if(!s->sampleScratch){
        s->sampleScratchCount=size_t{1}<<20;
        const auto status=cudaMalloc((void**)&s->sampleScratch,s->sampleScratchCount*sizeof(float));
        if(err(status,"CUDA UInt16 window sample allocation",message,cap))return 1;
    }
    s->uint16WindowPass=true;s->uint16StorePass=false;s->uint16WrittenZ=0;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_ReadUInt16WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,float scale,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16Output||!output||!s->accum||!s->depth||s->pending||
       s->accumulation!=Accumulation::Writable||!stride||sampleCount>s->sampleScratchCount||
       (sampleCount&&firstIndex>=s->planePixels*s->depth)||sampleCount&&
           (sampleCount-1)>(s->planePixels*s->depth-1-firstIndex)/stride||!isfinite(scale)){
        snprintf(message,cap,"invalid CUDA UInt16 window sampling request");return 1;
    }
    if(!sampleCount)return 0;
    if(s->pending&&flush(s,message,cap))return 1;
    // Sample indices are global-volume indices. Convert them to slab-local
    // offsets and compact into a temporary device buffer before host transfer.
    gatherWindowSamples<<<grid(sampleCount),threads,0,s->stream>>>(s->accum,s->sampleScratch,firstIndex,stride,sampleCount);
    CHECK(cudaGetLastError());
    CHECK(cudaMemcpyAsync(output,s->sampleScratch,sampleCount*sizeof(float),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));
    for(size_t index=0;index<sampleCount;++index)output[index]*=scale;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_EndUInt16WindowSlab(void* session,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16WindowPass||!s->depth||s->z0!=s->uint16WrittenZ||s->pending||
       s->accumulation!=Accumulation::Writable){
        snprintf(message,cap,"invalid CUDA UInt16 window slab completion");return 1;
    }
    if(s->pending&&flush(s,message,cap))return 1;
    s->uint16WrittenZ+=s->depth;s->accumulation=Accumulation::Finalized;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_EndUInt16WindowPass(void* session,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16WindowPass||s->z0+s->depth!=s->nz||!s->depth||s->pending||
       s->uint16WrittenZ!=s->nz||s->accumulation==Accumulation::Invalid){
        snprintf(message,cap,"incomplete CUDA UInt16 window pass");return 1;
    }
    // The store pass begins a fresh Z traversal over the same accumulator.
    // Clear the completed window-pass slab so BeginUInt16StorePass can enforce
    // the normal between-slabs state and the next Begin starts at Z zero.
    s->uint16WindowPass=false;s->uint16WrittenZ=0;s->z0=0;s->depth=0;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_BeginUInt16StorePass(void* session,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16Output||!s->outputUInt16||s->workspaceReleased||s->uint16WindowPass||s->z0||s->depth||s->pending){
        snprintf(message,cap,"invalid CUDA UInt16 store pass state");return 1;
    }
    s->uint16StorePass=true;s->uint16WrittenZ=0;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_StoreUInt16Slab(void* session,float scale,float low,float high,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16Output||!s->uint16StorePass||!s->outputUInt16||!s->accum||!s->depth||s->pending||
       s->accumulation!=Accumulation::Writable||s->z0!=s->uint16WrittenZ||
       s->depth>s->nz-s->z0||!isfinite(scale)||!isfinite(low)||!isfinite(high)||!(high>low)){
        snprintf(message,cap,"invalid CUDA UInt16 output slab state");return 1;
    }
    const size_t count=s->planePixels*s->depth;
    finishToUInt16<<<grid(count),threads,0,s->stream>>>(s->accum,s->outputUInt16,count,scale,low,high,size_t(s->z0)*s->planePixels);
    CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));
    s->uint16WrittenZ+=s->depth;
    s->accumulation=Accumulation::Finalized;
    s->finalizedScale=scale;
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_GetUInt16OutputPointer(void* session,const void** output,char* message,size_t cap){
    if(!output){snprintf(message,cap,"missing CUDA UInt16 output pointer destination");return 1;}
    *output=nullptr;
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->uint16Output||!s->uint16StorePass||!s->outputUInt16||s->uint16WrittenZ!=s->nz||
       s->accumulation==Accumulation::Invalid){
        snprintf(message,cap,"complete UInt16 device output is unavailable");return 1;
    }
    if(!s->workspaceReleased)releaseWorkspace(s);
    *output=s->outputUInt16;return 0;
}
RC_EXPORT int RC_CALL RSCuda_ReadFloat32WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(s->uint16Output||s->convertedUInt16Output||s->workspaceReleased||!s->accum||!output||
       s->z0||s->depth!=s->nz||s->accumulation!=Accumulation::Finalized||!stride||
       sampleCount>(size_t{1}<<20)||(sampleCount&&firstIndex>=s->outputVoxels)||
       (sampleCount&&(sampleCount-1)>(s->outputVoxels-1-firstIndex)/stride)){
        snprintf(message,cap,"invalid completed Float32 window sampling request");return 1;
    }
    if(!sampleCount)return 0;
    if(!s->sampleScratch){
        s->sampleScratchCount=size_t{1}<<20;
        const auto status=cudaMalloc((void**)&s->sampleScratch,s->sampleScratchCount*sizeof(float));
        if(err(status,"CUDA Float32 window sample allocation",message,cap))return 1;
    }
    gatherWindowSamples<<<grid(sampleCount),threads,0,s->stream>>>(s->accum,s->sampleScratch,firstIndex,stride,sampleCount);
    CHECK(cudaGetLastError());
    CHECK(cudaMemcpyAsync(output,s->sampleScratch,sampleCount*sizeof(float),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_ConvertFloat32ToUInt16(void* session,float low,float high,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(s->uint16Output||s->workspaceReleased||!s->accum||s->z0||s->depth!=s->nz||
       s->accumulation!=Accumulation::Finalized||!isfinite(low)||!isfinite(high)||!(high>low)){
        snprintf(message,cap,"invalid Float32 to UInt16 device conversion state");return 1;
    }
    if(!s->outputUInt16){
        size_t outputBytes=0;
        if(!checkedMul(s->outputVoxels,sizeof(uint16_t),outputBytes)){
            snprintf(message,cap,"UInt16 device output size overflow");return 1;
        }
        CHECK(cudaMalloc((void**)&s->outputUInt16,outputBytes));
        s->ownsOutputUInt16=true;
    }
    s->convertedUInt16Output=false;
    finishToUInt16<<<grid(s->outputVoxels),threads,0,s->stream>>>(
        s->accum,s->outputUInt16,s->outputVoxels,1.0f,low,high,0);
    CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));
    s->convertedUInt16Output=true;
    // Publish only the compact result after conversion has completed.
    releaseWorkspace(s);
    return 0;
}
RC_EXPORT int RC_CALL RSCuda_GetConvertedUInt16OutputPointer(void* session,const void** output,
    char* message,size_t cap){
    if(!output){snprintf(message,cap,"missing converted UInt16 device pointer destination");return 1;}
    *output=nullptr;
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!s->convertedUInt16Output||!s->outputUInt16){
        snprintf(message,cap,"converted UInt16 device output is unavailable");return 1;
    }
    *output=s->outputUInt16;return 0;
}
}
