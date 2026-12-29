#include "ReconApi.h"
#include "ReconGeometry.h"
#include "filter/Filter.h"
#include "../cuda/ReconCudaBatch.h"
#ifdef FDKRECON_HAS_VULKAN
#include "../vulkan/ReconVulkanBackprojector.h"
#endif
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cstdint>
#ifdef _WIN32
#include <windows.h>
#include <setupapi.h>
#if defined(_MSC_VER)
#pragma comment(lib, "setupapi.lib")
#endif
#endif

#if defined(FDKRECON_EXPORTS) && defined(_MSC_VER) && defined(_M_X64)
// Keep the published ordinals 1–15 as well as the exported names intact.
// Assign all entries explicitly; MSVC otherwise starts implicit ordinals at
// the smallest explicit ordinal, not at 1.
#pragma comment(linker, "/EXPORT:Recon_Cancel,@1")
#pragma comment(linker, "/EXPORT:Recon_CopyOutput,@2")
#pragma comment(linker, "/EXPORT:Recon_Create,@3")
#pragma comment(linker, "/EXPORT:Recon_CreateWithBackend,@4")
#pragma comment(linker, "/EXPORT:Recon_Destroy,@5")
#pragma comment(linker, "/EXPORT:Recon_GetBackendFallbackReason,@6")
#pragma comment(linker, "/EXPORT:Recon_GetDeviceOutput,@7")
#pragma comment(linker, "/EXPORT:Recon_GetLastError,@8")
#pragma comment(linker, "/EXPORT:Recon_GetOutput,@9")
#pragma comment(linker, "/EXPORT:Recon_GetProgress,@10")
#pragma comment(linker, "/EXPORT:Recon_GetRequestedBackend,@11")
#pragma comment(linker, "/EXPORT:Recon_GetSelectedBackend,@12")
#pragma comment(linker, "/EXPORT:Recon_PushProjections,@13")
#pragma comment(linker, "/EXPORT:Recon_Reset,@14")
#pragma comment(linker, "/EXPORT:Recon_Run,@15")
#pragma comment(linker, "/EXPORT:Recon_RequireDeviceOutput,@16")
#pragma comment(linker, "/EXPORT:Recon_RequireSharedDeviceOutput,@20")
#pragma comment(linker, "/EXPORT:Recon_ProbeBackend,@17")
#pragma comment(linker, "/EXPORT:Recon_GetDeviceOutputInfo,@18")
#pragma comment(linker, "/EXPORT:Recon_ConvertDeviceOutputToUInt16,@19")
#pragma comment(linker, "/EXPORT:Recon_CreateWithOptions,@21")
#pragma comment(linker, "/EXPORT:Recon_RequireSharedHostOutput,@22")
#pragma comment(linker, "/EXPORT:Recon_CreateSharedWithOptions,@23")
#endif

