#include "qw_version.h"
// SPDX-License-Identifier: MIT
// QWFG. Offline tests and the live path share one pinned Vulkan engine.
#ifdef _WIN32
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <atomic>
#include <thread>
#include <iomanip>
#include <functional>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#endif
#include <zerofg/zerofg.h>
#include <vulkan/vulkan.hpp>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <algorithm>
#include <mutex>
#include <memory>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "pacing.h"
#include "fg_load.h"
#include "diagnostics.h"
#include "capture29.h"
#include "completion_slot.h"
#include "phase_trace.h"
#include "session_zip.h"
#include "real_audit.h"
#include "sync_engine.h"
#include "gpu_scheduling.h"
#include "gpu_sync.h"
#include "qw_vulkan_backend.h"
#include "stable_profile.h"
namespace {
using namespace std::string_view_literals;
using Clock = std::chrono::steady_clock;
using Pixels = std::vector<uint32_t>;
constexpr auto format = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkImageSubresourceRange color{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
constexpr int phases[] = {0,1,2,3,4,3,2,1};
constexpr unsigned ring = 8;
std::ofstream file;
std::mutex logMutex;
std::filesystem::path activeLog;
std::filesystem::path sessionFolder;
constexpr size_t logLimit=2'000'000;

template<class... T> void report(const T&... fields) {
    std::ostringstream line;
    (line << ... << fields);
    std::lock_guard guard(logMutex);
    std::cout << line.str() << std::endl;
    if(file.is_open()){
        auto bytes=line.str();
        if(sessionFolder.empty() && file.good() && size_t(file.tellp())+bytes.size()+2>logLimit){
            file.close();file.open(activeLog,std::ios::trunc);
        }
        file<<bytes<<std::endl;
    }
}
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
void check(VkResult rc, const char* op) {
    if (rc != VK_SUCCESS) throw std::runtime_error(std::string(op)+" VkResult="+std::to_string(rc));
}
void check(zerofg::Status rc, const char* op) {
    if (rc != zerofg::Status::kSuccess)
        throw std::runtime_error(std::string(op)+" ZeroFG status="+std::to_string(int(rc)));
}

// Exact 2:1 on even extents. Keep the last row/column of odd inputs
// inside the full source rectangle and round the working extent up.
struct WorkSize {unsigned w,h;};
constexpr WorkSize reducedSize(unsigned w,unsigned h){return {(w+1)/2,(h+1)/2};}
constexpr WorkSize balancedSize(unsigned w,unsigned h){return {unsigned((uint64_t(w)*3+3)/4),unsigned((uint64_t(h)*3+3)/4)};}
using qwfg::Scale;
constexpr bool usable(WorkSize size){return size.w>=64 && size.h>=64;}
constexpr auto packed=VK_FORMAT_A2B10G10R10_UNORM_PACK32;
struct Options {
    unsigned w=1280,h=720;
    std::optional<unsigned> adapter;
    bool list=false, smoke=false, software=false, qwTest=false;
    Scale scale=Scale::native;
};
Options parse(int argc, char** argv) {
    Options o;
    bool resolution=false;
    for (int i=1;i<argc;++i) {
        std::string_view a=argv[i];
        if (a=="--adapter" && !o.adapter && i+1<argc) {
            std::string_view number=argv[++i];
            unsigned n=0;
            auto end=number.data()+number.size();
            auto r=std::from_chars(number.data(),end,n);
            require(r.ec==std::errc{} && r.ptr==end,"Invalid adapter index");
            o.adapter=n;
        } else if (a=="--list-adapters" && argc==2) o.list=true;
        else if (a=="--qw-test" && !o.qwTest) o.qwTest=true;
        else if (a=="--smoke" && !o.smoke) o.smoke=true;
        else if (a=="--reduced" && o.scale==Scale::native) o.scale=Scale::half;
        else if (a=="--balanced" && o.scale==Scale::native) o.scale=Scale::balanced;
        else if (a=="--adaptive" && o.scale==Scale::native) o.scale=Scale::adaptive;
        else if (a=="--software" && !o.software) o.software=true;
        else if ((a=="--720p" || a=="--1080p") && !resolution) {
            resolution=true;
            if (a=="--1080p") { o.w=1920; o.h=1080; }
        } else throw std::runtime_error("Invalid or duplicate option. See --help");
    }
    require(!o.qwTest || (o.smoke && o.scale==Scale::native),"QW test requires native --smoke");
    require(!o.software || (o.smoke && o.adapter),"Software requires --smoke --adapter N");

    if (o.smoke && !resolution) { o.w=320; o.h=192; }
    return o;
}

// An object moves 8 px per pair, reversing at the ends of an eight-frame loop.
// The pattern moves with the object. A stationary post hides its leading edge.
Pixels scene(unsigned w, unsigned h, int shift, bool pan=false) {
    Pixels data(size_t(w)*h);
    for (int y=0;y<int(h);++y) for (int x=0;x<int(w);++x) {
        int u=x-int(w)/4-shift, v=y-int(h)/4;
        int hash=(x/6*31+y/5*67+(x/15)*(y/15))&127;
        unsigned r=90+hash,g=160+hash,b=260+hash;
        if (u>=0 && u<int(w)/3 && v>=0 && v<int(h)/2) {
            int t=(u/5*71+v/7*91+(u/11)*(v/13))&255;
            r=720+t; g=240+2*t; b=80+((u/8^v/8)&1)*440;
        }
        int post=x-(int(w)/4+int(w)/3+12);
        if (post>=0 && post<12 && y>int(h)/6 && y<int(h)*5/6) { r=60;g=800;b=400; }
        if(pan){
            int sx=x-shift+64;
            int tile=(sx/15*47+y/9*103+(sx/12)*(y/16))&255;
            r=200+tile*3;g=80+((sx/16^y/20)&1)*520;b=800-2*tile;
            // A fixed reticle sits in front of the moving background.
            int dx=std::abs(x-int(w)/2),dy=std::abs(y-int(h)/2);
            if(std::max(dx,dy)<18&&std::min(dx,dy)<2)r=g=b=1023;
        }
        data[size_t(y)*w+x]=(b>>2)|((g>>2)<<8)|((r>>2)<<16)|0xff000000u;
    }
    return data;
}
double mae(const Pixels& x,const Pixels& y) {
    uint64_t sum=0;
    for (size_t i=0;i<x.size();++i) for (unsigned s:{0u,8u,16u})
        sum+=std::abs(int((x[i]>>s)&255)-int((y[i]>>s)&255));
    return double(sum)/(3*x.size()); // 8-bit RGB levels
}
double elapsed(uint64_t a,uint64_t b,unsigned bits,double period,double host_ms) {
    if (!(host_ms>0) || !std::isfinite(host_ms) || !bits || bits>64 || !(period>0) || !std::isfinite(period)) return 0;
    // Reject a possible full wrap even if the masked difference looks small.
    if (host_ms*1e6>=std::ldexp(period,int(bits))) return 0;
    uint64_t mask=UINT64_MAX>>(64-bits);
    const double ms=double((b-a)&mask)*period/1e6;
    return std::isfinite(ms)&&ms<=host_ms+0.25?ms:0;
}
std::pair<double,double> stats(std::vector<double> values) {
    std::sort(values.begin(),values.end());
    size_t n=values.size();
    require(n!=0,"No samples");
    return {(values[(n-1)/2]+values[n/2])/2,values[(95*n+99)/100-1]};
}
// Offline reference for the even-sized synthetic static case. First average
// 2x2 texels, then reconstruct at pixel centers with clamped bilinear taps.
Pixels staticReference(const Pixels& src,unsigned w,unsigned h){
    require(w%2==0&&h%2==0,"Static fixture requires even dimensions");
    Pixels dst(src.size(),0xff000000);
    for(unsigned channel:{0u,8u,16u}){
        auto tap=[&](int x,int y){
            x=2*std::clamp(x,0,int(w/2)-1);
            y=2*std::clamp(y,0,int(h/2)-1);
            auto level=[&](unsigned i){return (src[i]>>channel)&255u;};
            unsigned i=y*w+x;
            return (level(i)+level(i+1)+level(i+w)+level(i+w+1)+2)/4;
        };
        for(int y=0;y<int(h);++y)for(int x=0;x<int(w);++x){
            int u=x/2,v=y/2,otherX=u+(x%2?1:-1),otherY=v+(y%2?1:-1);
            unsigned sum=9*tap(u,v)+3*tap(otherX,v)+3*tap(u,otherY)+tap(otherX,otherY);
            dst[y*w+x]|=((sum+8)/16)<<channel;
        }
    }
    return dst;
}
// Independent bilinear CPU reference for arbitrary reduced extent.
Pixels resample(const Pixels& src,unsigned sw,unsigned sh,unsigned dw,unsigned dh){
    Pixels dst(size_t(dw)*dh,0xff000000);
    for(unsigned y=0;y<dh;++y)for(unsigned x=0;x<dw;++x){
        double sx=(x+.5)*sw/dw-.5,sy=(y+.5)*sh/dh-.5;
        int ix=int(std::floor(sx)),iy=int(std::floor(sy));
        double fx=sx-ix,fy=sy-iy;
        for(unsigned c:{0u,8u,16u}){
            auto at=[&](int u,int v){return double((src[size_t(std::clamp(v,0,int(sh)-1))*sw+std::clamp(u,0,int(sw)-1)]>>c)&255u);};
            double a=at(ix,iy)*(1-fx)+at(ix+1,iy)*fx;
            double b=at(ix,iy+1)*(1-fx)+at(ix+1,iy+1)*fx;
            dst[size_t(y)*dw+x]|=unsigned(std::lround(a*(1-fy)+b*fy))<<c;
        }
    }
    return dst;
}
void selfTest() {
    require(usable(reducedSize(128,128))&&!usable(reducedSize(126,720)),"Minimum work size");
    auto bal=balancedSize(1921,1081);
    require(bal.w==1441&&bal.h==811,"Balanced odd dimensions");
    auto odd=reducedSize(1921,1081);
    require(odd.w==961&&odd.h==541,"Odd source dimensions");
    require(stats({5,1,2,4})==std::pair{3.,5.},"Percentiles");
    require(elapsed(0xfffffffe,3,32,2,1)==1e-5 && elapsed(3,3,64,1,1)==0,"Timestamp wrap");
    require(elapsed(0,10000000,64,1,1)==0 && elapsed(1,2,64,1,NAN)==0,"Invalid timestamp scope");
    require(elapsed(1,2,0,1,1)==0 && elapsed(1,2,16,1,1)==0,"Unavailable timestamp");
    auto a=scene(320,192,0),m=scene(320,192,4),b=scene(320,192,8);
    require(a==scene(320,192,0) && mae(m,a)>1 && mae(m,b)>1,"Scene");
    for (unsigned i=0;i<ring;i++) require(std::abs(phases[i]-phases[(i+1)%ring])==1,"Loop");
    report("Self-test passed (CPU only, no Vulkan dispatch)");
}

struct Adapter {
    VkPhysicalDevice id{};
    VkPhysicalDeviceProperties prop{};
    unsigned family=0,bits=0;
    unsigned computeFamily=0,computeBits=0,familyQueueCount=1;
    bool hasDedicatedCompute=false;
    std::string reason;
    bool hardware() const {
        return prop.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
               prop.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    }
};
struct Texture { zerofg::Image desc{}; VkDeviceMemory memory{}; };

struct Bench {
    Bench()=default;
    Bench(const Bench&)=delete;
    Bench& operator=(const Bench&)=delete;
#ifdef _WIN32
    HMODULE lib{};
#else
    void* lib{};
#endif
    vk::DispatchLoaderDynamic api;
    PFN_vkGetInstanceProcAddr get{};
    VkInstance instance{};
    Adapter gpu;
    VkDevice device{};
    VkQueue queue{};
    // Alpha 5.3 Rev 4: Enforced safe single-slot GPU execution (1 in-flight).
    // Worker::busy admits one GPU job at a time and QwVulkanEngine holds one shared
    // descriptor/intermediate-image graph; multi-slot overlap is intentionally disabled
    // until per-slot descriptors and intermediate images are warranted.
    static constexpr size_t kAsyncSlots = 1;
    struct AsyncGpuSlot {
        VkCommandPool pool{};
        VkCommandBuffer cmd{};
        VkFence fence{};
        VkQueryPool queries{};
        uint64_t frameId=0;
        uint64_t epoch=0;
        bool inFlight=false;
        bool quarantined=false;
        Clock::time_point submittedAt{};
    };
    std::array<AsyncGpuSlot, kAsyncSlots> asyncSlots{};
    // Active-slot convenience aliases kept in sync by bindActiveSlot() for legacy call sites.
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkQueryPool queries{};
    void bindActiveSlot(size_t idx) {
        auto& s = asyncSlots[idx % kAsyncSlots];
        pool = s.pool; cmd = s.cmd; fence = s.fence; queries = s.queries;
    }
    VkBuffer staging{};
    VkDeviceMemory host{};
    void* mapped{};
    std::array<Texture,ring+3> frames{}; // extra static duplicate and camera pair
    Texture out;
    // Distinct from the D3D input cache: a canceled upload may never have
    // been resampled. Only a previously submitted B with the exact ID hits.
    Texture scaledInputs[2],midpoint,qwOutput;
    unsigned front=0;
    bool reduced=false;
    Scale scale=Scale::native;
    WorkSize work{};
    struct Spare {
        Texture inputs[2],mid;
        std::unique_ptr<zerofg::Interpolator> engine;
        WorkSize size{};
        unsigned front=0;
    } spare;
    qwfg::LoadControl load;
    bool activeHalf=false;
    const char* path()const{return !reduced?"native":activeHalf?"half":"balanced";}
    void selectHalf(bool half){
        if(scale!=Scale::adaptive || activeHalf==half)return;
        // Only called after the previous fence completed or before the first
        // record. Each engine keeps its own sequence-keyed input cache.
        std::swap(engine,spare.engine);
        for(unsigned i=0;i<2;++i)std::swap(scaledInputs[i],spare.inputs[i]);
        std::swap(midpoint,spare.mid);
        std::swap(work,spare.size);std::swap(front,spare.front);
        activeHalf=half;
    }
    static constexpr unsigned kMaxQueries=8;
    unsigned queryCount()const{return useQwEngine?5:reduced?4:2;}
    void configure(unsigned width,unsigned height,Scale kind){
        w=width;h=height;scale=kind;reduced=kind!=Scale::native;activeHalf=kind==Scale::half;
        work=!reduced?WorkSize{w,h}:activeHalf?reducedSize(w,h):balancedSize(w,h);
        require(!reduced||(usable(work)&&(kind!=Scale::adaptive||usable(reducedSize(w,h)))),"Reduced FG unsuitable for this window size. Select Native");
        if(reduced){
            VkFormatProperties bgra{},rgb10{};
            api.vkGetPhysicalDeviceFormatProperties(gpu.id,format,&bgra);
            api.vkGetPhysicalDeviceFormatProperties(gpu.id,packed,&rgb10);
            require((bgra.optimalTilingFeatures&VK_FORMAT_FEATURE_BLIT_SRC_BIT)&&
                    (rgb10.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT),
                    "Reduced FG requires linear GPU blits. Select Native");
        }
        report("fg_path=",path()," adaptive_scale=",scale==Scale::adaptive," source=",w,"x",h," work=",work.w,"x",work.h,
               " output=",w,"x",h," working_pixels=",uint64_t(work.w)*work.h);
    }
    std::unique_ptr<zerofg::Interpolator> engine;
    unsigned w=0,h=0;
    VkDeviceSize bytes=0;

    ~Bench() {
        if (device) {
            bool anyQuarantined = uncertain;
            for (const auto& s : asyncSlots) if (s.quarantined) anyQuarantined = true;
            if (!anyQuarantined && api.vkDeviceWaitIdle) api.vkDeviceWaitIdle(device);
            qwEngine.shutdown();
            for (auto& s : asyncSlots) {
                if (s.quarantined) continue; // never destroy potentially in-flight Vulkan objects
                if (s.pool) api.vkDestroyCommandPool(device, s.pool, nullptr);
                s.pool = VK_NULL_HANDLE; s.cmd = VK_NULL_HANDLE;
            }
            pool = VK_NULL_HANDLE; cmd = VK_NULL_HANDLE;
            engine.reset();spare.engine.reset();
            auto release=[&](Texture& t){
                if (t.desc.view) api.vkDestroyImageView(device,t.desc.view,nullptr);
                if (t.desc.image) api.vkDestroyImage(device,t.desc.image,nullptr);
                if (t.memory) api.vkFreeMemory(device,t.memory,nullptr);
            };
            for (auto& t:frames) release(t);
            release(out);
            for(auto& t:scaledInputs)release(t);
            release(midpoint);
            release(qwOutput);
            for(auto& t:spare.inputs)release(t);
            release(spare.mid);
            if (mapped) api.vkUnmapMemory(device,host);
            if (staging) api.vkDestroyBuffer(device,staging,nullptr);
            if (host) api.vkFreeMemory(device,host,nullptr);
            for (auto& s : asyncSlots) {
                if (s.quarantined) continue;
                if (s.queries) api.vkDestroyQueryPool(device, s.queries, nullptr);
                if (s.fence) api.vkDestroyFence(device, s.fence, nullptr);
                s.queries = VK_NULL_HANDLE; s.fence = VK_NULL_HANDLE;
            }
            queries = VK_NULL_HANDLE; fence = VK_NULL_HANDLE;
            if (!anyQuarantined) {
                api.vkDestroyDevice(device,nullptr);
            }
        }
        if (instance) api.vkDestroyInstance(instance,nullptr);
#ifdef _WIN32
        if (lib) FreeLibrary(lib);
#else
        if (lib) dlclose(lib);
#endif
    }

    void open() {
#ifdef _WIN32
        lib=LoadLibraryExW(L"vulkan-1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (lib) get=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib,"vkGetInstanceProcAddr"));
#else
        lib=dlopen("libvulkan.so.1",RTLD_NOW|RTLD_LOCAL);
        if (lib) get=reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib,"vkGetInstanceProcAddr"));
#endif
        require(get!=nullptr,"Vulkan loader missing. Install the GPU driver");
        api.init(get);
        uint32_t version=0;
        require(api.vkEnumerateInstanceVersion && api.vkEnumerateInstanceVersion(&version)==VK_SUCCESS &&
                version>=VK_API_VERSION_1_3,"Vulkan 1.3 loader required");
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName="QWFG"; app.applicationVersion=VK_MAKE_API_VERSION(0,1,0,5); app.apiVersion=VK_API_VERSION_1_3;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo=&app;
        check(api.vkCreateInstance(&ci,nullptr,&instance),"CreateInstance");
        api.init(instance,get);
    }

    std::string qualify(Adapter& a) {
        if (a.prop.apiVersion<VK_API_VERSION_1_3) return "requires Vulkan 1.3";
        VkPhysicalDeviceVulkan13Features f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&f};
        api.vkGetPhysicalDeviceFeatures2(a.id,&features);
        if (!f.synchronization2 || !f.maintenance4 || !features.features.shaderStorageImageExtendedFormats)
            return "requires synchronization2, maintenance4 and extended storage formats";
        constexpr auto work=VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|
                            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        for (auto fmt:{format,VK_FORMAT_A2B10G10R10_UNORM_PACK32,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16G16B16A16_SFLOAT}) {
            VkFormatProperties p{};
            api.vkGetPhysicalDeviceFormatProperties(a.id,fmt,&p);
            VkFormatFeatureFlags need=work;
            if (fmt==VK_FORMAT_A2B10G10R10_UNORM_PACK32 || fmt==VK_FORMAT_R8G8B8A8_UNORM)
                need=VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT|VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
            if (fmt==format) need=VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|
                                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT|
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
            if ((p.optimalTilingFeatures&need)!=need) return "missing storage/filter/transfer format "+std::to_string(fmt);
        }
        uint32_t n=0;
        api.vkGetPhysicalDeviceQueueFamilyProperties(a.id,&n,nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        api.vkGetPhysicalDeviceQueueFamilyProperties(a.id,&n,families.data());
        bool found=false;
        for (unsigned i=0;i<n;++i) if ((families[i].queueFlags&(VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT))==(VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT)) {
            a.family=i; a.bits=families[i].timestampValidBits; a.familyQueueCount=std::max(1u,families[i].queueCount); found=true;
            if (a.bits) break;
        }
        // Alpha 5.3 Rev 2: Capability DETECTION & LOGGING ONLY (cross-queue async compute dispatch is NOT yet active).
        a.computeFamily=a.family;
        a.computeBits=a.bits;
        a.hasDedicatedCompute=false;
        for (unsigned i=0;i<n;++i) {
            const VkQueueFlags qf=families[i].queueFlags;
            if ((qf&VK_QUEUE_COMPUTE_BIT) && !(qf&VK_QUEUE_GRAPHICS_BIT)) {
                a.computeFamily=i;
                a.computeBits=families[i].timestampValidBits;
                a.hasDedicatedCompute=true;
                if (a.computeBits) break;
            }
        }
        return found?"":"no graphics+compute queue";
    }
    std::vector<Adapter> adapters;
    bool select(const Options& o) {
        uint32_t n=0;
        check(api.vkEnumeratePhysicalDevices(instance,&n,nullptr),"Enumerate count");
        require(n>0,"No Vulkan devices");
        std::vector<VkPhysicalDevice> ids(n);
        check(api.vkEnumeratePhysicalDevices(instance,&n,ids.data()),"Enumerate devices");
        adapters.resize(n);
        std::optional<unsigned> best;
        for (unsigned i=0;i<n;++i) {
            auto& a=adapters[i]; a.id=ids[i];
            api.vkGetPhysicalDeviceProperties(a.id,&a.prop);
            auto& p=a.prop;
            VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
            if (p.apiVersion>=VK_API_VERSION_1_2) {
                VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&driver};
                api.vkGetPhysicalDeviceProperties2(a.id,&props);
            }
            a.reason=qualify(a);
            report("adapter=",i," name=",p.deviceName," type=",vk::to_string(vk::PhysicalDeviceType(p.deviceType)),
                   " api=",VK_API_VERSION_MAJOR(p.apiVersion),".",VK_API_VERSION_MINOR(p.apiVersion),".",VK_API_VERSION_PATCH(p.apiVersion),
                   " driver=",driver.driverName," ",driver.driverInfo," raw=",p.driverVersion,
                   " capabilities=",a.reason.empty()?"OK":a.reason," timestamp_bits=",a.bits);
            if (a.hardware() && a.reason.empty() && (!best ||
                (p.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                 adapters[*best].prop.deviceType!=VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU))) best=i;
        }
        if (o.list) return false;
        if (o.adapter) best=o.adapter;
        require(best && *best<n,"No eligible adapter or invalid index. Check --list-adapters");
        gpu=adapters[*best];
        require(gpu.reason.empty(),gpu.reason);
        require(o.software ? gpu.prop.deviceType==VK_PHYSICAL_DEVICE_TYPE_CPU : gpu.hardware(),
                "Device type rejected. Software requires explicit CPU smoke mode");
        report("selected=",*best," ",gpu.prop.deviceName,o.software?" SOFTWARE SMOKE ONLY":" hardware",
               " queue=",gpu.family," family_queues=",gpu.familyQueueCount,
               " async_compute_available=",gpu.hasDedicatedCompute?1:0,
               " compute_queue_family=",gpu.computeFamily,
               " timestamp_period_ns=",gpu.prop.limits.timestampPeriod);
        return true;
    }

