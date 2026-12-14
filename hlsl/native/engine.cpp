// WGC producer / same-adapter GPU-only consumer. No frame Map, staging or CPU pixels.
#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <new>
#include <cstring>
#include <cstdio>
#include "local_frame.h"
#include "gpu_timer.h"
#include "present_ticket.h"
#include "compiled_shaders.h"
using Microsoft::WRL::ComPtr;
#define API extern "C" __declspec(dllexport)
namespace {
void msg(char* out,int cap,const char* value){
    if(out&&cap>0){auto n=(std::min)(strlen(value),size_t(cap-1));memcpy(out,value,n);out[n]=0;}
}
bool foreground(HWND hwnd,DWORD pid){
    DWORD actual=0; HWND fg=GetForegroundWindow();
    return IsWindow(hwnd)&&GetWindowThreadProcessId(hwnd,&actual)&&actual==pid&&IsWindowVisible(hwnd)&&!IsIconic(hwnd)&&fg&&GetAncestor(fg,GA_ROOT)==hwnd;
}
struct Guard {
    ID3D11Multithread* lock;
    explicit Guard(ID3D11Multithread* m):lock(m){if(lock)lock->Enter();}
    ~Guard(){if(lock)lock->Leave();}
};
struct Producer{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Multithread> multi;
    std::array<lf::LocalRef,6> pool;
    UINT w=0,h=0;
    lf::GpuTimer timer;
    void* push(ID3D11Texture2D* source,ID3D11DeviceContext* supplied,UINT width,UINT height,double* gpu_ms){
        D3D11_TEXTURE2D_DESC d{};source->GetDesc(&d);
        if(d.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||d.SampleDesc.Count!=1||d.ArraySize!=1||
           !width||!height||width>d.Width||height>d.Height||width>3840||height>2160)return nullptr;
        ComPtr<ID3D11Device> dev;source->GetDevice(&dev);
        ComPtr<ID3D11DeviceContext> ctx;dev->GetImmediateContext(&ctx);
        if(!ctx||ctx.Get()!=supplied)return nullptr;
        if(dev.Get()!=device.Get()||w!=width||h!=height){
            for(auto& f:pool)f.reset();
            multi.Reset();if(FAILED(ctx.As(&multi)))return nullptr;
            multi->SetMultithreadProtected(TRUE);
            if(!multi->GetMultithreadProtected())return nullptr;
            device=dev;w=width;h=height;timer=lf::GpuTimer();
        }
        Guard guard(multi.Get());
        *gpu_ms=timer.poll(ctx.Get());
        for(auto& f:pool){
            if(!f)f=lf::create_local(dev.Get(),w,h);
            if(!f||f.use_count()!=1)continue;
            if(f->pending){
                HRESULT hr=ctx->GetData(f->copied.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if(hr==S_FALSE)continue;
                if(FAILED(hr)){f.reset();continue;}
                f->pending=false;
            }
            int q=timer.begin(dev.Get(),ctx.Get());
            D3D11_BOX box{0,0,0,w,h,1};
            ctx->CopySubresourceRegion(f->texture.Get(),0,0,0,0,source,0,&box);
            timer.end(ctx.Get(),q);ctx->End(f->copied.Get());f->pending=true;
            ctx->Flush(); // publish promptly; event limits outstanding capture copies
            return new(std::nothrow) lf::LocalRef(f);
        }
        return nullptr;
    }
};
// One auto-reset event for producer notifications, plus a high-resolution deadline timer.
// No busy spin or global timer-resolution change. Only the output thread waits.
struct Wake {
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    Wake(){if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);}
    ~Wake(){if(timer)CloseHandle(timer);if(event)CloseHandle(event);}
    void signal(){if(event)SetEvent(event);}
    void wait(UINT us){
        if(!event)return;
        if(!us){WaitForSingleObject(event,0);return;}
        us=(std::min)(us,20000u);
        LARGE_INTEGER due{};due.QuadPart=-10LL*us;
        if(timer&&SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)){
            HANDLE handles[]={event,timer};
            DWORD r=WaitForMultipleObjects(2,handles,FALSE,INFINITE);
            if(r==WAIT_OBJECT_0)CancelWaitableTimer(timer);
        }else WaitForSingleObject(event,(us+999)/1000);
    }
};
constexpr wchar_t CLASS_NAME[]=L"LarpFGHlslOverlay";
constexpr int HOTKEY=92;
LRESULT CALLBACK window_proc(HWND h,UINT m,WPARAM w,LPARAM l){
    if(m==WM_NCHITTEST)return HTTRANSPARENT;
    if(m==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(m==WM_ERASEBKGND)return 1;
    if(m==WM_CLOSE){PostQuitMessage(0);return 0;}
    return DefWindowProcW(h,m,w,l);
}
struct Tex{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    bool make(ID3D11Device* dev,UINT w,UINT h,DXGI_FORMAT fmt,bool write){
        *this=Tex();
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;d.Format=fmt;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(write?D3D11_BIND_UNORDERED_ACCESS:0);
        return SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&tex))&&
               SUCCEEDED(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv))&&
               (!write||SUCCEEDED(dev->CreateUnorderedAccessView(tex.Get(),nullptr,&uav)));
    }
};
struct Params{UINT w,h,gw,gh,lw,lh,divisor,reserved;};
struct Engine{
    HWND target=nullptr,window=nullptr;DWORD pid=0;bool hotkey=false,shown=false,seeded=false,computed=false,query_pending=false;
    UINT w=0,h=0,gw=0,gh=0; RECT position{};
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Multithread> multi;
    lf::LocalRef previous,current;
    bool cached=false,prior_valid=false,hud_valid=false,pair_hud=false;
    ComPtr<IDXGISwapChain1> swap;ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target_visual;ComPtr<IDCompositionVisual> visual;ComPtr<IDCompositionScaleTransform> scale;
    HANDLE latency=nullptr;
    Tex mid,coarseA,coarseB,fineA,fineB,raw,filtered,raw_conf,filtered_conf,scene_flag,global_hint,global_candidates,prior_flow,prior_conf,prior_scene,detail_motion,hud_current,hud_previous;
    ComPtr<ID3D11ComputeShader> census,global_predict,global_resolve,match,median,scene_gate,warp,detail,hud_age;
    ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Query> event;
    UINT64 pair_id=0;
    lf::GpuTimer flow_timer,warp_timer,present_timer;
    bool latency_granted=false;
    lf::PresentTicket present_ticket;
    ~Engine(){
        hide();
        if(ctx){Guard guard(multi.Get());ctx->Flush();}
        if(target_visual)target_visual->SetRoot(nullptr);
        if(composition)composition->Commit();
        if(latency)CloseHandle(latency);
        if(hotkey)UnregisterHotKey(window,HOTKEY);
        if(window)DestroyWindow(window);
    }
    void hide(){present_ticket.invalidate();if(shown){ShowWindow(window,SW_HIDE);shown=false;}}
    bool fit(){
        if(!scale)return false;
        float x=float((std::max)(1L,position.right-position.left))/float(w);
        float y=float((std::max)(1L,position.bottom-position.top))/float(h);
        return SUCCEEDED(scale->SetScaleX(x))&&SUCCEEDED(scale->SetScaleY(y))&&SUCCEEDED(composition->Commit());
    }
    int poll(){
        MSG m{};
        while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){
            if(m.message==WM_QUIT||(m.message==WM_HOTKEY&&m.wParam==HOTKEY)){hide();return -1;}
            TranslateMessage(&m);DispatchMessageW(&m);
        }
        DWORD actual=0;
        if(!IsWindow(target)||!GetWindowThreadProcessId(target,&actual)||actual!=pid){hide();return -1;}
        if(!foreground(target,pid)){hide();return 0;}
        RECT r{};
        if(FAILED(DwmGetWindowAttribute(target,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r)))&&!GetWindowRect(target,&r)){hide();return 0;}
        if(r.right<=r.left||r.bottom<=r.top){hide();return 0;}
        if(!EqualRect(&position,&r)){
            if(!SetWindowPos(window,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_NOOWNERZORDER))return -2;
            position=r;if(!fit())return -2;
        }
        return 1;
    }
    bool init(const lf::LocalFrame& f,HWND hwnd,DWORD owner,bool enable_fg,std::string& error){
        target=hwnd;pid=owner;w=f.width;h=f.height;
        f.texture->GetDevice(&dev);dev->GetImmediateContext(&ctx);
        ComPtr<IDXGIDevice> source_dxgi;ComPtr<IDXGIAdapter> adapter;
        if(FAILED(ctx.As(&multi))||!multi->GetMultithreadProtected()||
           FAILED(dev.As(&source_dxgi))||FAILED(source_dxgi->GetAdapter(&adapter))){
            error="WGC device/context unavailable";return false;
        }
        if(dev->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0){error="D3D feature level 11 required";return false;}
        if(enable_fg){
            if(FAILED(dev->CreateComputeShader(shader_Census,sizeof(shader_Census),nullptr,&census))||
               FAILED(dev->CreateComputeShader(shader_GlobalPredict,sizeof(shader_GlobalPredict),nullptr,&global_predict))||
               FAILED(dev->CreateComputeShader(shader_GlobalResolve,sizeof(shader_GlobalResolve),nullptr,&global_resolve))||
               FAILED(dev->CreateComputeShader(shader_Match,sizeof(shader_Match),nullptr,&match))||
               FAILED(dev->CreateComputeShader(shader_Median,sizeof(shader_Median),nullptr,&median))||
               FAILED(dev->CreateComputeShader(shader_SceneGate,sizeof(shader_SceneGate),nullptr,&scene_gate))||
               FAILED(dev->CreateComputeShader(shader_Warp,sizeof(shader_Warp),nullptr,&warp))||
               FAILED(dev->CreateComputeShader(shader_Detail,sizeof(shader_Detail),nullptr,&detail))||
               FAILED(dev->CreateComputeShader(shader_HudAge,sizeof(shader_HudAge),nullptr,&hud_age))){
                error="Precompiled compute shader creation failed";return false;
            }
            D3D11_BUFFER_DESC bd{};bd.ByteWidth=sizeof(Params);bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.ComparisonFunc=D3D11_COMPARISON_NEVER;sd.MaxLOD=D3D11_FLOAT32_MAX;
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            if(FAILED(dev->CreateBuffer(&bd,nullptr,&constants))||FAILED(dev->CreateSamplerState(&sd,&sampler))||FAILED(dev->CreateQuery(&q,&event))){
                error="Shader resources failed";return false;
            }
            if(!textures()){error="GPU texture allocation failed";return false;}
        }
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW wc{};wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=window_proc;wc.lpszClassName=CLASS_NAME;
        if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS){error="Window class failed";return false;}
        window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,
                               CLASS_NAME,L"LarpFG HLSL X2",WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,nullptr);
        if(!window||!SetLayeredWindowAttributes(window,0,255,LWA_ALPHA)){error="Overlay creation failed";return false;}
        if(!RegisterHotKey(window,HOTKEY,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,VK_F11)){error="Stop hotkey busy";return false;}
        hotkey=true;
        const bool excluded=SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE)!=FALSE;
        // Require composition; fail open rather than a CPU fallback.
        ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIFactory2> factory;
        if(FAILED(dev.As(&dxgi))||FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))){error="DXGI factory failed";return false;}
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=w;desc.Height=h;desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=3;desc.Scaling=DXGI_SCALING_STRETCH;
        desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        ComPtr<IDXGISwapChain2> chain2;
        if(FAILED(factory->CreateSwapChainForComposition(dev.Get(),&desc,nullptr,&swap))||
           FAILED(swap.As(&chain2))||FAILED(chain2->SetMaximumFrameLatency(1))||
           !(latency=chain2->GetFrameLatencyWaitableObject())||
           FAILED(DCompositionCreateDevice(dxgi.Get(),IID_PPV_ARGS(&composition)))||
           FAILED(composition->CreateTargetForHwnd(window,TRUE,&target_visual))||
           FAILED(composition->CreateVisual(&visual))||FAILED(composition->CreateScaleTransform(&scale))||
           FAILED(visual->SetContent(swap.Get()))||FAILED(visual->SetTransform(scale.Get()))||
           FAILED(target_visual->SetRoot(visual.Get()))||FAILED(composition->Commit())){
            error="DirectComposition / waitable swapchain failed";return false;
        }
        DXGI_ADAPTER_DESC ad{};adapter->GetDesc(&ad);
        char name[256]{};WideCharToMultiByte(CP_UTF8,0,ad.Description,-1,name,sizeof(name),nullptr,nullptr);
        error=std::string(name)+" | single WGC D3D11 device | overlay exclusion="+(excluded?"yes":"unavailable");
        return true;
    }
    bool textures(){
        gw=(w+15)/16;gh=(h+15)/16;
        UINT cw=(w+7)/8,ch=(h+7)/8,fw=(w+3)/4,fh=(h+3)/4;
        auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,descriptor=DXGI_FORMAT_R32_UINT,motion=DXGI_FORMAT_R32G32B32A32_FLOAT;
        return mid.make(dev.Get(),w,h,rgba,true)&&
        coarseA.make(dev.Get(),cw,ch,descriptor,true)&&coarseB.make(dev.Get(),cw,ch,descriptor,true)&&
        fineA.make(dev.Get(),fw,fh,descriptor,true)&&fineB.make(dev.Get(),fw,fh,descriptor,true)&&
        raw.make(dev.Get(),gw,gh,motion,true)&&filtered.make(dev.Get(),gw,gh,motion,true)&&
        raw_conf.make(dev.Get(),gw,gh,motion,true)&&filtered_conf.make(dev.Get(),gw,gh,motion,true)&&
        scene_flag.make(dev.Get(),1,1,descriptor,true)&&global_hint.make(dev.Get(),1,1,motion,true)&&global_candidates.make(dev.Get(),4,1,motion,true)&&
        prior_flow.make(dev.Get(),gw,gh,motion,true)&&prior_conf.make(dev.Get(),gw,gh,motion,true)&&
        prior_scene.make(dev.Get(),1,1,descriptor,true)&&detail_motion.make(dev.Get(),(w+7)/8,(h+7)/8,motion,true)&&
        hud_current.make(dev.Get(),(w+1)/2,(h+1)/2,descriptor,true)&&hud_previous.make(dev.Get(),(w+1)/2,(h+1)/2,descriptor,true);
    }
    void pass(ID3D11ComputeShader* shader,UINT x,UINT y,const Params& p,ID3D11ShaderResourceView* const* srvs,ID3D11UnorderedAccessView* const* uavs){
        ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0); // metadata only
        ID3D11Buffer* cb=constants.Get();ID3D11SamplerState* s=sampler.Get();
        ctx->CSSetShader(shader,nullptr,0);ctx->CSSetConstantBuffers(0,1,&cb);ctx->CSSetSamplers(0,1,&s);
        ctx->CSSetShaderResources(0,15,srvs);ctx->CSSetUnorderedAccessViews(0,7,uavs,nullptr);
        ctx->Dispatch((x+7)/8,(y+7)/8,1);
        ID3D11ShaderResourceView* noneS[15]={};ID3D11UnorderedAccessView* noneU[7]={};
        ctx->CSSetShaderResources(0,15,noneS);ctx->CSSetUnorderedAccessViews(0,7,noneU,nullptr);
        ctx->CSSetShader(nullptr,nullptr,0);
    }
    int ready(){
        if(!query_pending)return 1;
        HRESULT hr=ctx->GetData(event.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(hr==S_FALSE)return 0;
        if(FAILED(hr))return -2;
        query_pending=false;return 1;
    }
    int submit(const lf::LocalRef& f,UINT settings=0){
        const UINT tier=(std::min)(settings&255u,2u);const UINT debug=(settings>>8)&1u;
        ComPtr<ID3D11Device> source;f->texture->GetDevice(&source);
        if(source.Get()!=dev.Get()||f->width!=w||f->height!=h)return -3;
        Guard guard(multi.Get());
        if(computed)return -2;
        if(!seeded){previous=f;seeded=true;cached=false;return 1;}
        int r=ready();if(r<=0)return r==0?3:r;
        // Reserve a presentation slot before spending GPU time on a midpoint.
        int slot=acquire_slot();
        if(slot!=1)return slot;
        current=f;
        ++pair_id;
        int q=flow_timer.begin(dev.Get(),ctx.Get(),tier,pair_id);
        for(UINT divisor:{8u,4u}){
            UINT lw=(w+divisor-1)/divisor,lh=(h+divisor-1)/divisor;
            Params p{w,h,gw,gh,lw,lh,divisor,cached?1u:0u};
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={cached?nullptr:(divisor==8?coarseA.uav.Get():fineA.uav.Get()),divisor==8?coarseB.uav.Get():fineB.uav.Get()};
            pass(census.Get(),lw,lh,p,srvs,uavs);
        }
        const bool use_detail=tier<2u;
        pair_hud=tier==0u;
        const UINT flags=(prior_valid?1u:0u)|(hud_valid?2u:0u)|(use_detail?4u:0u)|(pair_hud?8u:0u);
        Params p{w,h,gw,gh,flags,debug,0,tier};
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,fineA.srv.Get(),fineB.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_candidates.uav.Get()};
            pass(global_predict.Get(),32,1,p,srvs,uavs); // four 64-lane workgroups
        }
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_candidates.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_hint.uav.Get()};
            pass(global_resolve.Get(),1,1,p,srvs,uavs); // GPU-only reduction
        }
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),coarseA.srv.Get(),coarseB.srv.Get(),fineA.srv.Get(),fineB.srv.Get(),nullptr,nullptr,nullptr,global_hint.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,raw.uav.Get(),nullptr,raw_conf.uav.Get()};
            pass(match.Get(),gw,gh,p,srvs,uavs);
        }
        flow_timer.end(ctx.Get(),q);
        q=warp_timer.begin(dev.Get(),ctx.Get(),tier,pair_id);
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,raw.srv.Get(),raw_conf.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,filtered.uav.Get(),nullptr,filtered_conf.uav.Get()};
            pass(median.Get(),gw,gh,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,coarseA.srv.Get(),coarseB.srv.Get(),nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,scene_flag.uav.Get()};
            pass(scene_gate.Get(),1,1,p,srvs,uavs); // one group; result remains GPU-only
        }
        if(use_detail){
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get(),scene_flag.srv.Get(),nullptr,
                prior_valid?prior_flow.srv.Get():nullptr,prior_valid?prior_conf.srv.Get():nullptr,prior_valid?prior_scene.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,detail_motion.uav.Get()};
            pass(detail.Get(),(w+7)/8,(h+7)/8,p,srvs,uavs);
        }
        if(pair_hud){
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,scene_flag.srv.Get(),
                nullptr,nullptr,nullptr,nullptr,nullptr,hud_valid?hud_previous.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,hud_current.uav.Get()};
            pass(hud_age.Get(),(w+1)/2,(h+1)/2,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get(),scene_flag.srv.Get(),
                nullptr,nullptr,nullptr,nullptr,use_detail?detail_motion.srv.Get():nullptr,pair_hud?hud_current.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,mid.uav.Get()};
            pass(warp.Get(),w,h,p,srvs,uavs);
        }
        warp_timer.end(ctx.Get(),q);
        ctx->End(event.Get());ctx->Flush();query_pending=true;computed=true;return 2;
    }
    void advance(){
        if(!computed)return;
        previous=std::move(current);std::swap(coarseA,coarseB);std::swap(fineA,fineB);
        // Handles can swap before the GPU completes: the immediate context
        // retains resources, and ready() gates the next pair's dispatch.
        std::swap(filtered,prior_flow);std::swap(filtered_conf,prior_conf);std::swap(scene_flag,prior_scene);
        prior_valid=true;
        if(pair_hud)std::swap(hud_current,hud_previous);
        hud_valid=pair_hud;cached=true;computed=false;
    }
    void clear_pair(){seeded=false;computed=false;cached=false;prior_valid=false;hud_valid=false;pair_hud=false;previous.reset();current.reset();}
    void reset(){hide();clear_pair();}
    // The explicit multithread lock protects only immediate-context commands.
    // DXGI/DComp calls (including Present) never run inside this outer lock.
    int acquire_slot(){
        if(!latency_granted){
            DWORD wait=WaitForSingleObject(latency,0);
            if(wait==WAIT_TIMEOUT)return 3;
            if(wait!=WAIT_OBJECT_0)return -2;
            latency_granted=true;
        }
        return 1;
    }
    int present_texture(ID3D11Texture2D* texture,uint64_t token,double* gpu_ms){
        if(!foreground(target,pid)){hide();return 0;}
        int slot=acquire_slot();
        if(slot!=1)return slot;
        // A failed nonblocking Present leaves the prepared back buffer in place.
        // Retry the same ticket without enqueuing another copy. A newer slot
        // always receives a different token, even when a capture texture is reused.
        if(present_ticket.needs_copy(token)){
            ComPtr<ID3D11Texture2D> back;
            if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back))))return -2;
            {
                Guard guard(multi.Get());
                *gpu_ms=present_timer.poll(ctx.Get());
                int q=present_timer.begin(dev.Get(),ctx.Get());
                ctx->CopyResource(back.Get(),texture);
                present_timer.end(ctx.Get(),q);
            }
            present_ticket.copied(token);
        }else{
            Guard guard(multi.Get());
            *gpu_ms=present_timer.poll(ctx.Get());
        }
        HRESULT hr=swap->Present(1,DXGI_PRESENT_DO_NOT_WAIT);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return 3;
        present_ticket.invalidate();
        latency_granted=false;
        if(hr==DXGI_STATUS_OCCLUDED){hide();return 0;}
        if(FAILED(hr))return -2;
        if(!shown){ShowWindow(window,SW_SHOWNOACTIVATE);shown=true;}
        return 1;
    }
    int draw_mid(uint64_t token,double* gpu_ms){
        if(!computed)return -2;
        {Guard guard(multi.Get());int r=ready();if(r<=0)return r==0?4:r;}
        return present_texture(mid.tex.Get(),token,gpu_ms);
    }
    int draw_real(const lf::LocalRef& frame,uint64_t token,double* gpu_ms){
        if(!frame||frame->width!=w||frame->height!=h)return -3;
        ComPtr<ID3D11Device> source;frame->texture->GetDevice(&source);
        if(source.Get()!=dev.Get())return -3;
        // The copy follows capture on the same immediate-context GPU queue.
        // A late compute event must not gate real-frame presentation.
        return present_texture(frame->texture.Get(),token,gpu_ms);
    }
};
}
API int lf_active(uintptr_t hwnd,uint32_t pid){return foreground(reinterpret_cast<HWND>(hwnd),pid)?1:0;}
API void* lf_producer_create(){return new(std::nothrow) Producer();}
API void lf_producer_destroy(void* p){delete static_cast<Producer*>(p);}
API void* lf_producer_push(void* p,void* texture,void* context,UINT w,UINT h,double* gpu_ms){
    if(!p||!texture||!context||!gpu_ms)return nullptr;
    try{return static_cast<Producer*>(p)->push(static_cast<ID3D11Texture2D*>(texture),static_cast<ID3D11DeviceContext*>(context),w,h,gpu_ms);}catch(...){return nullptr;}
}
API void lf_frame_release(void* f){delete static_cast<lf::LocalRef*>(f);}
API void* lf_engine_create(void* frame,uintptr_t hwnd,uint32_t pid,UINT enable_fg,char* info,int cap){
    if(!frame)return nullptr;
    try{
        auto e=std::make_unique<Engine>();std::string status;
        if(!e->init(**static_cast<lf::LocalRef*>(frame),reinterpret_cast<HWND>(hwnd),pid,enable_fg!=0,status)){msg(info,cap,status.c_str());return nullptr;}
        msg(info,cap,status.c_str());return e.release();
    }catch(...){msg(info,cap,"Native initialization exception");return nullptr;}
}
API int lf_engine_submit(void* e,void* frame){if(!e||!frame)return -2;return static_cast<Engine*>(e)->submit(*static_cast<lf::LocalRef*>(frame));}
API int lf_engine_submit_v020(void* e,void* frame,UINT tier){if(!e||!frame)return -2;return static_cast<Engine*>(e)->submit(*static_cast<lf::LocalRef*>(frame),tier);}
API int lf_engine_compatible(void* e,void* frame){
    if(!e||!frame)return 0;
    auto* p=static_cast<Engine*>(e);const auto& f=*static_cast<lf::LocalRef*>(frame);
    if(!f||f->width!=p->w||f->height!=p->h)return 0;
    ComPtr<ID3D11Device> source;f->texture->GetDevice(&source);
    return source.Get()==p->dev.Get()?1:0;
}
API int lf_engine_poll(void* e){return e?static_cast<Engine*>(e)->poll():-2;}
API int lf_engine_draw_mid(void* e,uint64_t token,double* gpu_ms){return e&&gpu_ms?static_cast<Engine*>(e)->draw_mid(token,gpu_ms):-2;}
API int lf_engine_draw_real(void* e,void* frame,uint64_t token,double* gpu_ms){return e&&frame&&gpu_ms?static_cast<Engine*>(e)->draw_real(*static_cast<lf::LocalRef*>(frame),token,gpu_ms):-2;}
API void lf_engine_clear_pair(void* e){if(e)static_cast<Engine*>(e)->clear_pair();}
API void* lf_wake_create(){auto* w=new(std::nothrow) Wake();if(w&&!w->event){delete w;return nullptr;}return w;}
API void lf_wake_signal(void* w){if(w)static_cast<Wake*>(w)->signal();}
API void lf_wake_wait(void* w,UINT us){if(w)static_cast<Wake*>(w)->wait(us);}
API void lf_wake_destroy(void* w){delete static_cast<Wake*>(w);}
API void lf_engine_advance(void* e){if(e)static_cast<Engine*>(e)->advance();}
API void lf_engine_reset(void* e){if(e)static_cast<Engine*>(e)->reset();}
API void lf_engine_metrics(void* e,double* flow,double* warp){
    if(e&&flow&&warp){auto* p=static_cast<Engine*>(e);Guard guard(p->multi.Get());*flow=p->flow_timer.poll(p->ctx.Get());*warp=p->warp_timer.poll(p->ctx.Get());}
}
API void lf_engine_metrics_fresh(void* e,double* flow,double* warp,uint64_t* flow_id,uint64_t* warp_id,UINT* sample_tier){
    if(e&&flow&&warp&&flow_id&&warp_id&&sample_tier){
        auto* p=static_cast<Engine*>(e);Guard guard(p->multi.Get());
        *flow=p->flow_timer.poll(p->ctx.Get());*warp=p->warp_timer.poll(p->ctx.Get());
        *flow_id=p->flow_timer.sample_sequence();*warp_id=p->warp_timer.sample_sequence();
        *sample_tier=p->flow_timer.sample_tag()==p->warp_timer.sample_tag()?p->flow_timer.sample_tag():~0u;
    }
}
API void lf_engine_destroy(void* e){delete static_cast<Engine*>(e);}