namespace {
thread_local std::string createError;
struct BackendUnavailable : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct CudaBackendFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

#ifndef FDKRECON_HAS_VULKAN
constexpr const char* kVulkanUnavailable =
    "Vulkan Compute backend unavailable: no executable Vulkan compute implementation is enabled in this DLL; "
    "build with ReconEnableVulkan=true";
#endif

struct CudaFunctions {
    using Create = decltype(&RSCuda_Create);
    Create create=nullptr;
    decltype(&RSCuda_Destroy) destroy=nullptr;
    decltype(&RSCuda_SlabDepth) slabDepth=nullptr;
    decltype(&RSCuda_Begin) begin=nullptr;
    decltype(&RSCuda_Frame) frame=nullptr;
    decltype(&RSCuda_BatchCapacity) batchCapacity=nullptr;
    decltype(&RSCuda_EnqueueFrame) enqueueFrame=nullptr;
    decltype(&RSCuda_Flush) flush=nullptr;
    decltype(&RSCuda_Filter) filter=nullptr;
    decltype(&RSCuda_AccumulateHost) accumulateHost=nullptr;
    decltype(&RSCuda_Synchronize) synchronize=nullptr;
    decltype(&RSCuda_Read) read=nullptr;
    decltype(&RSCuda_GetOutputPointer) getOutputPointer=nullptr;
    decltype(&RSCuda_BindOutput) bindOutput=nullptr;
    decltype(&RSCuda_BindHostOutput) bindHostOutput=nullptr;
    decltype(&RSCuda_StoreFloat32Slab) storeFloat32Slab=nullptr;
    decltype(&RSCuda_EnableUInt16Output) enableUInt16Output=nullptr;
    decltype(&RSCuda_BeginUInt16WindowPass) beginUInt16WindowPass=nullptr;
    decltype(&RSCuda_BeginUInt16StorePass) beginUInt16StorePass=nullptr;
    decltype(&RSCuda_ReadUInt16WindowSamples) readUInt16WindowSamples=nullptr;
    decltype(&RSCuda_EndUInt16WindowSlab) endUInt16WindowSlab=nullptr;
    decltype(&RSCuda_EndUInt16WindowPass) endUInt16WindowPass=nullptr;
    decltype(&RSCuda_StoreUInt16Slab) storeUInt16Slab=nullptr;
    decltype(&RSCuda_GetUInt16OutputPointer) getUInt16OutputPointer=nullptr;
    decltype(&RSCuda_ReadFloat32WindowSamples) readFloat32WindowSamples=nullptr;
    decltype(&RSCuda_ConvertFloat32ToUInt16) convertFloat32ToUInt16=nullptr;
    decltype(&RSCuda_GetConvertedUInt16OutputPointer) getConvertedUInt16OutputPointer=nullptr;
    decltype(&RSCuda_Reinitialize) reinitialize=nullptr;
    void load(){
#if defined(FDKRECON_HAS_CUDA)
        create=&RSCuda_Create;destroy=&RSCuda_Destroy;slabDepth=&RSCuda_SlabDepth;
        begin=&RSCuda_Begin;frame=&RSCuda_Frame;read=&RSCuda_Read;
        batchCapacity=&RSCuda_BatchCapacity;enqueueFrame=&RSCuda_EnqueueFrame;flush=&RSCuda_Flush;
        filter=&RSCuda_Filter;accumulateHost=&RSCuda_AccumulateHost;
        getOutputPointer=&RSCuda_GetOutputPointer;
        bindOutput=&RSCuda_BindOutput;
        bindHostOutput=&RSCuda_BindHostOutput;
        storeFloat32Slab=&RSCuda_StoreFloat32Slab;
        enableUInt16Output=&RSCuda_EnableUInt16Output;
        beginUInt16WindowPass=&RSCuda_BeginUInt16WindowPass;
        beginUInt16StorePass=&RSCuda_BeginUInt16StorePass;
        readUInt16WindowSamples=&RSCuda_ReadUInt16WindowSamples;
        endUInt16WindowSlab=&RSCuda_EndUInt16WindowSlab;
        endUInt16WindowPass=&RSCuda_EndUInt16WindowPass;
        storeUInt16Slab=&RSCuda_StoreUInt16Slab;
        getUInt16OutputPointer=&RSCuda_GetUInt16OutputPointer;
        readFloat32WindowSamples=&RSCuda_ReadFloat32WindowSamples;
        convertFloat32ToUInt16=&RSCuda_ConvertFloat32ToUInt16;
        getConvertedUInt16OutputPointer=&RSCuda_GetConvertedUInt16OutputPointer;
        reinitialize=&RSCuda_Reinitialize;
        synchronize=&RSCuda_Synchronize;
#else
        throw BackendUnavailable("CUDA support is not included in this build");
#endif
    }
};

bool isValidBackend(ReconBackend backend) {
    return backend == RECON_BACKEND_AUTOMATIC ||
           backend == RECON_BACKEND_CUDA ||
           backend == RECON_BACKEND_VULKAN_COMPUTE ||
           backend == RECON_BACKEND_CPU;
}

bool isValidFilterType(int filterType) {
    return filterType == RECON_FILTER_RAMP ||
           filterType == RECON_FILTER_HANN_RAM_LAK ||
           filterType == RECON_FILTER_HANN_RAM_LAK_SSSSS_SCALE ||
           filterType == RECON_FILTER_HANN_RAM_LAK_SSSSS_PHASE ||
           filterType == RECON_FILTER_COSINE_SSSSS_SCALE ||
           filterType == RECON_FILTER_HAMMING_SSSSS_SCALE;
}

bool usesSssssFilterScale(ReconFilterType filterType) {
    return filterType == RECON_FILTER_HANN_RAM_LAK_SSSSS_SCALE ||
           filterType == RECON_FILTER_HANN_RAM_LAK_SSSSS_PHASE ||
           filterType == RECON_FILTER_COSINE_SSSSS_SCALE ||
           filterType == RECON_FILTER_HAMMING_SSSSS_SCALE;
}

double resolveFilterCutoff(const ReconOptions* options) {
    if (!options || options->filterCutoff == 0.0f) return 1.0;
    return static_cast<double>(options->filterCutoff);
}

float resolveVerticalSmoothing(const ReconOptions* options) {
    return options ? options->verticalSmoothing : 0.0f;
}

// Options arrive through the C ABI and are shared by both creation entry
// points. Keep this validation in one place so the two wrappers cannot drift.
void validateOptions(const ReconOptions* options) {
    if (options && (options->enableParkerWeighting < 0 || options->enableParkerWeighting > 1))
        throw std::invalid_argument("Parker weighting must be 0 or 1");
    const int filterType = options ? options->filterType : RECON_FILTER_RAMP;
    if (!isValidFilterType(filterType))
        throw std::invalid_argument("invalid FDK filter type");
    if (options) {
        if (!std::isfinite(options->filterCutoff) ||
            (options->filterCutoff != 0.0f && !(options->filterCutoff > 0.0f && options->filterCutoff <= 1.0f)))
            throw std::invalid_argument("FDK filter cutoff must be 0 (default 1.0) or in (0, 1]");
        if (!std::isfinite(options->verticalSmoothing) ||
            options->verticalSmoothing < 0.0f || options->verticalSmoothing > 0.25f)
            throw std::invalid_argument("FDK vertical smoothing weight must be in [0, 0.25]");
    }
}

struct NvidiaInventory {
    bool foundCandidate=false;
    bool complete=false;
    bool addressesComplete=true;
    std::vector<std::pair<int,int>> addresses; // PCI bus, device (Windows property omits segment).
};
#ifdef _WIN32
bool pciIds(HDEVINFO devices, SP_DEVINFO_DATA& device, DWORD property, std::vector<wchar_t>& ids){
    DWORD size=0,type=0;
    if(SetupDiGetDeviceRegistryPropertyW(devices,&device,property,&type,nullptr,0,&size)||
       GetLastError()!=ERROR_INSUFFICIENT_BUFFER||size%sizeof(wchar_t)||!size)return false;
    ids.resize(size/sizeof(wchar_t));
    if(!SetupDiGetDeviceRegistryPropertyW(devices,&device,property,&type,reinterpret_cast<PBYTE>(ids.data()),size,nullptr)||
       type!=REG_MULTI_SZ||ids.size()<2||ids.back()!=L'\0'||ids[ids.size()-2]!=L'\0')return false;
    for(auto& ch:ids)ch=static_cast<wchar_t>(std::towupper(ch));
    return true;
}

bool pciDword(HDEVINFO devices,SP_DEVINFO_DATA& device,DWORD property,DWORD& value){
    DWORD size=0,type=0;
    return SetupDiGetDeviceRegistryPropertyW(devices,&device,property,&type,
        reinterpret_cast<PBYTE>(&value),sizeof(value),&size)&&type==REG_DWORD&&size==sizeof(value);
}

NvidiaInventory nvidiaInventory(){
    NvidiaInventory result;
    // PnP PCI IDs exist even when the adapter is disabled or its vendor driver is missing.
    // Do not use display adapter enumeration, which misses disabled/headless accelerators.
    const auto devices=SetupDiGetClassDevsW(nullptr,L"PCI",nullptr,DIGCF_PRESENT|DIGCF_ALLCLASSES);
    if(devices==INVALID_HANDLE_VALUE)return result;
    const auto release=[](void* handle){SetupDiDestroyDeviceInfoList(handle);};
    const std::unique_ptr<void,decltype(release)> owner(devices,release);
    bool incomplete=false,sawPci=false;
    std::vector<wchar_t> ids;
    for(DWORD index=0;;++index){
        SP_DEVINFO_DATA device{};device.cbSize=sizeof(device);
        if(!SetupDiEnumDeviceInfo(devices,index,&device)){
            result.complete=GetLastError()==ERROR_NO_MORE_ITEMS&&sawPci&&!incomplete;
            return result;
        }
        sawPci=true;
        if(!pciIds(devices,device,SPDRP_HARDWAREID,ids)){incomplete=true;continue;}
        bool nvidia=false;
        for(auto* id=ids.data();*id;){
            const std::wstring_view text(id);
            if(text.starts_with(L"PCI\\VEN_10DE&"))nvidia=true;
            id+=text.size()+1;
        }
        if(!nvidia)continue;
        // Display (03), processing accelerator (12), or an unclassified NVIDIA
        // function can be a CUDA candidate. Ignore classified audio/USB etc.
        bool classified=false,candidate=false;
        if(pciIds(devices,device,SPDRP_COMPATIBLEIDS,ids)){
            for(auto* id=ids.data();*id;){
                const std::wstring_view text(id);
                if(text.starts_with(L"PCI\\CC_")&&text.size()>=9){
                    classified=true;
                    if(text.substr(7,2)==L"03"||text.substr(7,2)==L"12")candidate=true;
                }
                id+=text.size()+1;
            }
        }
        if(classified&&!candidate)continue;
        result.foundCandidate=true;
        DWORD bus=0,address=0;
        if(!classified||!pciDword(devices,device,SPDRP_BUSNUMBER,bus)||
           !pciDword(devices,device,SPDRP_ADDRESS,address)||bus>255||(address>>16)>31){
            result.addressesComplete=false;
            continue;
        }
        const auto key=std::pair{static_cast<int>(bus),static_cast<int>(address>>16)};
        if(std::find(result.addresses.begin(),result.addresses.end(),key)!=result.addresses.end())
            result.addressesComplete=false; // Ambiguous slot/segment; never infer a complete match.
        result.addresses.push_back(key);
    }
}
#else
NvidiaInventory nvidiaInventory(){return {};}
#endif

bool cudaVisibilityOverride(){
#ifdef _WIN32
    SetLastError(ERROR_SUCCESS);
    return GetEnvironmentVariableW(L"CUDA_VISIBLE_DEVICES",nullptr,0)!=0||GetLastError()!=ERROR_ENVVAR_NOT_FOUND;
#else
    return std::getenv("CUDA_VISIBLE_DEVICES")!=nullptr;
#endif
}

struct BackendChoice {
    ReconBackend selected=RECON_BACKEND_NONE;
    std::string name,reason;
};

#if defined(FDKRECON_HAS_CUDA)
bool allPhysicalCandidatesBelowFloor(NvidiaInventory inventory,int visibleCount){
    if(!inventory.complete||!inventory.foundCandidate||!inventory.addressesComplete||
       visibleCount<=0||inventory.addresses.size()!=static_cast<size_t>(visibleCount))return false;
    // Require a one-to-one match. A hidden, unqueryable or above-floor device
    // makes the conclusion unsafe; matching counts alone is not enough.
    for(int index=0;index<visibleCount;++index){
        RSCudaPciAddress address{};
        if(!RSCuda_GetBelowFloorPciAddress(index,&address)||address.domain!=0)return false;
        const auto it=std::find(inventory.addresses.begin(),inventory.addresses.end(),std::pair{address.bus,address.device});
        if(it==inventory.addresses.end())return false;
        inventory.addresses.erase(it);
    }
    return true;
}
#endif

std::string boundedUtf8(std::string_view text,size_t limit){
    // CUDA device names usually use ASCII. Preserve valid UTF-8 without
    // assuming an ACP for undocumented encodings; replace malformed bytes.
    std::string result;
    for(size_t i=0;i<text.size()&&result.size()<limit;){
        const auto byte=[&](size_t index){return static_cast<unsigned char>(text[index]);};
        const unsigned lead=byte(i);
        size_t n=lead<0x80?1:lead>=0xc2&&lead<=0xdf?2:lead>=0xe0&&lead<=0xef?3:lead>=0xf0&&lead<=0xf4?4:0;
        bool valid=n!=0&&n<=text.size()-i;
        for(size_t j=1;valid&&j<n;++j)valid=(byte(i+j)&0xc0)==0x80;
        if(valid&&n>2){
            const auto second=byte(i+1);
            valid=!(lead==0xe0&&second<0xa0)&&!(lead==0xed&&second>=0xa0)&&
                  !(lead==0xf0&&second<0x90)&&!(lead==0xf4&&second>=0x90);
        }
        if(!valid){result+='?';++i;continue;}
        if(n>limit-result.size())break;
        result.append(text.substr(i,n));i+=n;
    }
    return result;
}

BackendChoice chooseBackend(ReconBackend requested,int device){
    if(!isValidBackend(requested))throw std::invalid_argument("invalid reconstruction backend");
    if(requested==RECON_BACKEND_CPU)return {RECON_BACKEND_CPU,"CPU",{}};
    if(requested==RECON_BACKEND_VULKAN_COMPUTE){
#ifdef FDKRECON_HAS_VULKAN
        const recon::VulkanBackprojector probe(device);
        return {RECON_BACKEND_VULKAN_COMPUTE,boundedUtf8(probe.deviceName(),255),{}};
#else
        throw BackendUnavailable(kVulkanUnavailable);
#endif
    }
    if(device<0)throw std::invalid_argument("negative CUDA device index");

#ifdef FDKRECON_HAS_CUDA
    char name[256]={},message[512]={};
    int visibleCount=0;
    const auto probe=RSCuda_Probe(device,&visibleCount,name,sizeof(name),message,sizeof(message));
    if(probe==RC_PROBE_READY)return {RECON_BACKEND_CUDA,boundedUtf8(name,sizeof(name)-1),{}};
    if(probe==RC_PROBE_BAD_DEVICE)throw std::invalid_argument(message);
    if(probe==RC_PROBE_ERROR)throw CudaBackendFailure(message);
    const auto problem=boundedUtf8(message,sizeof(message)-1);
#else
    const std::string problem="CUDA support is not included in this build";
#endif
    if(requested==RECON_BACKEND_CUDA)throw BackendUnavailable(problem);
    if(cudaVisibilityOverride())throw BackendUnavailable(problem+"; CUDA_VISIBLE_DEVICES is set; CPU fallback is disabled");
    auto inventory=nvidiaInventory();
#ifdef FDKRECON_HAS_CUDA
    if(probe==RC_PROBE_BELOW_FLOOR){
        if(allPhysicalCandidatesBelowFloor(std::move(inventory),visibleCount))
            return {RECON_BACKEND_CPU,"CPU",problem+"; every physical NVIDIA candidate is verified below the build minimum; selected CPU"};
        throw BackendUnavailable(problem+"; not every physical CUDA candidate is verified below the build minimum; CPU fallback is disabled");
    }
#endif
    if(inventory.complete&&!inventory.foundCandidate){
        if(device!=0)throw std::invalid_argument("nondefault CUDA device index but no CUDA hardware is present");
        return {RECON_BACKEND_CPU,"CPU","No NVIDIA GPU or compute accelerator is present in the Windows PCI inventory; selected CPU"};
    }
    if(inventory.foundCandidate)
        throw BackendUnavailable(problem+"; NVIDIA GPU/accelerator hardware is present; CPU fallback is disabled");
    throw BackendUnavailable(problem+"; physical CUDA hardware absence could not be established; CPU fallback is disabled");
}
}

