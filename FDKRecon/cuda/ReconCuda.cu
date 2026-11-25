// All string literals ASCII for nvcc/MSVC source-codepage portability.
#include <cuda_runtime.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "ReconCudaABI.h"
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef _WIN32
#define RC_EXPORT
#else
#define RC_EXPORT __attribute__((visibility("hidden")))
#endif
namespace {
struct Session {
    int device;
    uint32_t rw,rh,w,h,n,nx,ny,nz,slab,z0,depth,bits;
    double u0,v0,px,py,distance,axisDistance;
    cudaStream_t stream;
    uint16_t *raw,*light;
    float *line,*col,*row,*weight,*filtered,*output;
    float2 *a,*b,*kernel,*twiddle;
    double* accum;
};
int err(cudaError_t e,const char* where,char* message,size_t cap){
    if(e==cudaSuccess)return 0;
    if(cap)snprintf(message,cap,"%s: %s",where,cudaGetErrorString(e));return 1;
}
#define CHECK(call) do { if(err((call),#call,message,cap))return 1; } while(0)
__device__ float2 add(float2 a,float2 b){return make_float2(a.x+b.x,a.y+b.y);}
__device__ float2 sub(float2 a,float2 b){return make_float2(a.x-b.x,a.y-b.y);}
__device__ float2 mul(float2 a,float2 b){return make_float2(a.x*b.x-a.y*b.y,a.x*b.y+a.y*b.x);}
__device__ uint32_t reverse(uint32_t n,uint32_t bits){return __brev(n)>>(32-bits);}
__global__ void lineIntegral(const uint16_t* raw,const uint16_t* light,float* line,size_t count){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=count)return;
    double i0=light?(double(light[i])>1?double(light[i]):1):65535;
    double v=raw[i];if(v<1)v=1;if(v>i0)v=i0;line[i]=float(-log(v/i0));
}
__device__ float interp(const float* data,uint32_t w,uint32_t h,double col,double row){
    if(col<-.0002||row<-.0002||col>double(w-1)+.0002||row>double(h-1)+.0002)return 0;
    col=fmax(0.0,fmin(double(w-1),col));row=fmax(0.0,fmin(double(h-1),row));
    uint32_t c=uint32_t(col),r=uint32_t(row),c1=c+1<w?c+1:c,r1=r+1<h?r+1:r;
    double fc=col-c,fr=row-r;
    double top=double(data[size_t(r)*w+c])*(1-fc)+double(data[size_t(r)*w+c1])*fc;
    double bot=double(data[size_t(r1)*w+c])*(1-fc)+double(data[size_t(r1)*w+c1])*fc;
    return float(top*(1-fr)+bot*fr);
}
__global__ void prepare(const float* line,uint32_t rw,uint32_t rh,const float* col,const float* row,
    const float* weight,float2* a,uint32_t w,uint32_t h,uint32_t n,uint32_t bits){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(n)*h)return;
    uint32_t x=uint32_t(i%n),y=uint32_t(i/n);float q=0;
    if(x<w){size_t p=size_t(y)*w+x;float v=interp(line,rw,rh,col[p],row[p]);q=float(double(v)*weight[p]);}
    a[size_t(y)*n+reverse(x,bits)]=make_float2(q,0);
}
__global__ void butterflies(float2* a,const float2* twiddle,uint32_t n,uint32_t h,uint32_t len,bool inverse){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(n/2)*h)return;
    uint32_t half=len/2,j=uint32_t(i%(n/2)),row=uint32_t(i/(n/2));
    uint32_t within=j%half,block=j/half;size_t p=size_t(row)*n+block*len+within;
    float2 w=twiddle[within*(n/len)];if(inverse)w.y=-w.y;
    float2 u=a[p],v=mul(a[p+half],w);a[p]=add(u,v);a[p+half]=sub(u,v);
}
__global__ void multiplyReverse(const float2* a,float2* b,const float2* kernel,uint32_t n,uint32_t h,uint32_t bits){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(n)*h)return;
    uint32_t x=uint32_t(i%n);b[(i/n)*n+reverse(x,bits)]=mul(a[i],kernel[x]);
}
__global__ void extract(const float2* b,float* filtered,uint32_t w,uint32_t h,uint32_t n){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(w)*h)return;
    filtered[i]=b[(i/w)*n+i%w].x/n;
}
struct Coeff {double q[12];};
__global__ void project(const float* filtered,double* accum,uint32_t w,uint32_t h,
    uint32_t nx,uint32_t ny,uint32_t depth,uint32_t z0,Coeff c,
    double distance,double axisDistance,double u0,double v0,double px,double py){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i>=size_t(nx)*ny*depth)return;
    uint32_t x=uint32_t(i%nx),y=uint32_t((i/nx)%ny),z=uint32_t(i/(size_t(nx)*ny))+z0;
    double l=c.q[0]+c.q[1]*x+c.q[2]*y+c.q[3]*z;
    if(!(l>1e-9))return;
    double u=c.q[4]+c.q[5]*x+c.q[6]*y+c.q[7]*z;
    double v=c.q[8]+c.q[9]*x+c.q[10]*y+c.q[11]*z;
    double col=(distance*u/l-u0)/px,row=(distance*v/l-v0)/py;
    double sample=interp(filtered,w,h,col,row),wt=axisDistance/l;
    accum[i]+=sample*wt*wt;
}
__global__ void finish(const double* accum,float* output,size_t n,double scale){
    size_t i=size_t(blockIdx.x)*blockDim.x+threadIdx.x;if(i<n)output[i]=float(accum[i]*scale);
}
unsigned grid(size_t n){return unsigned((n+255)/256);}
int fft(Session* s,float2* a,bool inverse,char* message,size_t cap){
    for(uint32_t len=2;;len*=2){
        butterflies<<<grid(size_t(s->n/2)*s->h),256,0,s->stream>>>(a,s->twiddle,s->n,s->h,len,inverse);
        CHECK(cudaGetLastError());if(len==s->n)break;
    }return 0;
}
int allocate(Session* s,const float* col,const float* row,const float* weight,const double* re,const double* im,
    const uint16_t* light,char* message,size_t cap){
    CHECK(cudaSetDevice(s->device));CHECK(cudaStreamCreateWithFlags(&s->stream,cudaStreamNonBlocking));
    size_t raw=size_t(s->rw)*s->rh,ideal=size_t(s->w)*s->h,fftCount=size_t(s->n)*s->h;
    CHECK(cudaMalloc((void**)&s->raw,raw*sizeof(uint16_t)));
    CHECK(cudaMalloc((void**)&s->line,raw*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->col,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->row,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->weight,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->filtered,ideal*sizeof(float)));
    CHECK(cudaMalloc((void**)&s->a,fftCount*sizeof(float2)));
    CHECK(cudaMalloc((void**)&s->b,fftCount*sizeof(float2)));
    CHECK(cudaMalloc((void**)&s->kernel,s->n*sizeof(float2)));
    CHECK(cudaMalloc((void**)&s->twiddle,(s->n/2)*sizeof(float2)));
    CHECK(cudaMemcpy(s->col,col,ideal*sizeof(float),cudaMemcpyHostToDevice));
    CHECK(cudaMemcpy(s->row,row,ideal*sizeof(float),cudaMemcpyHostToDevice));
    CHECK(cudaMemcpy(s->weight,weight,ideal*sizeof(float),cudaMemcpyHostToDevice));
    if(light){CHECK(cudaMalloc((void**)&s->light,raw*sizeof(uint16_t)));CHECK(cudaMemcpy(s->light,light,raw*sizeof(uint16_t),cudaMemcpyHostToDevice));}
    float2* temp=(float2*)malloc(s->n*sizeof(float2));
    if(!temp){snprintf(message,cap,"host FFT coefficient allocation failed");return 1;}
    for(uint32_t i=0;i<s->n;++i)temp[i]=make_float2(float(re[i]),float(im[i]));
    cudaError_t e=cudaMemcpy(s->kernel,temp,s->n*sizeof(float2),cudaMemcpyHostToDevice);
    if(e!=cudaSuccess){free(temp);return err(e,"kernel upload",message,cap);}
    for(uint32_t i=0;i<s->n/2;++i){double t=-6.2831853071795864769*i/s->n;temp[i]=make_float2(float(cos(t)),float(sin(t)));}
    e=cudaMemcpy(s->twiddle,temp,(s->n/2)*sizeof(float2),cudaMemcpyHostToDevice);free(temp);
    if(err(e,"twiddle upload",message,cap))return 1;
    size_t available=0,total=0;CHECK(cudaMemGetInfo(&available,&total));
    size_t plane=size_t(s->nx)*s->ny,perSlice=plane*(sizeof(double)+sizeof(float));
    size_t layers=size_t(double(available)*.75)/perSlice;
    s->slab=uint32_t(layers>s->nz?s->nz:layers);
    // Resource cap used by integration tests to exercise real Z slabs.
    // Separate statically linked CRTs keep separate getenv caches. Read the real
    // process environment so an application's _putenv_s reaches the embedded DLL.
#ifdef _WIN32
    char limitBuffer[32]={};
    DWORD limitSize=GetEnvironmentVariableA("SSSSS_RECON_CUDA_MAX_SLAB_DEPTH",limitBuffer,sizeof(limitBuffer));
    const char* limit=(limitSize>0&&limitSize<sizeof(limitBuffer))?limitBuffer:0;
#else
    const char* limit=getenv("SSSSS_RECON_CUDA_MAX_SLAB_DEPTH");
#endif
    if(limit){unsigned long n=strtoul(limit,0,10);if(n&&n<s->slab)s->slab=uint32_t(n);}
    if(!s->slab){snprintf(message,cap,"insufficient VRAM for one reconstruction Z layer");return 1;}
    CHECK(cudaMalloc((void**)&s->accum,plane*s->slab*sizeof(double)));
    CHECK(cudaMalloc((void**)&s->output,plane*s->slab*sizeof(float)));
    return 0;
}
}
extern "C" {
RC_EXPORT int RC_CALL RSCuda_Version(){return RC_ABI_VERSION;}
RC_EXPORT void RC_CALL RSCuda_Synchronize(void* session){
    Session* s=(Session*)session;if(s){cudaSetDevice(s->device);cudaStreamSynchronize(s->stream);}
}
RC_EXPORT void RC_CALL RSCuda_Destroy(void* session){
    Session* s=(Session*)session;if(!s)return;cudaSetDevice(s->device);
    if(s->stream)cudaStreamSynchronize(s->stream);
    cudaFree(s->raw);cudaFree(s->light);cudaFree(s->line);cudaFree(s->col);cudaFree(s->row);cudaFree(s->weight);
    cudaFree(s->filtered);cudaFree(s->a);cudaFree(s->b);cudaFree(s->kernel);cudaFree(s->twiddle);
    cudaFree(s->accum);cudaFree(s->output);if(s->stream)cudaStreamDestroy(s->stream);free(s);
}
RC_EXPORT int RC_CALL RSCuda_Create(int device,uint32_t rw,uint32_t rh,uint32_t w,uint32_t h,uint32_t n,
    uint32_t nx,uint32_t ny,uint32_t nz,const float* col,const float* row,const float* weight,
    const double* re,const double* im,double u0,double v0,double px,double py,double distance,double axisDistance,
    const uint16_t* light,void** out,char* message,size_t cap){
    *out=0;int count=0;CHECK(cudaGetDeviceCount(&count));
    if(device<0||device>=count){snprintf(message,cap,"invalid CUDA device index %d (devices=%d)",device,count);return 1;}
    Session* s=(Session*)calloc(1,sizeof(Session));if(!s){snprintf(message,cap,"session allocation failed");return 1;}
    s->device=device;s->rw=rw;s->rh=rh;s->w=w;s->h=h;s->n=n;s->nx=nx;s->ny=ny;s->nz=nz;
    s->u0=u0;s->v0=v0;s->px=px;s->py=py;s->distance=distance;s->axisDistance=axisDistance;
    while((1u<<s->bits)<n)++s->bits;
    if(allocate(s,col,row,weight,re,im,light,message,cap)){RSCuda_Destroy(s);return 1;}
    *out=s;return 0;
}
RC_EXPORT uint32_t RC_CALL RSCuda_SlabDepth(void* session){return ((Session*)session)->slab;}
RC_EXPORT int RC_CALL RSCuda_Begin(void* session,uint32_t z0,uint32_t depth,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!depth||depth>s->slab||z0>s->nz-depth){snprintf(message,cap,"invalid CUDA slab");return 1;}
    s->z0=z0;s->depth=depth;CHECK(cudaMemsetAsync(s->accum,0,size_t(s->nx)*s->ny*depth*sizeof(double),s->stream));return 0;
}
RC_EXPORT int RC_CALL RSCuda_Filter(void* session,const uint16_t* raw,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    size_t rawCount=size_t(s->rw)*s->rh,ideal=size_t(s->w)*s->h;
    CHECK(cudaMemcpyAsync(s->raw,raw,rawCount*sizeof(uint16_t),cudaMemcpyHostToDevice,s->stream));
    lineIntegral<<<grid(rawCount),256,0,s->stream>>>(s->raw,s->light,s->line,rawCount);
    prepare<<<grid(size_t(s->n)*s->h),256,0,s->stream>>>(s->line,s->rw,s->rh,s->col,s->row,s->weight,s->a,s->w,s->h,s->n,s->bits);
    CHECK(cudaGetLastError());if(fft(s,s->a,false,message,cap))return 1;
    multiplyReverse<<<grid(size_t(s->n)*s->h),256,0,s->stream>>>(s->a,s->b,s->kernel,s->n,s->h,s->bits);
    CHECK(cudaGetLastError());if(fft(s,s->b,true,message,cap))return 1;
    extract<<<grid(ideal),256,0,s->stream>>>(s->b,s->filtered,s->w,s->h,s->n);
    CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));return 0;
}
RC_EXPORT int RC_CALL RSCuda_Frame(void* session,const uint16_t* raw,const double* coefficients,char* message,size_t cap){
    Session* s=(Session*)session;
    if(RSCuda_Filter(session,raw,message,cap))return 1;
    Coeff c{};for(unsigned i=0;i<12;++i)c.q[i]=coefficients[i];
    project<<<grid(size_t(s->nx)*s->ny*s->depth),256,0,s->stream>>>(s->filtered,s->accum,s->w,s->h,
        s->nx,s->ny,s->depth,s->z0,c,s->distance,s->axisDistance,s->u0,s->v0,s->px,s->py);
    CHECK(cudaGetLastError());CHECK(cudaStreamSynchronize(s->stream));return 0;
}
RC_EXPORT int RC_CALL RSCuda_AccumulateHost(void* session,uint32_t z0,uint32_t depth,
    const double* coefficients,double* accum,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));
    if(!depth||depth>s->slab||z0>s->nz-depth){snprintf(message,cap,"invalid CUDA slab");return 1;}
    size_t count=size_t(s->nx)*s->ny*depth;
    CHECK(cudaMemcpyAsync(s->accum,accum,count*sizeof(double),cudaMemcpyHostToDevice,s->stream));
    Coeff c{};for(unsigned i=0;i<12;++i)c.q[i]=coefficients[i];
    project<<<grid(count),256,0,s->stream>>>(s->filtered,s->accum,s->w,s->h,
        s->nx,s->ny,depth,z0,c,s->distance,s->axisDistance,s->u0,s->v0,s->px,s->py);
    CHECK(cudaGetLastError());
    CHECK(cudaMemcpyAsync(accum,s->accum,count*sizeof(double),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));return 0;
}
RC_EXPORT int RC_CALL RSCuda_Read(void* session,float* output,double scale,char* message,size_t cap){
    Session* s=(Session*)session;CHECK(cudaSetDevice(s->device));size_t count=size_t(s->nx)*s->ny*s->depth;
    finish<<<grid(count),256,0,s->stream>>>(s->accum,s->output,count,scale);CHECK(cudaGetLastError());
    CHECK(cudaMemcpyAsync(output,s->output,count*sizeof(float),cudaMemcpyDeviceToHost,s->stream));
    CHECK(cudaStreamSynchronize(s->stream));return 0;
}
}
