#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <mutex>
#include <exception>
#include <stdexcept>
#include <thread>
#include <vector>

namespace recon {
constexpr double pi = 3.1415926535897932384626433832795;
struct V3 { double x, y, z; };
inline V3 operator+(V3 a,V3 b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
inline V3 operator-(V3 a,V3 b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
inline V3 operator*(V3 a,double s){return {a.x*s,a.y*s,a.z*s};}
inline double dot(V3 a,V3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
inline V3 cross(V3 a,V3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline double norm(V3 a){return std::sqrt(dot(a,a));}
inline V3 unit(V3 a){double n=norm(a);if(!(n>1e-12))throw std::invalid_argument("degenerate axis");return a*(1/n);}
inline V3 rotate(V3 v,V3 d,double angle){
    double c=std::cos(angle),s=std::sin(angle);
    return v*c+cross(d,v)*s+d*(dot(d,v)*(1-c));
}
inline V3 euler(V3 v,double x,double y,double z){
    v=rotate(v,{1,0,0},x);v=rotate(v,{0,1,0},y);return rotate(v,{0,0,1},z);
}
inline size_t checked(size_t a,size_t b){
    if(b && a>std::numeric_limits<size_t>::max()/b)throw std::invalid_argument("size overflow");
    return a*b;
}
inline uint32_t nextPow2(uint32_t n){
    if(n>0x80000000u)throw std::invalid_argument("FFT length overflow");
    uint32_t r=1;while(r<n)r*=2;return r;
}
template<class F> void parallel(uint32_t n,F fn){
    unsigned nt=std::min({std::max(1u,std::thread::hardware_concurrency()),n,16u});
    if(nt<=1 || n<8){fn(0,n);return;}
    std::vector<std::thread> ts;ts.reserve(nt-1);
    std::exception_ptr error;std::mutex lock;
    auto worker=[&](uint32_t lo,uint32_t hi){try{fn(lo,hi);}catch(...){std::lock_guard<std::mutex> g(lock);if(!error)error=std::current_exception();}};
    try {for(unsigned t=1;t<nt;++t)ts.emplace_back([&,t]{worker(uint32_t(uint64_t(n)*t/nt),uint32_t(uint64_t(n)*(t+1)/nt));});}
    catch(...){for(auto& t:ts)t.join();throw;}
    worker(0,n/nt);for(auto& t:ts)t.join();if(error)std::rethrow_exception(error);
}
class FFT {
    std::vector<uint32_t> rev;
    std::vector<std::complex<double>> tw;
public:
    uint32_t n;
    explicit FFT(uint32_t length):rev(length),tw(length/2),n(length){
        unsigned bits=0;while((1u<<bits)<n)++bits;
        for(uint32_t i=0;i<n;++i){uint32_t r=0;for(unsigned b=0;b<bits;++b)r=(r<<1)|((i>>b)&1);rev[i]=r;}
        for(uint32_t i=0;i<n/2;++i)tw[i]=std::polar(1.0,-2*pi*i/n);
    }
    void run(std::complex<double>* a,bool inverse)const{
        for(uint32_t i=0;i<n;++i)if(i<rev[i])std::swap(a[i],a[rev[i]]);
        for(uint32_t len=2;;len*=2){
            uint32_t half=len/2,step=n/len;
            for(uint32_t b=0;b<n;b+=len)for(uint32_t j=0;j<half;++j){
                auto w=inverse?std::conj(tw[j*step]):tw[j*step];
                auto u=a[b+j],v=a[b+j+half]*w;a[b+j]=u+v;a[b+j+half]=u-v;
            }
            if(len==n)break;
        }
        if(inverse)for(uint32_t i=0;i<n;++i)a[i]/=n;
    }
};
// RTK/Kak-Slaney discrete ramp, with quadrature spacing included.
// Independent implementation; no old-project filter table or scaling is used.
inline std::vector<std::complex<double>> ramp(const FFT& fft,double spacing){
    std::vector<std::complex<double>> h(fft.n);
    h[0]=1/(4*spacing);
    for(uint32_t k=1;k<fft.n/2;k+=2)h[k]=h[fft.n-k]=-1/(pi*pi*k*k*spacing);
    fft.run(h.data(),false);return h;
}
inline uint16_t toU16(double v,float lo,float hi){
    if(!std::isfinite(v))return 0;
    double span=double(hi)-lo,t=span>0?(v-lo)/span:0;
    if(!(t>0))t=0;if(t>1)t=1;return uint16_t(t*65535+0.5);
}
inline void autoWindowFromSamples(std::vector<float>& samples,float& lo,float& hi){
    lo=0;hi=1;
    size_t finiteCount=0;
    for(const float value:samples)
        if(std::isfinite(value))samples[finiteCount++]=value;
    samples.resize(finiteCount);
    if(samples.empty())return;
    float sampleMin=0.0f,sampleMax=0.0f;
    bool haveFinite=false;
    for(const float value:samples){
        if(!std::isfinite(value))continue;
        if(!haveFinite||value<sampleMin)sampleMin=value;
        if(!haveFinite||value>sampleMax)sampleMax=value;
        haveFinite=true;
    }
    if(!haveFinite)return;
    const size_t percentileIndex=size_t(0.999*double(samples.size()-1)+0.5);
    std::nth_element(samples.begin(),samples.begin()+percentileIndex,samples.end());
    float upper=std::min(samples[percentileIndex],sampleMax);
    if(!(upper>0.0f)){upper=sampleMax;lo=sampleMin;}
    hi=upper;
    if(!(hi>lo))hi=lo+1.0f;
}
inline void autoWindow(const float* src,size_t count,float scale,float& lo,float& hi){
    lo=0;hi=1;constexpr size_t cap=1u<<20;
    if(!count)return;
    size_t stride=1+(count-1)/cap;
    std::vector<float> samples;samples.reserve(std::min(count,cap));
    for(size_t i=0;i<count;i+=stride){
        const float value=src[i]*scale;
        if(std::isfinite(value))samples.push_back(value);
    }
    if(samples.empty())return;
    autoWindowFromSamples(samples,lo,hi);
}
}