struct ReconContext {
    ReconParam param;
    recon::Geometry geom;
    recon::FFT fft;
    std::vector<std::complex<double>> kernel;
    std::vector<double> cudaKernelReal,cudaKernelImag;
    ReconBackend requestedBackend;
    ReconBackend selectedBackend = RECON_BACKEND_NONE;
    std::string backendFallbackReason;
    CudaFunctions cuda;
    void* session=nullptr;
#ifdef FDKRECON_HAS_VULKAN
    std::unique_ptr<recon::VulkanBackprojector> vulkan;
    std::string vulkanHostWindow;
#endif
    std::mutex runMutex;
    // Handle-lifetime state protected by runMutex; reset() does not clear it.
    bool deviceOutputRequired=false,executionStarted=false;
    bool sharedDeviceOutput=false;
    bool sharedHostOutput=false;
    void* sharedOutput=nullptr;
    bool uint16OutputComplete=false;
    bool convertedDeviceUInt16=false;
    bool deviceOutputNeedsReinitialize=false;
    float uint16WindowLow=0.0f,uint16WindowHigh=1.0f;
    std::atomic<bool> cancelled{false};
    std::atomic<unsigned int> progressPercent{0};
    unsigned int pushed=0;
    bool initialized=false,invalid=false,hostAccumScaled=false;
    std::vector<float> accum,line,filtered,filteredScratch,completedCuda;
    float verticalSmoothing=0.0f;
    std::vector<float> hostOutputFloat;
    std::vector<uint16_t> hostOutputU16;
    std::string error;
    explicit ReconContext(const ReconParam& p,ReconBackend backend,const ReconOptions* options,
        void* sharedOutputBuffer=nullptr,void* hostAddress=nullptr,size_t sharedBytes=0,bool hostMapped=false):
        param(p),geom(p,options&&options->enableParkerWeighting==1),fft(geom.fftLength),
        kernel(recon::buildFilter(fft,p.PxSize,static_cast<ReconFilterType>(options?options->filterType:RECON_FILTER_RAMP),resolveFilterCutoff(options))),
        requestedBackend(backend),verticalSmoothing(resolveVerticalSmoothing(options)) {
        // Both public creation wrappers validate the backend before entering
        // this constructor. Keep the invariant visible in debug builds while
        // leaving the C ABI checks as the sole release boundary.
        assert(isValidBackend(backend));
        if (options && usesSssssFilterScale(options->filterType)) {
            // With no axis tilt, this reduces to SDD / sqrt(SOD^2 - AxisOffsetH^2).
            const double gain = double(geom.idealDistance) / double(geom.axisDistance);
            for (auto& coefficient : kernel) coefficient *= gain;
        }
        if (backend == RECON_BACKEND_CPU) {
            if(sharedOutputBuffer)
                throw BackendUnavailable("shared reconstruction output requires CUDA");
            selectedBackend = RECON_BACKEND_CPU;
            return;
        }
        if (backend == RECON_BACKEND_VULKAN_COMPUTE) {
            if(sharedOutputBuffer)
                throw BackendUnavailable("shared reconstruction output requires CUDA");
#ifdef FDKRECON_HAS_VULKAN
            vulkan = std::make_unique<recon::VulkanBackprojector>(p.deviceId);
            vulkan->configure(p, geom);
            selectedBackend = RECON_BACKEND_VULKAN_COMPUTE;
            return;
#else
            throw BackendUnavailable(kVulkanUnavailable);
#endif
        }
        if (p.deviceId < 0) throw std::invalid_argument("negative CUDA device index");
        if (backend == RECON_BACKEND_AUTOMATIC) {
            auto choice=chooseBackend(backend,p.deviceId);
            backendFallbackReason=std::move(choice.reason);
            if(choice.selected==RECON_BACKEND_CPU){
                if(sharedOutputBuffer)
                    throw BackendUnavailable("shared reconstruction output requires CUDA");
                selectedBackend=choice.selected;return;
            }
        }
        initializeCuda(sharedOutputBuffer,hostAddress,sharedBytes,hostMapped);
        if(sharedOutputBuffer){
            this->sharedDeviceOutput=true;
            this->sharedHostOutput=hostMapped;
            this->sharedOutput=sharedOutputBuffer;
            this->deviceOutputRequired=true;
        }
        selectedBackend = RECON_BACKEND_CUDA;
    }
    ~ReconContext(){if(session)cuda.destroy(session);}

private:
    void initializeCuda(void* sharedOutputBuffer,void* hostAddress,size_t sharedBytes,bool hostMapped) {
        cuda.load();
        cudaKernelReal.resize(fft.n);cudaKernelImag.resize(fft.n);
        for(uint32_t i=0;i<fft.n;++i){cudaKernelReal[i]=kernel[i].real();cudaKernelImag[i]=kernel[i].imag();}
        char message[512]={};
        const int result=cuda.create(param.deviceId,param.ImageWidth,param.ImageHeight,geom.width,geom.height,fft.n,
            param.Rxn,param.Ryn,param.Rzn,param.ImageQuantity,geom.lutCol.data(),geom.lutRow.data(),geom.weight.data(),
            geom.parkerEnabled?geom.parkerWeights.data():nullptr,cudaKernelReal.data(),cudaKernelImag.data(),
            geom.u0,geom.v0,geom.px,geom.py,geom.idealDistance,geom.axisDistance,verticalSmoothing,param.lightImage,
            sharedOutputBuffer,hostAddress,sharedBytes,param.DataType,hostMapped?1:0,
            &session,message,sizeof(message));
        if(result!=0) {
            if (session) { cuda.destroy(session); session = nullptr; }
            throw CudaBackendFailure(message[0] ? message : "CUDA session initialization failed");
        }
    }
};