    void allocate(VkMemoryRequirements req,VkMemoryPropertyFlags flags,VkDeviceMemory& memory) {
        VkPhysicalDeviceMemoryProperties props{};
        api.vkGetPhysicalDeviceMemoryProperties(gpu.id,&props);
        for (unsigned i=0;i<props.memoryTypeCount;++i) {
            if ((req.memoryTypeBits&(1u<<i)) && (props.memoryTypes[i].propertyFlags&flags)==flags) {
                VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                info.allocationSize=req.size; info.memoryTypeIndex=i;
                check(api.vkAllocateMemory(device,&info,nullptr,&memory),"AllocateMemory");
                return;
            }
        }
        throw std::runtime_error("No compatible memory type");
    }
    void texture(Texture& t,WorkSize size,VkFormat fmt,VkImageUsageFlags usage) {
        auto& d=t.desc;
        d.width=size.w;d.height=size.h;d.format=fmt;d.creation_facts_known=true;d.usage=usage;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D; ci.format=fmt; ci.extent={size.w,size.h,1};
        ci.mipLevels=ci.arrayLayers=1; ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.tiling=VK_IMAGE_TILING_OPTIMAL; ci.usage=d.usage;
        check(api.vkCreateImage(device,&ci,nullptr,&d.image),"CreateImage");
        VkMemoryRequirements req{};
        api.vkGetImageMemoryRequirements(device,d.image,&req);
        allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,t.memory);
        check(api.vkBindImageMemory(device,d.image,t.memory,0),"BindImageMemory");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=d.image; vi.format=fmt; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.subresourceRange=color;
        check(api.vkCreateImageView(device,&vi,nullptr,&d.view),"CreateImageView");
    }

    void prepareDevice(bool interop=false) {
        float priority=0.5f;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex=gpu.family; qi.queueCount=1; qi.pQueuePriorities=&priority;
        VkPhysicalDeviceVulkan13Features f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        f.synchronization2=f.maintenance4=VK_TRUE;
        VkPhysicalDeviceFeatures enabled{};
        enabled.shaderStorageImageExtendedFormats=VK_TRUE;
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&f};
        ci.queueCreateInfoCount=1; ci.pQueueCreateInfos=&qi; ci.pEnabledFeatures=&enabled;
