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
#include "output_wait.h"
#include "compute_pipeline.h"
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
using lf::Wake;
using Clock=std::chrono::steady_clock;
// v026 FFI order in logging.rs. Each call starts with all entries unavailable.
// Repeated lock sections in one attempt contribute to that attempt's total.
enum Stage {
    CaptureWait,CaptureHold,CaptureSetup,CaptureCopy,CaptureFlush,CaptureGpu,
    SubmitWait,SubmitHold,ComputeFlush,PresentWait,PresentHold,GetBufferTime,
    PresentSetup,PresentCopy,PresentGpu,PresentCall,CreditCheck,QueryCheck,
    MetricsWait,MetricsHold,StageCount
};
void add_ms(double& dst,Clock::time_point start){
    dst=(std::max)(0.,dst)+std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
struct Timing {
    double& dst;
    Clock::time_point start=Clock::now();
    explicit Timing(double& value):dst(value){}
    ~Timing(){add_ms(dst,start);}
};
struct Guard {
    ID3D11Multithread* lock;
    double* times;
    Clock::time_point start;
    explicit Guard(ID3D11Multithread* m,double* t=nullptr):lock(m),times(t){
        if(times)start=Clock::now();
        if(lock)lock->Enter();
        if(times){add_ms(times[0],start);start=Clock::now();}
    }
    ~Guard(){if(lock)lock->Leave();if(times)add_ms(times[1],start);}
};
struct Producer{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Multithread> multi;
    std::array<lf::LocalRef,6> pool;
    UINT w=0,h=0;
    lf::GpuTimer timer;
    void* push(ID3D11Texture2D* source,ID3D11DeviceContext* supplied,UINT width,UINT height,double* gpu_ms,double* ms){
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
        for(auto& f:pool){
            // Device-only allocation and reference bookkeeping do not need
            // the immediate-context critical section. The pool is producer-owned.
            if(!f){Timing t(ms[CaptureSetup]);f=lf::create_local(dev.Get(),w,h);}
            if(!f||f.use_count()!=1)continue;
            {
                Guard guard(multi.Get(),ms+CaptureWait);
                if(f->pending){
                    Timing t(ms[QueryCheck]);
                    HRESULT hr=ctx->GetData(f->copied.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    if(hr==S_FALSE)continue;
                    if(FAILED(hr)){f.reset();continue;}
                    f->pending=false;
                }
                int q;
                {
                    Timing t(ms[CaptureSetup]);
                    auto before=timer.sequence();
                    *gpu_ms=timer.poll(ctx.Get());
                    if(timer.sequence()!=before)ms[CaptureGpu]=*gpu_ms;
                    q=timer.begin_after_poll(dev.Get(),ctx.Get());
                }
                D3D11_BOX box{0,0,0,w,h,1};
                {Timing t(ms[CaptureCopy]);ctx->CopySubresourceRegion(f->texture.Get(),0,0,0,0,source,0,&box);}
                timer.end(ctx.Get(),q);ctx->End(f->copied.Get());f->pending=true;
                {Timing t(ms[CaptureFlush]);ctx->Flush();} // publish copy and completion event
            }
            return new(std::nothrow) lf::LocalRef(f);
        }
        return nullptr;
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
struct Engine:lf::ComputePipeline{
    HWND target=nullptr,window=nullptr;DWORD pid=0;bool hotkey=false,shown=false,query_pending=false;
    RECT position{};
    ComPtr<ID3D11Multithread> multi;
    ComPtr<IDXGISwapChain1> swap;ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target_visual;ComPtr<IDCompositionVisual> visual;ComPtr<IDCompositionScaleTransform> scale;
    lf::OutputCredit credit;
    ComPtr<ID3D11Query> event;
    UINT64 pair_id=0;
    lf::GpuTimer present_timer;
    lf::PairTimer compute;
    lf::PresentTicket present_ticket;
    ~Engine(){
        hide();
        if(ctx){Guard guard(multi.Get());ctx->Flush();}
        if(target_visual)target_visual->SetRoot(nullptr);
        if(composition)composition->Commit();
        if(credit.handle)CloseHandle(credit.handle);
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
            if(!init_compute(error))return false;
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            if(FAILED(dev->CreateQuery(&q,&event))){error="Completion event failed";return false;}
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
           !(credit.handle=chain2->GetFrameLatencyWaitableObject())||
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
    int ready(double* ms){
        Timing t(ms[QueryCheck]);
        if(!query_pending)return 1;
        HRESULT hr=ctx->GetData(event.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(hr==S_FALSE)return 0;
        if(FAILED(hr))return -2;
        query_pending=false;return 1;
    }
    int submit(const lf::LocalRef& f,UINT settings,UINT slack_us,double* ms){
        lf::HostDeadline deadline(slack_us);
        const UINT tier=(std::min)(settings&255u,2u);const UINT debug=(settings>>8)&1u;
        ComPtr<ID3D11Device> source;f->texture->GetDevice(&source);
        if(source.Get()!=dev.Get()||f->width!=w||f->height!=h)return -3;
        if(computed)return -2;
        // Output-thread state only. A real fallback need not acquire the
        // WGC context lock to retain a reference to an already owned frame.
        if(!seeded){previous=f;seeded=true;cached=false;return 1;}
        // Admission is independent of transient DXGI readiness. Never queue
        // behind another compute pair, even after cancelling its output.
        Guard guard(multi.Get(),ms+SubmitWait);
        if(query_pending){
            int r=ready(ms);if(r<=0)return r==0?3:r;
        }
        if(deadline.expired())return 5;
        current=f;
        ++pair_id;
        compute.begin(dev.Get(),ctx.Get(),pair_id,tier);
        dispatch(tier,debug,compute);
        ctx->End(event.Get());
        {Timing t(ms[ComputeFlush]);ctx->Flush();}
        query_pending=true;return 2;
    }
    void reset(){
        hide();clear_pair();
        // Old measurements cannot become fresh after a focus/outage reset.
        // The separate compute completion event must still gate new work.
        if(compute.completed||compute.outstanding())compute=lf::PairTimer{};
    }
    // The explicit multithread lock protects only immediate-context commands.
    // DXGI/DComp calls (including Present) never run inside this outer lock.
    int present_texture(ID3D11Texture2D* texture,uint64_t token,double* gpu_ms,
                        lf::HostDeadline& deadline,bool midpoint,double* ms){
        if(!foreground(target,pid)){hide();return 0;}
        if(deadline.expired())return 5;
        if(!credit.held){
            Timing t(ms[CreditCheck]);
            int slot=credit.acquire();
            if(slot!=1)return slot;
        }
        // No query polling during a credit wait. Never gate real on compute.
        if(midpoint&&query_pending){
            Guard guard(multi.Get(),ms+PresentWait);
            int r=ready(ms);if(r<=0)return r==0?4:r;
        }
        // A failed nonblocking Present leaves the prepared back buffer in place.
        // Retry the same ticket without enqueuing another copy. A newer slot
        // always receives a different token, even when a capture texture is reused.
        if(present_ticket.needs_copy(token)){
            ComPtr<ID3D11Texture2D> back;
            {Timing t(ms[GetBufferTime]);if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back))))return -2;}
            {
                Guard guard(multi.Get(),ms+PresentWait);
                if(deadline.expired())return 5;
                int q;
                {
                    Timing t(ms[PresentSetup]);
                    auto before=present_timer.sequence();
                    *gpu_ms=present_timer.poll(ctx.Get());
                    if(before!=present_timer.sequence())ms[PresentGpu]=*gpu_ms;
                    q=present_timer.begin_after_poll(dev.Get(),ctx.Get());
                }
                {Timing t(ms[PresentCopy]);ctx->CopyResource(back.Get(),texture);}
                present_timer.end(ctx.Get(),q);
            }
            present_ticket.copied(token);
        }else{
            // Same prepared ticket. Poll again only on the next new copy.
            *gpu_ms=present_timer.latest();
        }
        if(!foreground(target,pid)){hide();return 0;}
        if(deadline.expired())return 5;
        HRESULT hr;
        {Timing t(ms[PresentCall]);hr=swap->Present(1,DXGI_PRESENT_DO_NOT_WAIT);}
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return 6;
        present_ticket.invalidate();
        credit.presented();
        if(hr==DXGI_STATUS_OCCLUDED){hide();return 0;}
        if(FAILED(hr))return -2;
        if(!shown){ShowWindow(window,SW_SHOWNOACTIVATE);shown=true;}
        return 1;
    }
    int draw_mid(uint64_t token,double* gpu_ms,UINT remaining_us,double* ms){
        lf::HostDeadline deadline(remaining_us);
        if(!computed)return -2;
        return present_texture(mid.tex.Get(),token,gpu_ms,deadline,true,ms);
    }
    int draw_real(const lf::LocalRef& frame,uint64_t token,double* gpu_ms,UINT remaining_us,double* ms){
        lf::HostDeadline deadline(remaining_us);
        if(!frame||frame->width!=w||frame->height!=h)return -3;
        ComPtr<ID3D11Device> source;frame->texture->GetDevice(&source);
        if(source.Get()!=dev.Get())return -3;
        // The copy follows capture on the same immediate-context GPU queue.
        // A late compute event must not gate real-frame presentation.
        return present_texture(frame->texture.Get(),token,gpu_ms,deadline,false,ms);
    }
};
}
API int lf_active(uintptr_t hwnd,uint32_t pid){return foreground(reinterpret_cast<HWND>(hwnd),pid)?1:0;}
API void* lf_producer_create(){return new(std::nothrow) Producer();}
API void lf_producer_destroy(void* p){delete static_cast<Producer*>(p);}
API UINT lf_stage_count_v026(){return StageCount;}
API void* lf_producer_push_v026(void* p,void* texture,void* context,UINT w,UINT h,double* gpu_ms,double* ms){
    if(!p||!texture||!context||!gpu_ms||!ms)return nullptr;
    try{return static_cast<Producer*>(p)->push(static_cast<ID3D11Texture2D*>(texture),static_cast<ID3D11DeviceContext*>(context),w,h,gpu_ms,ms);}catch(...){return nullptr;}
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
API int lf_engine_submit_v026(void* e,void* frame,UINT tier,UINT slack_us,double* ms){
    if(!e||!frame||!ms)return -2;
    return static_cast<Engine*>(e)->submit(*static_cast<lf::LocalRef*>(frame),tier,slack_us,ms);
}
API int lf_engine_compatible(void* e,void* frame){
    if(!e||!frame)return 0;
    auto* p=static_cast<Engine*>(e);const auto& f=*static_cast<lf::LocalRef*>(frame);
    if(!f||f->width!=p->w||f->height!=p->h)return 0;
    ComPtr<ID3D11Device> source;f->texture->GetDevice(&source);
    return source.Get()==p->dev.Get()?1:0;
}
API int lf_engine_poll(void* e){return e?static_cast<Engine*>(e)->poll():-2;}
API int lf_engine_draw_mid_v026(void* e,uint64_t token,double* gpu_ms,UINT us,double* ms){
    return e&&gpu_ms&&ms?static_cast<Engine*>(e)->draw_mid(token,gpu_ms,us,ms):-2;
}
API int lf_engine_draw_real_v026(void* e,void* frame,uint64_t token,double* gpu_ms,UINT us,double* ms){
    return e&&frame&&gpu_ms&&ms?static_cast<Engine*>(e)->draw_real(*static_cast<lf::LocalRef*>(frame),token,gpu_ms,us,ms):-2;
}
API void lf_engine_clear_pair(void* e){if(e)static_cast<Engine*>(e)->clear_pair();}
API void* lf_wake_create(){auto* w=new(std::nothrow) Wake();if(w&&!w->event){delete w;return nullptr;}return w;}
API void lf_wake_signal(void* w){if(w)static_cast<Wake*>(w)->signal();}
API int lf_wake_wait_v026(void* w,UINT us,void* engine){
    return w?static_cast<Wake*>(w)->wait(us,engine?&static_cast<Engine*>(engine)->credit:nullptr):-1;
}
API void lf_wake_destroy(void* w){delete static_cast<Wake*>(w);}
API void lf_engine_advance(void* e){if(e)static_cast<Engine*>(e)->advance();}
API void lf_engine_reset(void* e){if(e)static_cast<Engine*>(e)->reset();}
API void lf_engine_metrics_v026(void* e,double* ms,uint64_t* id,UINT* tier,double* timings){
    if(!e||!ms||!id||!tier||!timings)return;
    auto* p=static_cast<Engine*>(e);
    auto& sample=p->compute;
    if(sample.outstanding()){Guard guard(p->multi.Get(),timings+MetricsWait);sample.poll(p->ctx.Get());}
    std::copy_n(sample.ms,7,ms);
    *id=sample.completed;*tier=sample.profile;
}
API void lf_engine_destroy(void* e){delete static_cast<Engine*>(e);}