namespace {
template<class T> T interpolateStrict(const float* image,uint32_t w,uint32_t h,T col,T row){
    // Keep the physical remap and filtered-image sampling contracts explicit.
    // Both reference stages accept the closed detector rectangle and return zero
    // outside it. Do not turn a roundoff tolerance into an extra edge sample.
    const double maxCol=static_cast<double>(w-1),maxRow=static_cast<double>(h-1);
    if(!(col>=T{0}&&row>=T{0}&&double(col)<=maxCol&&double(row)<=maxRow))return T{0};
    const uint32_t c=std::min(static_cast<uint32_t>(col),w-1),r=std::min(static_cast<uint32_t>(row),h-1);
    const uint32_t c1=std::min(c+1,w-1),r1=std::min(r+1,h-1);
    const T fc=c<c1?col-static_cast<T>(c):T{0},fr=r<r1?row-static_cast<T>(r):T{0};
    const T top=image[size_t(r)*w+c]*(T{1}-fc)+image[size_t(r)*w+c1]*fc;
    const T bot=image[size_t(r1)*w+c]*(T{1}-fc)+image[size_t(r1)*w+c1]*fc;
    return top*(T{1}-fr)+bot*fr;
}
template<class T> T samplePhysicalProjection(const float* image,uint32_t w,uint32_t h,T col,T row){
    return interpolateStrict(image,w,h,col,row);
}
template<class T> T sampleFilteredProjection(const float* image,uint32_t w,uint32_t h,T col,T row){
    return interpolateStrict(image,w,h,col,row);
}
void filterFrame(ReconContext& c,const uint16_t* raw,uint32_t frameIndex,std::vector<float>& line,std::vector<float>& filtered){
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
                // The filter remap retains its original precision/rounding.
                const float sample=static_cast<float>(samplePhysicalProjection<double>(line.data(),p.ImageWidth,p.ImageHeight,g.lutCol[i],g.lutRow[i]));
                float weighted=float(double(sample)*g.weight[i]);
                if(g.parkerEnabled)weighted=float(double(weighted)*g.parkerWeights[size_t(frameIndex)*g.width+col]);
                row[col]=weighted;
            }
            c.fft.run(row.data(),false);for(uint32_t i=0;i<c.fft.n;++i)row[i]*=c.kernel[i];
            c.fft.run(row.data(),true);
            for(uint32_t col=0;col<g.width;++col)filtered[size_t(r)*g.width+col]=float(row[col].real());
        }
    });
    if(c.verticalSmoothing>0.0f){
        const float w=c.verticalSmoothing;
        const float center=1.0f-2.0f*w;
        c.filteredScratch.swap(filtered);
        filtered.resize(c.filteredScratch.size());
        recon::parallel(g.height,[&](uint32_t lo,uint32_t hi){
            for(uint32_t r=lo;r<hi;++r){
                const uint32_t rPrev=r>0?r-1:0;
                const uint32_t rNext=r+1<g.height?r+1:g.height-1;
                const float* prev=c.filteredScratch.data()+size_t(rPrev)*g.width;
                const float* curr=c.filteredScratch.data()+size_t(r)*g.width;
                const float* next=c.filteredScratch.data()+size_t(rNext)*g.width;
                float* dst=filtered.data()+size_t(r)*g.width;
                for(uint32_t col=0;col<g.width;++col)
                    dst[col]=w*prev[col]+center*curr[col]+w*next[col];
            }
        });
    }
}
void backproject(ReconContext& c,const float* filtered,const float* b,float* accum){
    auto& p=c.param;auto& g=c.geom;
    recon::parallel(p.Rzn,[&](uint32_t lo,uint32_t hi){for(uint32_t z=lo;z<hi;++z)for(uint32_t y=0;y<p.Ryn;++y){
        const float vz=static_cast<float>(z),vy=static_cast<float>(y);
        const size_t base=(size_t(z)*p.Ryn+y)*p.Rxn;
        for(uint32_t x=0;x<p.Rxn;++x){
            const float vx=static_cast<float>(x);
            const float l=b[0]+b[1]*vx+b[2]*vy+b[3]*vz;
            if(!(l>1e-9f))continue;
            const float nu=b[4]+b[5]*vx+b[6]*vy+b[7]*vz,nv=b[8]+b[9]*vx+b[10]*vy+b[11]*vz;
            const float col=(g.idealDistance*nu/l-g.u0)/g.px,row=(g.idealDistance*nv/l-g.v0)/g.py;
            const float sample=sampleFilteredProjection<float>(filtered,g.width,g.height,col,row),w=g.axisDistance/l;
            accum[base+x]+=sample*w*w;
        }
    }});
}
ReconResult fail(ReconContext& c,ReconResult code,const std::string& message,bool invalidate=false){
    c.error=message;if(invalidate)c.invalid=true;return code;
}
void releaseHostOutput(ReconContext& c){
    std::vector<float>().swap(c.hostOutputFloat);
    std::vector<uint16_t>().swap(c.hostOutputU16);
#ifdef FDKRECON_HAS_VULKAN
    c.vulkanHostWindow.clear();
#endif
}
void reset(ReconContext& c,bool clearCancellation=true){
#ifdef FDKRECON_HAS_VULKAN
    if(c.vulkan)c.vulkan->reset();
#endif
    c.pushed=0;c.initialized=false;c.invalid=false;c.hostAccumScaled=false;
    c.uint16OutputComplete=false;
    c.convertedDeviceUInt16=false;
    if(clearCancellation)c.cancelled=false;
    c.progressPercent=0;
    c.accum.clear();c.line.clear();c.filtered.clear();c.filteredScratch.clear();c.completedCuda.clear();
    releaseHostOutput(c);c.error.clear();
}
ReconResult checkState(ReconContext& c){
    if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset before pushing again",true);
    if(c.invalid)return fail(c,RECON_INVALID_ARGUMENT,"reconstruction state is invalid; call Recon_Reset");
    return RECON_SUCCESS;
}
uint32_t plannedSlabDepth(const ReconContext& c){
    return c.selectedBackend == RECON_BACKEND_CUDA
        ? (c.session ? c.cuda.slabDepth(c.session) : 0) : c.param.Rzn;
}
ReconResult checkDeviceOutputPlan(ReconContext& c,uint32_t slab){
    if(!c.deviceOutputRequired)return RECON_SUCCESS;
    if(c.selectedBackend != RECON_BACKEND_CUDA || !c.session)
        return fail(c,RECON_BACKEND_UNAVAILABLE,"device-only output requires a CUDA session; host fallback is disabled");
    if(c.param.DataType == RECON_DATA_FLOAT32 && slab<c.param.Rzn && !c.sharedDeviceOutput)
        return fail(c,RECON_BACKEND_UNAVAILABLE,"device-only output requires the full volume to fit in CUDA memory; host slab assembly is disabled");
    if(c.param.DataType != RECON_DATA_FLOAT32 && c.param.DataType != RECON_DATA_UINT16)
        return fail(c,RECON_INVALID_ARGUMENT,"unsupported device output type");
    if(c.param.DataType == RECON_DATA_UINT16){
        char message[512]={};
        if(c.cuda.enableUInt16Output(c.session,message,sizeof(message)))
            return fail(c,RECON_CUDA_ERROR,message);
    }
    return RECON_SUCCESS;
}
// 调用者持有 runMutex；执行失败会使本轮状态失效，非法输入不改变已接收的帧数。
ReconResult push(ReconContext& c,const uint16_t* input,unsigned int count){
    auto& p=c.param;auto& g=c.geom;
    if(!input||!count||count>p.ImageQuantity-c.pushed)
        return fail(c,RECON_INVALID_ARGUMENT,"null projections, zero count or count exceeds remaining frames");
    const uint32_t slab=plannedSlabDepth(c);
    auto state=checkDeviceOutputPlan(c,slab);if(state!=RECON_SUCCESS)return state;
    state=checkState(c);if(state!=RECON_SUCCESS)return state;
    releaseHostOutput(c);
    char message[512]={};
    if(!c.initialized){
        if(c.deviceOutputRequired&&c.param.DataType==RECON_DATA_UINT16){
            return fail(c,RECON_BACKEND_UNAVAILABLE,"UInt16 resident output requires Recon_Run so the global automatic window can be estimated");
        }
#ifdef FDKRECON_HAS_VULKAN
        if(c.vulkan){
            c.vulkan->begin();
        }else
#endif
        if(c.selectedBackend == RECON_BACKEND_CUDA && slab>=p.Rzn){
            if(c.cuda.begin(c.session,0,p.Rzn,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
        }else{
            // Choosing incremental slabs after a previous offline run must
            // not keep that run's full host output allocation as well.
            std::vector<float>().swap(c.completedCuda);
            c.accum.assign(g.voxels,0);
        }
        if(c.selectedBackend != RECON_BACKEND_CUDA){c.line.resize(g.rawPixels);c.filtered.resize(size_t(g.width)*g.height);}
        c.initialized=true;
    }
    for(unsigned int i=0;i<count;++i){
        if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
        const uint16_t* raw=input+size_t(i)*g.rawPixels;
        const auto& coefficients=g.coefficients[c.pushed];
        if(c.selectedBackend != RECON_BACKEND_CUDA){
            filterFrame(c,raw,c.pushed,c.line,c.filtered);
#ifdef FDKRECON_HAS_VULKAN
            if(c.vulkan){
                if(!c.vulkan->accumulate(c.filtered,coefficients,c.cancelled))return checkState(c);
            }else
#endif
            backproject(c,c.filtered.data(),coefficients.data(),c.accum.data());
        }else if(c.accum.empty()){
            if(c.cuda.frame(c.session,raw,coefficients.data(),c.pushed,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
        }else{
            // 单帧只滤波一次；逐块更新主机 Float32 累加器，不缓存或回放投影。
            if(c.cuda.filter(c.session,raw,c.pushed,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
            if(!slab)return fail(c,RECON_CUDA_ERROR,"invalid CUDA slab plan",true);
            for(uint32_t z0=0;z0<p.Rzn;){
                if(c.cancelled.load())return fail(c,RECON_CANCELLED,"cancelled; call Recon_Reset",true);
                uint32_t depth=std::min(slab,p.Rzn-z0);size_t start=size_t(z0)*p.Rxn*p.Ryn;
                if(c.cuda.accumulateHost(c.session,z0,depth,coefficients.data(),c.accum.data()+start,message,sizeof(message)))
                    return fail(c,RECON_CUDA_ERROR,message,true);
                z0+=depth;
            }
        }
        ++c.pushed;
        c.progressPercent=static_cast<unsigned int>((uint64_t(c.pushed)*100)/p.ImageQuantity);
    }
    return checkState(c);
}
void quantizeOutput(ReconContext& c,const float* values,float scale,uint16_t* output){
    const size_t count=c.geom.voxels;
    float lo,hi;recon::autoWindow(values,count,scale,lo,hi);
    for(size_t i=0;i<count;++i){
        const float scaled=values[i]*scale;
        output[i]=recon::toU16(scaled,lo,hi);
    }
    c.error="uint16 automatic window ["+std::to_string(lo)+", "+std::to_string(hi)+"]";
}
// Only called for a complete host-side Float32 accumulation. No further Push
// can succeed until a Reset/new Run, so it is now the final output allocation.
void finalizeHostFloatOutput(ReconContext& c){
    if(c.hostAccumScaled)return;
    for(float& value:c.accum)value*=c.geom.scale;
    c.hostAccumScaled=true;
}
ReconResult getOutput(ReconContext& c,void* output){
    if(!output)return fail(c,RECON_INVALID_ARGUMENT,"output is null");
    if(c.deviceOutputRequired)
        return fail(c,RECON_BACKEND_UNAVAILABLE,"host volume output is disabled by Recon_RequireDeviceOutput");
    auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
    if(!c.pushed)return fail(c,RECON_INVALID_ARGUMENT,"no projections have been pushed");
    auto& p=c.param;auto& g=c.geom;
#ifdef FDKRECON_HAS_VULKAN
    if(c.vulkan){
        if(p.DataType==RECON_DATA_FLOAT32){
            if(!c.vulkan->read(static_cast<float*>(output),g.scale,c.cancelled))return checkState(c);
        }else{
            std::vector<float> values(g.voxels);
            if(!c.vulkan->read(values.data(),g.scale,c.cancelled))return checkState(c);
            quantizeOutput(c,values.data(),1.0f,static_cast<uint16_t*>(output));
        }
        return checkState(c);
    }
#endif
    if(!c.completedCuda.empty()){
        // Offline CUDA slabs arrive already scaled. Do not allocate a second
        // full host volume to convert/copy those same values.
        if(p.DataType==RECON_DATA_FLOAT32){
            auto* dst=static_cast<float*>(output);
            if(dst!=c.completedCuda.data())std::copy(c.completedCuda.begin(),c.completedCuda.end(),dst);
        }else quantizeOutput(c,c.completedCuda.data(),1.0f,static_cast<uint16_t*>(output));
    }else if(c.selectedBackend!=RECON_BACKEND_CUDA||!c.accum.empty()){
        if(p.DataType==RECON_DATA_FLOAT32){
            auto* dst=static_cast<float*>(output);
            if(c.hostAccumScaled){
                if(dst!=c.accum.data())std::copy(c.accum.begin(),c.accum.end(),dst);
            }else for(size_t i=0;i<g.voxels;++i)dst[i]=c.accum[i]*g.scale;
        }else quantizeOutput(c,c.accum.data(),g.scale,static_cast<uint16_t*>(output));
    }else{
        char message[512]={};
        if(p.DataType==RECON_DATA_FLOAT32){
            if(c.cuda.read(c.session,static_cast<float*>(output),g.scale,message,sizeof(message)))
                return fail(c,RECON_CUDA_ERROR,message,true);
        }else{
            // Existing non-strict resident CUDA UInt16 output is requested on
            // the host. The bridge reads Float32, then the public rule quantizes.
            std::vector<float> values(g.voxels);
            if(c.cuda.read(c.session,values.data(),g.scale,message,sizeof(message)))
                return fail(c,RECON_CUDA_ERROR,message,true);
            quantizeOutput(c,values.data(),1.0f,static_cast<uint16_t*>(output));
        }
    }
    return checkState(c);
}
ReconResult getHostOutput(ReconContext& c,const void** output){
    if(!output)return fail(c,RECON_INVALID_ARGUMENT,"output pointer is null");
    *output=nullptr;
    if(c.deviceOutputRequired)
        return fail(c,RECON_BACKEND_UNAVAILABLE,"host volume output is disabled by Recon_RequireDeviceOutput");
    const auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
    if(!c.pushed)return fail(c,RECON_INVALID_ARGUMENT,"no projections have been pushed");
    auto& p=c.param;auto& g=c.geom;
    if(p.DataType==RECON_DATA_FLOAT32){
#ifdef FDKRECON_HAS_VULKAN
        if(c.vulkan&&!c.hostOutputFloat.empty()){
            *output=c.hostOutputFloat.data();
            return RECON_SUCCESS;
        }
#endif
        if(!c.completedCuda.empty()){
            *output=c.completedCuda.data();
            return RECON_SUCCESS;
        }
        if(!c.accum.empty()&&c.pushed==p.ImageQuantity){
            finalizeHostFloatOutput(c);
            const auto finalized=checkState(c);
            if(finalized==RECON_SUCCESS)*output=c.accum.data();
            return finalized;
        }
        c.hostOutputFloat.resize(g.voxels);
        auto rc=getOutput(c,c.hostOutputFloat.data());
        if(rc==RECON_SUCCESS)*output=c.hostOutputFloat.data();
        return rc;
    }
#ifdef FDKRECON_HAS_VULKAN
    if(c.vulkan&&!c.hostOutputU16.empty()){
        c.error=c.vulkanHostWindow;
        *output=c.hostOutputU16.data();
        return RECON_SUCCESS;
    }
#endif
    c.hostOutputU16.resize(g.voxels);
    auto rc=getOutput(c,c.hostOutputU16.data());
    if(rc==RECON_SUCCESS){
#ifdef FDKRECON_HAS_VULKAN
        if(c.vulkan)c.vulkanHostWindow=c.error;
#endif
        *output=c.hostOutputU16.data();
    }
    return rc;
}
unsigned int completedPercent(uint64_t done,uint64_t total){
    if(done<=std::numeric_limits<uint64_t>::max()/100)
        return static_cast<unsigned int>(done*100/total);
    // Compare against ceil(total * percent / 100) without overflowing even
    // when depth * frame count is close to the uint64_t limit.
    for(unsigned int percent=100;percent;--percent)
        if(done>=(total/100)*percent+(total%100*percent+99)/100)return percent;
    return 0;
}

ReconResult runCuda(ReconContext& c,const uint16_t* input,uint32_t slab){
    auto& p=c.param;auto& g=c.geom;
    const bool uint16Resident=c.deviceOutputRequired&&p.DataType==RECON_DATA_UINT16;
    const uint32_t capacity=c.cuda.batchCapacity(c.session);
    if(!capacity)return fail(c,RECON_CUDA_ERROR,"invalid CUDA projection batch capacity",true);

    // Float32 resident mode has one full-volume accumulator. UInt16 resident
    // mode estimates one global automatic window on the first replay pass,
    // then quantizes each replayed slab into the final device allocation.
    const bool hostSlabs=slab<p.Rzn&&!uint16Resident&&!c.sharedDeviceOutput;
    if(hostSlabs){
        std::vector<float>().swap(c.accum);
        c.completedCuda.resize(g.voxels);
    }
    const uint64_t work=uint64_t(p.Rzn)*p.ImageQuantity;
    constexpr size_t sampleLimit=size_t{1}<<20;
    const size_t sampleStride=uint16Resident?1+(g.voxels-1)/sampleLimit:1;
    const size_t sampleCount=uint16Resident?1+(g.voxels-1)/sampleStride:0;
    std::vector<float> windowSamples;
    if(uint16Resident)windowSamples.reserve(sampleCount);
    const unsigned int passCount=uint16Resident?2u:1u;
    char message[512]={};
    if(uint16Resident&&c.cuda.beginUInt16WindowPass(c.session,message,sizeof(message)))
        return fail(c,RECON_CUDA_ERROR,message,true);
    for(unsigned int pass=0;pass<passCount;++pass){
      if(uint16Resident&&pass==1&&c.cuda.beginUInt16StorePass(c.session,message,sizeof(message)))
          return fail(c,RECON_CUDA_ERROR,message,true);
      for(uint32_t z0=0;z0<p.Rzn;){
        auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
        const uint32_t depth=std::min(slab,p.Rzn-z0);
        if(c.cuda.begin(c.session,z0,depth,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
        for(uint32_t first=0;first<p.ImageQuantity;){
            const uint32_t count=std::min(capacity,p.ImageQuantity-first);
            for(uint32_t k=first;k<first+count;++k){
                state=checkState(c);if(state!=RECON_SUCCESS)return state;
                if(c.cuda.enqueueFrame(c.session,input+size_t(k)*g.rawPixels,g.coefficients[k].data(),k,message,sizeof(message)))
                    return fail(c,RECON_CUDA_ERROR,message,true);
            }
            state=checkState(c);if(state!=RECON_SUCCESS)return state;
            // One checked fence for the whole batch, including the final tail.
            // Input is borrowed by queued H2D until Flush or the error drain.
            if(c.cuda.flush(c.session,message,sizeof(message)))return fail(c,RECON_CUDA_ERROR,message,true);
            first+=count;
            const auto passProgress=completedPercent(uint64_t(z0)*p.ImageQuantity+uint64_t(first)*depth,work);
            c.progressPercent=pass*100/passCount+passProgress/passCount;
        }
        state=checkState(c);if(state!=RECON_SUCCESS)return state;
        if(hostSlabs&&c.cuda.read(c.session,c.completedCuda.data()+size_t(z0)*p.Rxn*p.Ryn,g.scale,message,sizeof(message)))
            return fail(c,RECON_CUDA_ERROR,message,true);
        if(uint16Resident){
            const size_t outputPlane=size_t(p.Rxn)*p.Ryn;
            const size_t slabBegin=size_t(z0)*outputPlane;
            const size_t slabEnd=slabBegin+size_t(depth)*outputPlane;
            const size_t remainder=slabBegin%sampleStride;
            const size_t firstSample=slabBegin+(remainder?sampleStride-remainder:0);
            if(pass==0&&firstSample<slabEnd){
                const size_t slabSamples=1+(slabEnd-1-firstSample)/sampleStride;
                const size_t previousSamples=windowSamples.size();
                windowSamples.resize(previousSamples+slabSamples);
                if(c.cuda.readUInt16WindowSamples(c.session,windowSamples.data()+previousSamples,
                        firstSample-slabBegin,sampleStride,slabSamples,g.scale,message,sizeof(message)))
                    return fail(c,RECON_CUDA_ERROR,message,true);
            }
            if(pass==0&&c.cuda.endUInt16WindowSlab(c.session,message,sizeof(message)))
                return fail(c,RECON_CUDA_ERROR,message,true);
            if(pass==1&&c.cuda.storeUInt16Slab(c.session,g.scale,c.uint16WindowLow,
                         c.uint16WindowHigh,message,sizeof(message)))
                return fail(c,RECON_CUDA_ERROR,message,true);
        }
        if(c.sharedDeviceOutput&&p.DataType==RECON_DATA_FLOAT32&&
           c.cuda.storeFloat32Slab(c.session,g.scale,size_t(z0)*size_t(p.Rxn)*p.Ryn,message,sizeof(message)))
            return fail(c,RECON_CUDA_ERROR,message,true);
        z0+=depth;
      }
      if(uint16Resident&&pass==0){
          if(c.cuda.endUInt16WindowPass(c.session,message,sizeof(message)))
              return fail(c,RECON_CUDA_ERROR,message,true);
          recon::autoWindowFromSamples(windowSamples,c.uint16WindowLow,c.uint16WindowHigh);
          std::vector<float>().swap(windowSamples);
      }
    }
    auto state=checkState(c);if(state!=RECON_SUCCESS)return state;
    if(uint16Resident)c.uint16OutputComplete=true;
    c.pushed=p.ImageQuantity;c.initialized=true;
    return RECON_SUCCESS;
}

ReconResult run(ReconContext& c,const uint16_t* input){
    if(!input)return fail(c,RECON_INVALID_ARGUMENT,"projections is null");
    reset(c,false);
    if(c.deviceOutputRequired&&(c.param.DataType==RECON_DATA_UINT16||c.deviceOutputNeedsReinitialize||c.sharedDeviceOutput)){
        char message[512]={};
        if(c.cuda.reinitialize(c.session,message,sizeof(message)))
            return fail(c,RECON_CUDA_ERROR,message,true);
        c.deviceOutputNeedsReinitialize=false;
    }
    const uint32_t slab=plannedSlabDepth(c);
    ReconResult state;
    if (c.selectedBackend == RECON_BACKEND_CUDA) {
        // push() performs the same preflight for incremental CPU/Vulkan work;
        // keep this check on the CUDA branch so a full Run does not validate
        // the device plan twice.
        state=checkDeviceOutputPlan(c,slab);if(state!=RECON_SUCCESS)return state;
        state=checkState(c);if(state!=RECON_SUCCESS)return state;
        if(!slab)return fail(c,RECON_CUDA_ERROR,"invalid CUDA slab plan",true);
        state=runCuda(c,input,slab);
    } else {
        state=push(c,input,c.param.ImageQuantity);
    }
    if(state!=RECON_SUCCESS)return state;
    c.progressPercent=100;
    return RECON_SUCCESS;
}
ReconResult getDeviceOutput(ReconContext& context,const void** output){
    if(!output)return fail(context,RECON_INVALID_ARGUMENT,"output pointer is null");
    *output=nullptr;
    if(context.selectedBackend != RECON_BACKEND_CUDA)
        return fail(context,RECON_INVALID_ARGUMENT,"device output is available only for the CUDA backend");
    if(context.param.DataType!=RECON_DATA_FLOAT32&&context.param.DataType!=RECON_DATA_UINT16)
        return fail(context,RECON_INVALID_ARGUMENT,"device output supports Float32 or UInt16");
    auto state=checkState(context);
    if(state!=RECON_SUCCESS)return state;
    if(context.sharedDeviceOutput){
        if(!context.initialized||context.pushed!=context.param.ImageQuantity)
            return fail(context,RECON_INVALID_ARGUMENT,"complete reconstruction is not available");
        if(context.param.DataType==RECON_DATA_UINT16){
            char message[512]={};
            const void* ignored=nullptr;
            if(context.cuda.getUInt16OutputPointer(context.session,&ignored,message,sizeof(message)))
                return fail(context,RECON_CUDA_ERROR,message);
        }
        *output=context.sharedOutput;
        return RECON_SUCCESS;
    }
    if(context.deviceOutputRequired&&!context.deviceOutputNeedsReinitialize){
        const auto plan=checkDeviceOutputPlan(context,plannedSlabDepth(context));
        if(plan!=RECON_SUCCESS)return plan;
    }
    if(!context.initialized||context.pushed!=context.param.ImageQuantity)
        return fail(context,RECON_INVALID_ARGUMENT,"complete reconstruction is not available");
    if(context.deviceOutputNeedsReinitialize&&!context.convertedDeviceUInt16)
        return fail(context,RECON_INVALID_ARGUMENT,"device output is invalidated; run the reconstruction again");
    if(context.param.DataType==RECON_DATA_UINT16&&!context.uint16OutputComplete)
        return fail(context,RECON_INVALID_ARGUMENT,"complete UInt16 device output is not available");
    char message[512]={};
    const void* deviceOutput=nullptr;
    const int result=context.convertedDeviceUInt16
        ? context.cuda.getConvertedUInt16OutputPointer(context.session,&deviceOutput,message,sizeof(message))
            : context.param.DataType==RECON_DATA_UINT16
            ? context.cuda.getUInt16OutputPointer(context.session,&deviceOutput,message,sizeof(message))
            : context.cuda.getOutputPointer(context.session,context.geom.scale,&deviceOutput,message,sizeof(message));
    if(result)return fail(context,RECON_CUDA_ERROR,message);
    state=checkState(context);
    if(state!=RECON_SUCCESS)return state;
    *output=deviceOutput;
    return RECON_SUCCESS;
}
template<class F> ReconResult operate(ReconHandle c,F&& action){
    if(!c)return RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(c->runMutex,std::try_to_lock);if(!lock.owns_lock())return RECON_BUSY;
    c->error.clear();
    ReconResult result;
    try{result=action(*c);}
#ifdef FDKRECON_HAS_VULKAN
    catch(const recon::VulkanFailure& e){result=fail(*c,e.result,e.what(),true);}
#endif
    catch(const std::bad_alloc&){result=fail(*c,RECON_OUT_OF_MEMORY,"allocation failed; call Recon_Reset",true);}
    catch(const std::exception& e){result=fail(*c,RECON_INTERNAL_ERROR,e.what(),true);}
    catch(...){result=fail(*c,RECON_INTERNAL_ERROR,"unknown runtime failure; call Recon_Reset",true);}
    // Drain queued transfers and discard any unsubmitted batch on cancellation
    // or failure. The caller is free to reuse its buffers after any return.
    if(result!=RECON_SUCCESS&&c->session)c->cuda.synchronize(c->session);
    return result;
}
}
extern "C" {
ReconResult RECON_CALL Recon_Create(const ReconParam* p,bool cuda,ReconHandle* out){
    return Recon_CreateWithBackend(p,cuda?RECON_BACKEND_CUDA:RECON_BACKEND_CPU,out);
}
ReconResult RECON_CALL Recon_CreateWithBackend(const ReconParam* p,ReconBackend backend,ReconHandle* out){
    return Recon_CreateWithOptions(p,backend,nullptr,out);
}
ReconResult RECON_CALL Recon_CreateWithOptions(const ReconParam* p,ReconBackend backend,
                                               const ReconOptions* options,ReconHandle* out){
    createError.clear();if(out)*out=nullptr;
    if(!p||!out){createError="param/outHandle is null";return RECON_INVALID_ARGUMENT;}
    if (!isValidBackend(backend)) { createError="invalid reconstruction backend"; return RECON_INVALID_ARGUMENT; }
    try{
        validateOptions(options);
        *out=new ReconContext(*p,backend,options);
        return RECON_SUCCESS;
    }
    catch(const std::invalid_argument& e){createError=e.what();return RECON_INVALID_ARGUMENT;}
#ifdef FDKRECON_HAS_VULKAN
    catch(const recon::VulkanFailure& e){createError=boundedUtf8(e.what(),1023);return e.result;}
#endif
    catch(const std::bad_alloc&){createError="allocation failed during Create";return RECON_OUT_OF_MEMORY;}
    catch(const BackendUnavailable& e){createError=e.what();return RECON_BACKEND_UNAVAILABLE;}
    catch(const CudaBackendFailure& e){createError=e.what();return backend==RECON_BACKEND_AUTOMATIC?RECON_CUDA_ERROR:RECON_BACKEND_UNAVAILABLE;}
    catch(const std::exception& e){createError=e.what();return backend==RECON_BACKEND_CUDA?RECON_CUDA_ERROR:RECON_INTERNAL_ERROR;}
    catch(...){createError="unknown Create failure";return RECON_INTERNAL_ERROR;}
}
ReconResult RECON_CALL Recon_CreateSharedWithOptions(const ReconParam* p,ReconBackend backend,
    const ReconOptions* options,void* output,void* hostAddress,size_t byteLength,bool hostMapped,
    ReconHandle* out){
    if(out)*out=nullptr;
    createError.clear();
    if(!p||!out||!output||!byteLength||hostMapped!=static_cast<bool>(hostAddress)){
        createError="invalid shared reconstruction output arguments";
        return RECON_INVALID_ARGUMENT;
    }
    if(!isValidBackend(backend)){
        createError="invalid reconstruction backend";
        return RECON_INVALID_ARGUMENT;
    }
    try{
        validateOptions(options);
        *out=new ReconContext(*p,backend,options,output,hostAddress,byteLength,hostMapped);
        return RECON_SUCCESS;
    }
    catch(const std::invalid_argument& e){createError=e.what();return RECON_INVALID_ARGUMENT;}
#ifdef FDKRECON_HAS_VULKAN
    catch(const recon::VulkanFailure& e){createError=boundedUtf8(e.what(),1023);return e.result;}
#endif
    catch(const std::bad_alloc&){createError="allocation failed during Create";return RECON_OUT_OF_MEMORY;}
    catch(const BackendUnavailable& e){createError=e.what();return RECON_BACKEND_UNAVAILABLE;}
    catch(const CudaBackendFailure& e){createError=e.what();return backend==RECON_BACKEND_AUTOMATIC?RECON_CUDA_ERROR:RECON_BACKEND_UNAVAILABLE;}
    catch(const std::exception& e){createError=e.what();return backend==RECON_BACKEND_CUDA?RECON_CUDA_ERROR:RECON_INTERNAL_ERROR;}
    catch(...){createError="unknown Create failure";return RECON_INTERNAL_ERROR;}
}
ReconResult RECON_CALL Recon_ProbeBackend(ReconBackend requested,int device,ReconBackend* selected,char* name,size_t nameCapacity){
    createError.clear();
    if(selected)*selected=RECON_BACKEND_NONE;
    if(name&&nameCapacity)*name='\0';
    if(!selected || (name==nullptr)!=(nameCapacity==0)){
        createError="selected is required; pass either a nonempty device-name buffer or null/0";
        return RECON_INVALID_ARGUMENT;
    }
    try{
        auto choice=chooseBackend(requested,device);
        if(name&&nameCapacity<=choice.name.size()){
            createError="device name buffer is too small";
            return RECON_BUFFER_TOO_SMALL;
        }
        createError=std::move(choice.reason);
        if(name)std::memcpy(name,choice.name.c_str(),choice.name.size()+1);
        *selected=choice.selected;
        return RECON_SUCCESS;
    }catch(const std::invalid_argument& e){createError=boundedUtf8(e.what(),1023);return RECON_INVALID_ARGUMENT;}
#ifdef FDKRECON_HAS_VULKAN
    catch(const recon::VulkanFailure& e){createError=boundedUtf8(e.what(),1023);return e.result;}
#endif
    catch(const BackendUnavailable& e){createError=boundedUtf8(e.what(),1023);return RECON_BACKEND_UNAVAILABLE;}
    catch(const CudaBackendFailure& e){createError=boundedUtf8(e.what(),1023);return RECON_CUDA_ERROR;}
    catch(const std::bad_alloc&){createError="allocation failed during backend probe";return RECON_OUT_OF_MEMORY;}
    catch(const std::exception& e){createError=boundedUtf8(e.what(),1023);return RECON_INTERNAL_ERROR;}
    catch(...){createError="unknown backend probe failure";return RECON_INTERNAL_ERROR;}
}
ReconBackend RECON_CALL Recon_GetRequestedBackend(ReconHandle c){return c?c->requestedBackend:RECON_BACKEND_NONE;}
ReconBackend RECON_CALL Recon_GetSelectedBackend(ReconHandle c){return c?c->selectedBackend:RECON_BACKEND_NONE;}
const char* RECON_CALL Recon_GetBackendFallbackReason(ReconHandle c){
    return c?c->backendFallbackReason.c_str():"invalid reconstruction handle";
}
float RECON_CALL Recon_GetProgress(ReconHandle c){
    return c?float(c->progressPercent.load(std::memory_order_relaxed))/100.0f:0.0f;
}
ReconResult RECON_CALL Recon_RequireDeviceOutput(ReconHandle c){
    return operate(c,[](ReconContext& context){
        if(context.executionStarted)
            return fail(context,RECON_INVALID_ARGUMENT,"require device output before the first Recon_Run or Recon_PushProjections");
        context.deviceOutputRequired=true;
        const auto result=checkDeviceOutputPlan(context,plannedSlabDepth(context));
        if(result!=RECON_SUCCESS)
            // A failed request must not leave a CPU handle marked as
            // device-only; otherwise a later Run would dereference the
            // uninitialized CUDA function table.
            context.deviceOutputRequired=false;
        return result;
    });
}
ReconResult RECON_CALL Recon_RequireSharedDeviceOutput(ReconHandle c,void* output,size_t byteLength){
    return operate(c,[&](ReconContext& context){
        if(context.executionStarted)
            return fail(context,RECON_INVALID_ARGUMENT,"bind shared output before the first Recon_Run or Recon_PushProjections");
        if(context.sharedDeviceOutput)
            return fail(context,RECON_INVALID_ARGUMENT,"shared output has already been bound to this handle");
        if(!output||context.selectedBackend!=RECON_BACKEND_CUDA||!context.session)
            return fail(context,RECON_BACKEND_UNAVAILABLE,"shared output requires a CUDA backend and a valid device buffer");
        const size_t scalarBytes=context.param.DataType==RECON_DATA_UINT16?sizeof(uint16_t):
            context.param.DataType==RECON_DATA_FLOAT32?sizeof(float):0;
        if(!scalarBytes||context.geom.voxels>SIZE_MAX/scalarBytes||
           byteLength!=context.geom.voxels*scalarBytes||
           reinterpret_cast<std::uintptr_t>(output)%scalarBytes)
            return fail(context,RECON_INVALID_ARGUMENT,"shared output byte length or alignment does not match the reconstruction volume");
        char message[512]={};
        if(context.cuda.bindOutput(context.session,output,byteLength,context.param.DataType,message,sizeof(message)))
            return fail(context,RECON_CUDA_ERROR,message);
        context.sharedDeviceOutput=true;
        context.sharedOutput=output;
        context.deviceOutputRequired=true;
        return checkDeviceOutputPlan(context,plannedSlabDepth(context));
    });
}
ReconResult RECON_CALL Recon_RequireSharedHostOutput(ReconHandle c,void* hostAddress,
    void* deviceAlias,size_t byteLength){
    return operate(c,[&](ReconContext& context){
        if(context.executionStarted)
            return fail(context,RECON_INVALID_ARGUMENT,"bind shared host output before the first Recon_Run or Recon_PushProjections");
        if(context.sharedDeviceOutput||context.sharedHostOutput)
            return fail(context,RECON_INVALID_ARGUMENT,"shared output has already been bound to this handle");
        if(!hostAddress||!deviceAlias||context.selectedBackend!=RECON_BACKEND_CUDA||!context.session)
            return fail(context,RECON_BACKEND_UNAVAILABLE,"shared host output requires a CUDA backend and a valid device mapping");
        const size_t scalarBytes=context.param.DataType==RECON_DATA_UINT16?sizeof(uint16_t):
            context.param.DataType==RECON_DATA_FLOAT32?sizeof(float):0;
        if(!scalarBytes||context.geom.voxels>SIZE_MAX/scalarBytes||
           byteLength!=context.geom.voxels*scalarBytes||
           reinterpret_cast<std::uintptr_t>(deviceAlias)%scalarBytes||
           reinterpret_cast<std::uintptr_t>(hostAddress)%scalarBytes)
            return fail(context,RECON_INVALID_ARGUMENT,"shared host output byte length or alignment does not match the reconstruction volume");
        char message[512]={};
        if(context.cuda.bindHostOutput(context.session,hostAddress,deviceAlias,byteLength,
                                       context.param.DataType,message,sizeof(message)))
            return fail(context,RECON_CUDA_ERROR,message);
        context.sharedHostOutput=true;
        context.sharedDeviceOutput=true;
        context.sharedOutput=deviceAlias;
        context.deviceOutputRequired=true;
        return checkDeviceOutputPlan(context,plannedSlabDepth(context));
    });
}
ReconResult RECON_CALL Recon_Run(ReconHandle c,const uint16_t* input){
    return operate(c,[&](ReconContext& context){context.executionStarted=true;return run(context,input);});
}
ReconResult RECON_CALL Recon_PushProjections(ReconHandle c,const uint16_t* input,unsigned int count){
    return operate(c,[&](ReconContext& context){context.executionStarted=true;return push(context,input,count);});
}
ReconResult RECON_CALL Recon_GetOutput(ReconHandle c,const void** output){
    return operate(c,[&](ReconContext& context){return getHostOutput(context,output);});
}
ReconResult RECON_CALL Recon_CopyOutput(ReconHandle c,void* output){
    return operate(c,[&](ReconContext& context){return getOutput(context,output);});
}
ReconResult RECON_CALL Recon_GetDeviceOutput(ReconHandle c,const void** output){
    return operate(c,[&](ReconContext& context){return getDeviceOutput(context,output);});
}
ReconResult RECON_CALL Recon_GetDeviceOutputInfo(ReconHandle c,const void** output,ReconDataType* dataType,size_t* byteLength){
    if(output)*output=nullptr;
    if(dataType)*dataType=RECON_DATA_FLOAT32;
    if(byteLength)*byteLength=0;
    return operate(c,[&](ReconContext& context){
        const auto result=getDeviceOutput(context,output);
        if(result!=RECON_SUCCESS)return result;
        const bool isUInt16=context.param.DataType==RECON_DATA_UINT16||context.convertedDeviceUInt16;
        const size_t bytesPerVoxel=isUInt16?sizeof(uint16_t):sizeof(float);
        if(context.geom.voxels>SIZE_MAX/bytesPerVoxel){
            if(output)*output=nullptr;
            return fail(context,RECON_INTERNAL_ERROR,"device output byte count overflow");
        }
        if(dataType)*dataType=isUInt16?RECON_DATA_UINT16:RECON_DATA_FLOAT32;
        if(byteLength)*byteLength=context.geom.voxels*bytesPerVoxel;
        return RECON_SUCCESS;
    });
}
ReconResult RECON_CALL Recon_ConvertDeviceOutputToUInt16(ReconHandle c){
    return operate(c,[](ReconContext& context){
        if(context.sharedDeviceOutput)
            return fail(context,RECON_INVALID_ARGUMENT,"shared output type is fixed when Recon_RequireSharedDeviceOutput is called");
        if(!context.deviceOutputRequired||context.selectedBackend!=RECON_BACKEND_CUDA||!context.session)
            return fail(context,RECON_BACKEND_UNAVAILABLE,"UInt16 device conversion requires CUDA device-only output");
        if(context.param.DataType!=RECON_DATA_FLOAT32)
            return fail(context,RECON_INVALID_ARGUMENT,"UInt16 device conversion requires Float32 reconstruction input");
        if(!context.initialized||context.pushed!=context.param.ImageQuantity)
            return fail(context,RECON_INVALID_ARGUMENT,"complete Float32 reconstruction is required before conversion");
        if(context.convertedDeviceUInt16)
            return fail(context,RECON_INVALID_ARGUMENT,"device output has already been converted to UInt16");
        auto state=checkState(context);if(state!=RECON_SUCCESS)return state;
        context.deviceOutputNeedsReinitialize=true;

        char message[512]={};
        const void* floatOutput=nullptr;
        if(context.cuda.getOutputPointer(context.session,context.geom.scale,&floatOutput,message,sizeof(message)))
            return fail(context,RECON_CUDA_ERROR,message,true);

        constexpr size_t sampleLimit=size_t{1}<<20;
        const size_t stride=1+(context.geom.voxels-1)/sampleLimit;
        const size_t sampleCount=1+(context.geom.voxels-1)/stride;
        std::vector<float> samples(sampleCount);
        if(context.cuda.readFloat32WindowSamples(context.session,samples.data(),0,stride,sampleCount,
                                                  message,sizeof(message)))
            return fail(context,RECON_CUDA_ERROR,message,true);
        state=checkState(context);if(state!=RECON_SUCCESS)return state;
        recon::autoWindowFromSamples(samples,context.uint16WindowLow,context.uint16WindowHigh);
        if(context.cuda.convertFloat32ToUInt16(context.session,context.uint16WindowLow,
                                                context.uint16WindowHigh,message,sizeof(message)))
            return fail(context,RECON_CUDA_ERROR,message,true);
        context.convertedDeviceUInt16=true;
        state=checkState(context);if(state!=RECON_SUCCESS)return state;
        return RECON_SUCCESS;
    });
}
ReconResult RECON_CALL Recon_Reset(ReconHandle c){
    return operate(c,[](ReconContext& context){reset(context);return RECON_SUCCESS;});
}
void RECON_CALL Recon_Cancel(ReconHandle c){if(c)c->cancelled=true;}
const char* RECON_CALL Recon_GetLastError(ReconHandle c){return c?c->error.c_str():createError.c_str();}
void RECON_CALL Recon_Destroy(ReconHandle c){delete c;}
}