#ifdef _WIN32
        const char* interopExt[]={VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME};
        if (interop) {
            uint32_t count=0;
            check(api.vkEnumerateDeviceExtensionProperties(gpu.id,nullptr,&count,nullptr),"Extension count");
            std::vector<VkExtensionProperties> available(count);
            check(api.vkEnumerateDeviceExtensionProperties(gpu.id,nullptr,&count,available.data()),"Extensions");
            for (auto name:interopExt)
                require(std::any_of(available.begin(),available.end(),[&](auto& e){return std::strcmp(e.extensionName,name)==0;}),
                        std::string("Missing live interop extension ")+name);
            ci.enabledExtensionCount=2; ci.ppEnabledExtensionNames=interopExt;
        }
#else
        require(!interop,"Windows interop is unavailable");
#endif
        check(api.vkCreateDevice(gpu.id,&ci,nullptr,&device),"CreateDevice");
        api.init(instance,get,device);
        api.vkGetDeviceQueue(device,gpu.family,0,&queue);
        for (size_t i = 0; i < kAsyncSlots; ++i) {
            auto& s = asyncSlots[i];
            VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pi.queueFamilyIndex=gpu.family;
            check(api.vkCreateCommandPool(device,&pi,nullptr,&s.pool),"CreateCommandPool");
            VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            command.commandPool=s.pool; command.commandBufferCount=1; command.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            check(api.vkAllocateCommandBuffers(device,&command,&s.cmd),"AllocateCommandBuffers");
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(api.vkCreateFence(device,&fi,nullptr,&s.fence),"CreateFence");
            if (gpu.bits && gpu.prop.limits.timestampPeriod>0) {
                VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                query.queryType=VK_QUERY_TYPE_TIMESTAMP; query.queryCount=kMaxQueries;
                check(api.vkCreateQueryPool(device,&query,nullptr,&s.queries),"CreateQueryPool");
            }
        }
        bindActiveSlot(0);
    }
    void prepare(const Options& o) {
        configure(o.w,o.h,o.scale); bytes=VkDeviceSize(w)*h*4;
        prepareDevice();
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes; bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        check(api.vkCreateBuffer(device,&bi,nullptr,&staging),"CreateBuffer");
        VkMemoryRequirements req{};
        api.vkGetBufferMemoryRequirements(device,staging,&req);
        allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,host);
        check(api.vkBindBufferMemory(device,staging,host,0),"BindBufferMemory");
        check(api.vkMapMemory(device,host,0,bytes,0,&mapped),"Map staging");
        constexpr auto base=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        for(auto& t:frames)texture(t,{w,h},format,base|(reduced?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:0));
        texture(out,{w,h},format,base|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        prepareEngine();
    }
    qw::QwVulkanEngine qwEngine;
    qw::AdaptiveResolutionControl qwAdaptiveRes;
    bool useQwEngine=false;
    bool prepareQwEngine(const qw::QwEngineConfig& qwCfg,const std::filesystem::path& shaderDir){
        qwEngine.config=qwCfg;
        useQwEngine=qwEngine.initialize(gpu.id,device,
            reinterpret_cast<PFN_vkGetDeviceProcAddr>(api.vkGetDeviceProcAddr),
            api.vkGetPhysicalDeviceMemoryProperties,shaderDir)&&qwEngine.resize(w,h);
        if(!useQwEngine)qwEngine.shutdown();
        else texture(qwOutput,{w,h},VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        return useQwEngine;
    }
    void prepareEngine() {
        preparePath(engine,scaledInputs,midpoint,work);
        if(scale==Scale::adaptive){
            spare.size=reducedSize(w,h);
            preparePath(spare.engine,spare.inputs,spare.mid,spare.size);
        }
    }
    void preparePath(std::unique_ptr<zerofg::Interpolator>& engine,Texture (&inputs)[2],Texture& mid,WorkSize work){
        zerofg::CreateInfo z;
        z.vulkan={instance,gpu.id,device,get};
        z.mode=zerofg::Mode::kReallyZero;
        z.backend=zerofg::Backend::kCompat;
        z.frame_context_count=1;
        z.capabilities.effective_api_version=VK_API_VERSION_1_3;
        z.capabilities.synchronization2_enabled=true;
        z.capabilities.shader_storage_image_extended_formats_enabled=true;
        z.capabilities.maintenance4_enabled=z.capabilities.maintenance4_supported=true;
        zerofg::Status status{};
        engine=zerofg::Interpolator::Create(z,&status);
        check(status,"Create");
        require(bool(engine),"Missing Interpolator");
        check(engine->Resize(work.w,work.h,format,reduced?packed:format),"Resize");
        if(reduced){
            for(auto& t:inputs)texture(t,work,format,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
            texture(mid,work,packed,VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        }
    }

    bool lastSubmitAttempted=false;
    bool lastSubmitSucceeded=false;
    void begin() {
        if(uncertain)throw std::logic_error("Cannot reuse an outstanding Vulkan submission");
        lastSubmitAttempted=false;
        lastSubmitSucceeded=false;
        if (!hasActiveCmdSlot) {
            size_t slot=0;
            if (!acquireAsyncSlot(nextCmdSlotFrameId++, 1, slot)) {
                throw std::logic_error("CommandSlotRing full: refusing early GPU resource reuse");
            }
        }
        bindActiveSlot(activeCmdSlot);
        check(api.vkResetCommandPool(device,pool,0),"ResetCommandPool");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(api.vkBeginCommandBuffer(cmd,&bi),"BeginCommandBuffer");
    }
    // Set immediately upon a deferred submit, cleared only on confirmed
    // completion or device loss. Worker quarantines even on a handoff error.
    // Alpha 5.3 Rev 2: Wire CommandSlotRing<3> to track in-flight submissions and prevent early reuse.
    // Note: vkWaitForFences remains ONLY as a bounded fallback drain when a fence is not yet signaled
    // at handoff/teardown time; completed submissions retire non-blockingly via vkGetFenceStatus.
    bool uncertain=false;
    qw::CommandSlotRing<kAsyncSlots> cmdSlotRing{};
    size_t activeCmdSlot=0;
    bool hasActiveCmdSlot=false;
    uint64_t nextCmdSlotFrameId=1;
    Clock::time_point queuedAt{};
    double queueMs=0,fenceMs=0,overlapMs=0;
    bool fenceReady=false;
    // Poll ALL in-flight async slots non-blockingly using each slot's own VkFence.
    void releaseUnusedCmdSlot() {
        if (hasActiveCmdSlot && !lastSubmitAttempted && !asyncSlots[activeCmdSlot].inFlight) {
            const auto nowTicks = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
            cmdSlotRing.markCompleted(activeCmdSlot, nowTicks);
            hasActiveCmdSlot = false;
        }
    }
    size_t tryRetireCmdSlots() {
        const auto nowTicks = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        return cmdSlotRing.retireReady(nowTicks, [&](size_t idx) {
            auto& s = asyncSlots[idx];
            if (!s.inFlight || s.quarantined || !s.fence) return false;
            if (api.vkGetFenceStatus(device, s.fence) == VK_SUCCESS) {
                s.inFlight = false;
                if (hasActiveCmdSlot && idx == activeCmdSlot) hasActiveCmdSlot = false;
                return true;
            }
            return false;
        });
    }
    // Acquire a free slot whose fence is confirmed signaled/unused; never blocks or reuses in-flight resources.
    bool acquireAsyncSlot(uint64_t frameId, uint64_t epoch, size_t& outSlot) {
        tryRetireCmdSlots();
        const auto nowTicks = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        if (!cmdSlotRing.acquire(outSlot, frameId, epoch, nowTicks)) return false;
        auto& s = asyncSlots[outSlot];
        if (s.inFlight || s.quarantined) {
            cmdSlotRing.quarantine(outSlot);
            return false;
        }
        s.frameId = frameId;
        s.epoch = epoch;
        s.inFlight = false;
        bindActiveSlot(outSlot);
        activeCmdSlot = outSlot;
        hasActiveCmdSlot = true;
        return true;
    }
    struct QueuedWork {
        void (*run)(void*) noexcept;
        void* data;
    };
    double submit(const void* next=nullptr, uint64_t timeout=90'000'000'000ull,
                  const QueuedWork* workWhileQueued=nullptr,bool defer=false) {
        tryRetireCmdSlots();
        const auto submitUs = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        if (!hasActiveCmdSlot) {
            size_t slot=0;
            if(!acquireAsyncSlot(nextCmdSlotFrameId++, 1, slot)) {
                throw std::logic_error("CommandSlotRing full: refusing early GPU resource reuse");
            }
        }
        bindActiveSlot(activeCmdSlot);
        auto& activeSlot = asyncSlots[activeCmdSlot];
        check(api.vkEndCommandBuffer(cmd),"EndCommandBuffer");
        check(api.vkResetFences(device,1,&fence),"ResetFences");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.pNext=next; si.commandBufferCount=1; si.pCommandBuffers=&cmd;
        auto start=Clock::now();
        lastSubmitAttempted=true;
        VkResult submitRc=api.vkQueueSubmit(queue,1,&si,fence);
        if (submitRc != VK_SUCCESS) {
            if (submitRc == VK_ERROR_DEVICE_LOST) {
                activeSlot.inFlight=false;
                activeSlot.quarantined=true;
                cmdSlotRing.quarantine(activeCmdSlot);
                hasActiveCmdSlot=false;
            }
            check(submitRc,"QueueSubmit");
        }
        lastSubmitSucceeded=true;
        queuedAt=Clock::now();
        activeSlot.inFlight=true;
        activeSlot.submittedAt=queuedAt;
        queueMs=std::chrono::duration<double,std::milli>(queuedAt-start).count();
        if(defer){
            uncertain=true;
            if(workWhileQueued)workWhileQueued->run(workWhileQueued->data);
            return 0;
        }
        return completeSubmission(next!=nullptr,timeout,workWhileQueued,false);
    }
    static constexpr bool shouldPollFence(Clock::duration age){
        return age>=std::chrono::microseconds(50);
    }
    double completeSubmission(bool live,uint64_t timeout,const QueuedWork* workWhileQueued,bool deferred){
        const auto queued=queuedAt;
        // Only independent host work may overlap this submission. Never
        // poll in a loop or allow a late ticket to bypass the drain.
        auto waitStart=queued;
        VkResult rc=VK_NOT_READY;
        if(deferred){
            waitStart=Clock::now();
            if(shouldPollFence(waitStart-queued))
                rc=api.vkGetFenceStatus(device,fence);
        }else if(workWhileQueued){
            workWhileQueued->run(workWhileQueued->data);
            waitStart=Clock::now();
            // A near-empty overlap almost always needs the wait anyway.
            if(waitStart-queued>=std::chrono::microseconds(50))
                rc=api.vkGetFenceStatus(device,fence);
        }
        fenceReady=rc==VK_SUCCESS;
        if(rc==VK_NOT_READY)rc=api.vkWaitForFences(device,1,&fence,VK_TRUE,timeout);
        if (rc!=VK_SUCCESS) {
            if(live){
                // Live: device loss completes pending operations for destruction.
                // A timeout does not. Keep the whole interop graph alive then.
                uncertain=rc!=VK_ERROR_DEVICE_LOST;
                if(hasActiveCmdSlot && uncertain) { asyncSlots[activeCmdSlot].quarantined = true; cmdSlotRing.quarantine(activeCmdSlot); }
                check(rc,"Vulkan worker fence");
            }
            // Never destroy potentially in-flight objects or wait unboundedly
            // in device teardown. End this standalone diagnostic process.
            report("ERROR fence wait VkResult=",int(rc)," (bounded timeout). Aborting");
            std::_Exit(3);
        }
        auto end=Clock::now();
        uncertain=false;
        if(hasActiveCmdSlot){
            const auto endUs = std::chrono::duration_cast<std::chrono::microseconds>(end.time_since_epoch()).count();
            asyncSlots[activeCmdSlot].inFlight=false;
            cmdSlotRing.markCompleted(activeCmdSlot, endUs);
            hasActiveCmdSlot=false;
        }
        overlapMs=std::chrono::duration<double,std::milli>(waitStart-queued).count();
        fenceMs=std::chrono::duration<double,std::milli>(end-waitStart).count();
        return queueMs+overlapMs+fenceMs;
    }
    static VkImageMemoryBarrier layoutChange(zerofg::Image& d,VkImageLayout target) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout=d.layout; b.newLayout=target; b.image=d.image; b.subresourceRange=color;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        if (d.layout!=VK_IMAGE_LAYOUT_UNDEFINED) b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        d.layout=target;
        return b;
    }
    void transitions(const VkImageMemoryBarrier* changes,unsigned count){
        api.vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0,0,nullptr,0,nullptr,count,changes);
    }
    void transition(zerofg::Image& d,VkImageLayout target) {
        auto change=layoutChange(d,target);
        transitions(&change,1);
    }
    VkBufferImageCopy region() const {
        VkBufferImageCopy r{};
        r.imageExtent={w,h,1}; r.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        return r;
    }
    int offset(unsigned i)const{
        // On the tiny diagnostic, scale pan motion to the narrower viewport.
        int step=(i>ring && w<640)?4:8;
        return step*phases[i%ring];
    }
    VkImageLayout inputLayout()const{
        return reduced&&!useQwEngine?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    VkImageLayout outputLayout()const{
        return (reduced||useQwEngine)?VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:VK_IMAGE_LAYOUT_GENERAL;
    }
    void upload() {
        auto r=region();
        for (unsigned i=0;i<frames.size();++i) {
            auto pixels=scene(w,h,offset(i),i>ring);
            std::memcpy(mapped,pixels.data(),bytes);
            begin();
            if (!i) transition(out.desc,outputLayout());
            auto& d=frames[i].desc;
            transition(d,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            api.vkCmdCopyBufferToImage(cmd,staging,d.image,d.layout,1,&r);
            transition(d,inputLayout());
            submit();
        }
    }
    Pixels readback() {
        auto r=region();
        begin();
        transition(out.desc,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        api.vkCmdCopyImageToBuffer(cmd,out.desc.image,out.desc.layout,staging,1,&r);
        transition(out.desc,outputLayout());
        VkMemoryBarrier hostRead{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        hostRead.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; hostRead.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        api.vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                                 0,1,&hostRead,0,nullptr,0,nullptr);
        submit();
        Pixels result(size_t(w)*h);
        std::memcpy(result.data(),mapped,bytes);
        return result;
    }

    void linearBlit(const zerofg::Image& src,const zerofg::Image& dst){
        VkImageBlit r{};
        r.srcSubresource=r.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        r.srcOffsets[1]={int(src.width),int(src.height),1};
        r.dstOffsets[1]={int(dst.width),int(dst.height),1};
        api.vkCmdBlitImage(cmd,src.image,src.layout,dst.image,dst.layout,1,&r,VK_FILTER_LINEAR);
    }
    bool hasScaledInput(uint64_t id)const{
        return reduced&&id&&scaledInputs[front].desc.sequence==id;
    }
    // QWFG preparation for ReallyZero. Only B needs a blit on a sequence
    // hit. The two blits are independent. Group their layout dependencies
    // and the private midpoint transition without weakening access scopes.
    unsigned prepareInputs(const zerofg::Image& prev,const zerofg::Image& next){
        auto& a=scaledInputs[front].desc;
        auto& b=scaledInputs[front^1].desc;
        const bool hit=hasScaledInput(prev.sequence);
        VkImageMemoryBarrier changes[3];
        unsigned n=0;
        if(!hit)changes[n++]=layoutChange(a,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        changes[n++]=layoutChange(b,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        changes[n++]=layoutChange(midpoint.desc,VK_IMAGE_LAYOUT_GENERAL);
        transitions(changes,n);
        if(!hit)linearBlit(prev,a);
        linearBlit(next,b);
        n=0;
        if(!hit)changes[n++]=layoutChange(a,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        changes[n++]=layoutChange(b,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        transitions(changes,n);
        a.sequence=prev.sequence;b.sequence=next.sequence;
        return n;
    }
    struct Sample {
        double gpu_ms{},host_ms{},down{},core{},up{};
        double motion_ms=-1.0,synth_ms=-1.0,cam_reduce_ms=-1.0,cam_warp_ms=-1.0;
        unsigned shrinks=0,query_count=0;
        bool motion_reused=false,cam_warp_dispatched=false;
        qw::CameraWarpState cam_warp_state=qw::CameraWarpState::off;
        qw::CameraWarpFallbackReason cam_warp_fallback=qw::CameraWarpFallbackReason::disabled;
        float phase=0.5f;
    };
    Sample pair(unsigned a,unsigned b,uint64_t sequence,bool measure=false) {
        auto prev=frames[a].desc, next=frames[b].desc;
        prev.sequence=sequence; next.sequence=sequence+1;
        begin();
        return execute(prev,next,out.desc,measure);
    }
    static VkMemoryBarrier scratchReuse(){
        VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        reuse.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
        reuse.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        return reuse;
    }
    Sample execute(const zerofg::Image& prev,const zerofg::Image& next,const zerofg::Image& dst,
                   bool measure,const void* keys=nullptr,void (*release)(void*)=nullptr,void* context=nullptr,
                   bool scratchOrdered=false,const QueuedWork* workWhileQueued=nullptr,bool defer=false,float phase=0.5f,bool allowCameraWarp=true){
        // Both live and offline records have the same device memory dependency.
        // Imported-image ownership and host fence completion do not cover the
        // engine's private pyramid, flow history and indirect scratch buffers.
        // Serialize scratch reuse across records on the same queue, before timing.
        if(!scratchOrdered){
            auto reuse=scratchReuse();
            api.vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                     0,1,&reuse,0,nullptr,0,nullptr);
        }
        const unsigned nq=queryCount();
        const bool stamps=queries && measure && nq<=kMaxQueries;
        if (stamps) {
            api.vkCmdResetQueryPool(cmd,queries,0,nq);
            api.vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,queries,0);
        }
        Sample result;
        result.query_count=stamps?nq:0;
        auto mark=[&](unsigned i){
            if(stamps && i<nq)api.vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,queries,i);
        };
        result.phase=phase;
        if(useQwEngine&&qwEngine.isAvailable()){
            const uint64_t prevHits=qwEngine.motionReuseHits,prevCam=qwEngine.camReducePasses;
            qw::QwTimestampHook tsHook{stamps?queries:VK_NULL_HANDLE,stamps?api.vkCmdWriteTimestamp:nullptr,1};
            require(qwEngine.preparePair(cmd,prev.view,next.view,prev.sequence,next.sequence,allowCameraWarp,&tsHook),"QW preparePair");
            result.motion_reused=(qwEngine.motionReuseHits>prevHits);
            result.cam_warp_dispatched=qwEngine.camReducePasses>prevCam;
            result.cam_warp_fallback=qwEngine.lastCameraWarpFallback;
            if(!qwEngine.config.experimentalCameraWarp){
                result.cam_warp_state=qw::CameraWarpState::off;
            }else if(qwEngine.lastCameraWarpDispatched){
                result.cam_warp_state=qw::CameraWarpState::dispatched;
            }else{
                result.cam_warp_state=qw::CameraWarpState::fallback;
            }
            transition(qwOutput.desc,VK_IMAGE_LAYOUT_GENERAL);
            require(qwEngine.synthesizePhase(cmd,prev.view,next.view,qwOutput.desc.view,phase),"QW synthesizePhase");
            transition(qwOutput.desc,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            linearBlit(qwOutput.desc,dst);
            mark(4);
        }else if(reduced){
            auto& a=scaledInputs[front].desc;
            auto& b=scaledInputs[front^1].desc;
            auto& mid=midpoint.desc;
            result.shrinks=prepareInputs(prev,next);
            mark(1);
            check(engine->Interpolate(cmd,0,a,b,phase,mid),"Reduced Interpolate");
            mark(2);
            transition(mid,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            linearBlit(mid,dst);
            mark(3);
        }else{
            check(engine->Interpolate(cmd,0,prev,next,phase,dst),"Interpolate");
            mark(1);
        }
        if(release)release(context);
        result.host_ms=submit(keys,keys?3'000'000'000ull:90'000'000'000ull,workWhileQueued,defer);
        if(defer)return result;
        return finishSample(result,stamps);
    }
    Sample retire(Sample result){
        if(!uncertain)throw std::logic_error("No outstanding Vulkan submission");
        result.host_ms=completeSubmission(true,3'000'000'000ull,nullptr,true);
        return finishSample(result,queries!=VK_NULL_HANDLE);
    }
    Sample finishSample(Sample result,bool stamps){
        if(reduced)front^=1;
        // Clear every measurement even when the query count is missing or invalid.
        result.gpu_ms=result.down=result.core=result.up=0;
        result.motion_ms=result.synth_ms=result.cam_reduce_ms=result.cam_warp_ms=-1.0;
        if(stamps && result.query_count>=2 && result.query_count<=kMaxQueries){
            uint64_t ticks[kMaxQueries*2]{};
            auto rc=api.vkGetQueryPoolResults(device,queries,0,result.query_count,sizeof(ticks),ticks,sizeof(uint64_t)*2,
                VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            if(rc==VK_SUCCESS){
                bool allAvail=true;
                for(unsigned i=0;i<result.query_count;++i)if(ticks[i*2+1]==0){allAvail=false;break;}
                if(allAvail){
                    auto ms=[&](unsigned a,unsigned b){
                        return elapsed(ticks[a*2],ticks[b*2],gpu.bits,gpu.prop.limits.timestampPeriod,result.host_ms);
                    };
                    result.gpu_ms=ms(0,result.query_count-1);
                    if(result.gpu_ms>0&&useQwEngine&&qwEngine.isAvailable()&&result.query_count>=5){
                        if(!result.motion_reused)result.motion_ms=ms(0,1);
                        if(result.cam_warp_dispatched){
                            result.cam_reduce_ms=ms(1,2);
                            result.cam_warp_ms=ms(2,3);
                        }
                        result.synth_ms=ms(3,4);
                    }else if(!useQwEngine&&reduced&&result.query_count>=4){result.down=ms(0,1);result.core=ms(1,2);result.up=ms(2,3);}
                }
            }else if(rc!=VK_NOT_READY)check(rc,"GetQueryPoolResults");
        }
        return result;
    }
    void validate(const char* label,unsigned a,unsigned b,uint64_t seq,bool consecutive=false) {
        auto recorded=pair(a,b,seq);
        if(reduced)require(recorded.shrinks==(consecutive?1u:2u),"Unexpected reduced cache identity");
        auto pixels=readback();
        int x=offset(a), y=offset(b);
        bool pan=a>ring;
        auto truth=scene(w,h,(x+y)/2,pan), left=scene(w,h,x,pan), right=scene(w,h,y,pan);
        double error=mae(pixels,truth), da=mae(pixels,left), db=mae(pixels,right);
        Pixels blend(left.size());
        for(size_t i=0;i<left.size();++i)for(unsigned shift:{0u,8u,16u})
            blend[i]|=((((left[i]>>shift)&255)+((right[i]>>shift)&255)+1)/2)<<shift;
        double naive=mae(truth,blend);
        double endpoint=std::min(mae(truth,left),mae(truth,right));
        report("validation=",label," step_px=",y-x," rgb8_mae_to_truth=",error," best_endpoint_mae=",endpoint,
               " naive_blend_mae=",naive," distance_A=",da," distance_B=",db);
        if(x==y && reduced){
            double resampled=mae(pixels,activeHalf?staticReference(truth,w,h):resample(resample(truth,w,h,work.w,work.h),work.w,work.h,w,h));
            report("static_resampled_rgb8_mae=",resampled);
            require(error<=5 && resampled<=1,"Reduced static image mismatch");
        }else if (x==y) require(error<=1,"Static output mismatch");
        else require(error<std::min(endpoint,naive) && da>0.1 && db>0.1,"Motion output invalid or copied endpoint");
    }
    void run(bool smoke) {
        unsigned warm=smoke?2:8, count=smoke?4:64;
        report("mode=ReallyZero backend=Compat phase=0.5 workload=post-bgra-v1 dimensions=",w,"x",h,
               " warmup=",warm," measured=",count," in_flight=1");
        upload();
        validate("static",0,ring,1);
        validate("translation",0,1,10);
        validate("occlusion",1,2,11,true);
        validate("camera_pan_reticle",ring+1,ring+2,20);
        if(scale==Scale::adaptive){
            selectHalf(true);
            validate("adaptive_half_static",0,ring,31);
            validate("adaptive_half_motion",0,1,40);
            selectHalf(false);
            validate("adaptive_balanced_return",0,1,50);
        }
        report("Offline checks passed. Starting warm sequence");
        std::vector<double> gpuTimes,hostTimes,down,core,up;
        for (unsigned i=0;i<warm+count;++i) {
            auto s=pair(i%ring,(i+1)%ring,100+i,i>=warm);
            if(reduced)require(s.shrinks==(i?1u:2u),"Wrong reduced reuse");
            if (i<warm) continue;
            if(reduced&&s.gpu_ms>0){
                down.push_back(s.down);core.push_back(s.core);up.push_back(s.up);
            }
            if (s.gpu_ms>0 && std::isfinite(s.gpu_ms)) gpuTimes.push_back(s.gpu_ms);
            hostTimes.push_back(s.host_ms);
        }
        auto summarize=[&](const char* name,const std::vector<double>& times) {
            if (times.size()*4<count*3) {
                report(name," valid=",times.size(),"/",count," unavailable");
                return;
            }
            auto [med,p95]=stats(times);
            report(name," valid=",times.size(),"/",count," median_ms=",med," p95_ms=",p95);
        };
        summarize("vulkan_timestamp",gpuTimes);
        summarize("host_submit_and_fence_wait",hostTimes);
        if(reduced){
            summarize("downscale_gpu",down);
            summarize("engine_gpu",core);
            summarize("upscale_gpu",up);
        }
        report("Interpolation completed. Isolated diagnostic only. No game FPS or presentation measurement.");
    }
};
#include "fence_test.inl"
std::filesystem::path logPath(const char* name){
#ifdef _WIN32
    std::wstring exe(32768,L'\0');
    auto length=GetModuleFileNameW(nullptr,exe.data(),DWORD(exe.size()));
    require(length && length<exe.size(),"Cannot locate executable");
    exe.resize(length);
    return std::filesystem::path(exe).parent_path()/name;
#else
    return name;
#endif
}
void openLog(const char* name){
    auto path=logPath(name);activeLog=path;
    std::error_code ec;
    auto size=std::filesystem::file_size(path,ec);
    file.open(path,!ec&&size>logLimit?std::ios::trunc:std::ios::app);
    require(file.good(),"Use a writable folder for local logs");
}
#ifdef _WIN32
// GUI sessions are serialized by App. report() also runs on the UI thread.
void beginSessionLog(const std::filesystem::path& root){
    std::lock_guard guard(logMutex);
    sessionFolder=qw::archive::reserve(root);
    file.clear();
    file.open(sessionFolder/"qwfg.log",std::ios::binary);
    require(file.good(),"Cannot create session log under logs");
}
void endSessionLog(bool trace,bool saved){
    std::filesystem::path dir;
    {
        std::lock_guard guard(logMutex);
        dir.swap(sessionFolder);
        if(dir.empty())return;
        file.close();
        require(file.good()&&saved,"Log write failed. Check session folder under logs");
    }
    try{qw::archive::pack(dir,trace);}
    catch(...){throw std::runtime_error("ZIP incomplete. Check session folder under logs");}
}
#include "windows.inl"
#include "ui.inl"
#endif
} // namespace

int command(int argc,char** argv){
    try {
        if(argc==2 && argv[1]=="--help"sv){
            report(QWFG_VERSION_STR " | --list-adapters | --self-test | --warp-test | --benchmark [--adapter N] [--720p | --1080p] [--smoke] [--qw-test] [--software] [--reduced | --balanced | --adaptive]");
            return 0;
        }
        if(argc==2 && argv[1]=="--self-test"sv){selfTest();FenceReplay::run();return 0;}
#ifdef _WIN32
        if(argc==2 && argv[1]=="--ui-test"sv)return gui(true);
        if(argc==2 && argv[1]=="--warp-test"sv){warpTest(128,96);warpTest(258,194);return 0;}
#endif
        bool bench=argc>=2 && argv[1]=="--benchmark"sv;
        require(bench||(argc==2 && argv[1]=="--list-adapters"sv),"Unknown arguments");
        Options o=bench?parse(argc-1,argv+1):parse(argc,argv);
        require(!bench||!o.list,"Unexpected list flag");
        openLog("qwfg-benchmark.log");
        report(QWFG_VERSION_STR " offline | ",o.qwTest?"QW Vulkan":"ReallyZero 1.3.0 + cleanup barrier"," | unix_s=",
               std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        Bench test;
        test.open();
        if(test.select(o)){
            test.prepare(o);
            if(!o.qwTest)test.run(o.smoke);
            else {
                require(test.prepareQwEngine({},logPath("shaders")),"QW shader initialization");
                test.upload();
                auto a=test.frames[0].desc,b=test.frames[1].desc;
                a.sequence=1;b.sequence=2;
                Pixels previous;
                for(float phase:{0.25f,0.5f,0.75f}){
                    test.begin();
                    auto result=test.execute(a,b,test.out.desc,true,nullptr,nullptr,nullptr,false,nullptr,false,phase);
                    require(result.motion_reused==!previous.empty(),"Unexpected reuse");
                    auto image=test.readback();
                    require(image!=previous && image!=scene(test.w,test.h,test.offset(0),false)
                            && image!=scene(test.w,test.h,test.offset(1),false),"Duplicate QW output");
                    previous=std::move(image);
                }
                auto& engine=test.qwEngine;
                require(engine.motionEstPasses==1 && engine.motionReuseHits==2 &&
                        engine.synthesisPasses==3,"QW pair accounting");
                report("QW prepare=1 reuse=2 synthesis=3 distinct adjacent phases");
                require(!test.pair(1,2,2,true).motion_reused,"Stale pair");
                engine.invalidatePair();
                require(!test.pair(1,2,2,true).motion_reused,"Invalidated pair");
                engine.config.experimentalCameraWarp=true;
                require(test.pair(2,3,3,true).cam_warp_dispatched,"Camera dispatch");
                require(!test.pair(2,3,3,true).cam_warp_dispatched,"Duplicate camera dispatch");
                engine.config.experimentalCameraWarp=false;
                require(!test.pair(2,3,3,true).cam_warp_dispatched,"Disabled camera");
                // Exercise both resident paths after retiring the previous submission.
                for(bool qw : {false,true}){
                    test.useQwEngine=qw;
                    engine.invalidatePair();
                    test.begin();
                    test.transition(test.out.desc,test.outputLayout());
                    test.submit();
                    require(!test.pair(3,4,4,true).motion_reused,"Backend boundary");
                    require(!test.readback().empty(),"Backend output");
                }
                require(engine.resize(test.w+2,test.h+2) && !engine.pairPrepared,"Resize invalidation");
                report("QW stale pair, camera toggle, QW/Compat/QW and resize passed");
            }
        }
        require(file.good(),"Failed writing benchmark log");
        return 0;
    }catch(const std::filesystem::filesystem_error& e){report("ERROR file code=",e.code().value());return 1;}
    catch(const std::exception& e){report("ERROR ",e.what());return 1;}
}
#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
    try {
        int n=0;
        auto args=CommandLineToArgvW(GetCommandLineW(),&n);
        if(!args)return 1;
        std::vector<std::string> options;
        for(int i=0;i<n;++i)options.push_back(winrt::to_string(args[i]));
        LocalFree(args);
        if(n==1)return gui();
        std::vector<char*> pointers;
        for(auto& option:options)pointers.push_back(option.data());
        return command(n,pointers.data());
    }catch(...){return 1;}
}
#else
int main(int argc,char** argv){return command(argc,argv);}
#endif
