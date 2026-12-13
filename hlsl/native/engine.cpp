// WGC producer / same-adapter GPU-only consumer. No frame Map, staging or CPU pixels.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <memory>
#include <new>
#include <cstring>
#include <cstdio>
#include "shared_frame.h"
#include "gpu_timer.h"
#include "shaders.h"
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
struct Producer{
    ComPtr<ID3D11Device> device;
    std::array<lf::SharedRef,5> pool;
    UINT w=0,h=0;
    lf::GpuTimer timer;
    void* push(ID3D11Texture2D* source,ID3D11DeviceContext* ctx,UINT width,UINT height,double* gpu_ms){
        D3D11_TEXTURE2D_DESC d{};source->GetDesc(&d);
        if(d.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||d.SampleDesc.Count!=1||d.ArraySize!=1||
           !width||!height||width>d.Width||height>d.Height||width>3840||height>2160)return nullptr;
        ComPtr<ID3D11Device> dev;source->GetDevice(&dev);
        if(dev.Get()!=device.Get()||w!=width||h!=height){
            for(auto& f:pool)f.reset();
            device=dev;w=width;h=height;timer=lf::GpuTimer();
        }
        *gpu_ms=timer.poll(ctx);
        for(auto& f:pool){
            if(!f)f=lf::create_shared(dev.Get(),w,h);
            if(!f||f.use_count()!=1)continue;
            HRESULT acquired=f->mutex->AcquireSync(f->published?1:0,0);
            if(acquired==WAIT_ABANDONED){f.reset();continue;}
            if(acquired!=S_OK)continue;
            int q=timer.begin(dev.Get(),ctx);
            D3D11_BOX box{0,0,0,w,h,1};
            ctx->CopySubresourceRegion(f->texture.Get(),0,0,0,0,source,0,&box);
            timer.end(ctx,q);ctx->Flush();
            if(f->mutex->ReleaseSync(1)!=S_OK){f.reset();return nullptr;}
            f->published=true;
            return new(std::nothrow) lf::SharedRef(f);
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
    ComPtr<IDXGISwapChain1> swap;ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target_visual;ComPtr<IDCompositionVisual> visual;ComPtr<IDCompositionScaleTransform> scale;
    HANDLE latency=nullptr;
    Tex previous,current,mid,coarseA,coarseB,fineA,fineB,raw,filtered;
    ComPtr<ID3D11ComputeShader> census,match,median,warp;
    ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Query> event;
    lf::GpuTimer flow_timer,warp_timer,present_timer;
    LUID luid{};
    ~Engine(){
        hide();
        if(ctx){ctx->ClearState();ctx->Flush();}
        if(target_visual)target_visual->SetRoot(nullptr);
        if(composition)composition->Commit();
        if(latency)CloseHandle(latency);
        if(hotkey)UnregisterHotKey(window,HOTKEY);
        if(window)DestroyWindow(window);
    }
    void hide(){if(shown){ShowWindow(window,SW_HIDE);shown=false;}}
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
    bool init(const lf::SharedFrame& f,HWND hwnd,DWORD owner,std::string& error){
        target=hwnd;pid=owner;w=f.width;h=f.height;luid=f.luid;
        ComPtr<ID3D11Device> capture;f.texture->GetDevice(&capture);
        ComPtr<IDXGIDevice> source_dxgi;ComPtr<IDXGIAdapter> adapter;
        if(FAILED(capture.As(&source_dxgi))||FAILED(source_dxgi->GetAdapter(&adapter))||
           FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx))){
            error="Same-adapter D3D11 creation failed";return false;
        }
        if(dev->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0){error="D3D feature level 11 required";return false;}
        const char* entries[]={"Census","Match","Median","Warp"};
        ComPtr<ID3D11ComputeShader>* shaders[]={&census,&match,&median,&warp};
        for(int i=0;i<4;++i){
            ComPtr<ID3DBlob> code;
            if(FAILED(compile_flow(entries[i],code,error))||FAILED(dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,shaders[i]->ReleaseAndGetAddressOf()))){
                error=std::string(entries[i])+": "+error;return false;
            }
        }
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=sizeof(Params);bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc=D3D11_COMPARISON_NEVER;sd.MaxLOD=D3D11_FLOAT32_MAX;
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
        if(FAILED(dev->CreateBuffer(&bd,nullptr,&constants))||FAILED(dev->CreateSamplerState(&sd,&sampler))||FAILED(dev->CreateQuery(&q,&event))){
            error="Shader resources failed";return false;
        }
        if(!textures()){error="GPU texture allocation failed";return false;}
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
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;desc.Scaling=DXGI_SCALING_STRETCH;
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
        error=std::string(name)+" | DX11 HLSL | overlay exclusion="+(excluded?"yes":"unavailable");
        return true;
    }
    bool textures(){
        gw=(w+15)/16;gh=(h+15)/16;
        UINT cw=(w+7)/8,ch=(h+7)/8,fw=(w+3)/4,fh=(h+3)/4;
        auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,descriptor=DXGI_FORMAT_R32_UINT,motion=DXGI_FORMAT_R32G32B32A32_FLOAT;
        return previous.make(dev.Get(),w,h,rgba,false)&&current.make(dev.Get(),w,h,rgba,false)&&mid.make(dev.Get(),w,h,rgba,true)&&
        coarseA.make(dev.Get(),cw,ch,descriptor,true)&&coarseB.make(dev.Get(),cw,ch,descriptor,true)&&
        fineA.make(dev.Get(),fw,fh,descriptor,true)&&fineB.make(dev.Get(),fw,fh,descriptor,true)&&
        raw.make(dev.Get(),gw,gh,motion,true)&&filtered.make(dev.Get(),gw,gh,motion,true);
    }
    void pass(ID3D11ComputeShader* shader,UINT x,UINT y,const Params& p,ID3D11ShaderResourceView* const* srvs,ID3D11UnorderedAccessView* const* uavs){
        ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0); // metadata only
        ID3D11Buffer* cb=constants.Get();ID3D11SamplerState* s=sampler.Get();
        ctx->CSSetShader(shader,nullptr,0);ctx->CSSetConstantBuffers(0,1,&cb);ctx->CSSetSamplers(0,1,&s);
        ctx->CSSetShaderResources(0,7,srvs);ctx->CSSetUnorderedAccessViews(0,4,uavs,nullptr);
        ctx->Dispatch((x+7)/8,(y+7)/8,1);
        ID3D11ShaderResourceView* noneS[7]={};ID3D11UnorderedAccessView* noneU[4]={};
        ctx->CSSetShaderResources(0,7,noneS);ctx->CSSetUnorderedAccessViews(0,4,noneU,nullptr);
        ctx->CSSetShader(nullptr,nullptr,0);
    }
    int ready(){
        if(!query_pending)return 1;
        HRESULT hr=ctx->GetData(event.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(hr==S_FALSE)return 0;
        if(FAILED(hr))return -2;
        query_pending=false;return 1;
    }
    int submit(const lf::SharedFrame& f){
        if(f.luid.LowPart!=luid.LowPart||f.luid.HighPart!=luid.HighPart||f.width!=w||f.height!=h)return -3;
        int r=ready();if(r<=0)return r==0?3:r;
        if(computed)return -2;
        ComPtr<ID3D11Texture2D> source;ComPtr<IDXGIKeyedMutex> mutex;
        if(FAILED(dev->OpenSharedResource(f.handle,IID_PPV_ARGS(&source)))||FAILED(source.As(&mutex)))return -2;
        HRESULT acquired=mutex->AcquireSync(1,0);
        if(acquired==WAIT_TIMEOUT)return 3;
        if(acquired!=S_OK)return -2;
        ctx->CopyResource(current.tex.Get(),source.Get());
        ctx->Flush();
        if(mutex->ReleaseSync(1)!=S_OK)return -2;
        if(!seeded){std::swap(previous,current);seeded=true;return 1;}
        int q=flow_timer.begin(dev.Get(),ctx.Get());
        for(UINT divisor:{8u,4u}){
            UINT lw=(w+divisor-1)/divisor,lh=(h+divisor-1)/divisor;
            Params p{w,h,gw,gh,lw,lh,divisor,0};
            ID3D11ShaderResourceView* srvs[7]={previous.srv.Get(),current.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={divisor==8?coarseA.uav.Get():fineA.uav.Get(),divisor==8?coarseB.uav.Get():fineB.uav.Get()};
            pass(census.Get(),lw,lh,p,srvs,uavs);
        }
        Params p{w,h,gw,gh,0,0,0,0};
        {
            ID3D11ShaderResourceView* srvs[7]={nullptr,nullptr,coarseA.srv.Get(),coarseB.srv.Get(),fineA.srv.Get(),fineB.srv.Get(),nullptr};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,raw.uav.Get(),nullptr};
            pass(match.Get(),gw,gh,p,srvs,uavs);
        }
        flow_timer.end(ctx.Get(),q);
        q=warp_timer.begin(dev.Get(),ctx.Get());
        {
            ID3D11ShaderResourceView* srvs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,raw.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,filtered.uav.Get(),nullptr};
            pass(median.Get(),gw,gh,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[7]={previous.srv.Get(),current.srv.Get(),nullptr,nullptr,nullptr,nullptr,filtered.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,nullptr,mid.uav.Get()};
            pass(warp.Get(),w,h,p,srvs,uavs);
        }
        warp_timer.end(ctx.Get(),q);
        ctx->End(event.Get());ctx->Flush();query_pending=true;computed=true;return 2;
    }
    void advance(){if(computed){std::swap(previous,current);computed=false;}}
    void reset(){hide();seeded=false;computed=false;}
    int draw(int step,double* gpu_ms){
        int active=poll();if(active<=0)return active;
        if(!computed)return -2;
        int r=ready();if(r<=0)return r==0?3:r;
        DWORD wait=WaitForSingleObject(latency,0);
        if(wait==WAIT_TIMEOUT)return 3;
        if(wait!=WAIT_OBJECT_0)return -2;
        ComPtr<ID3D11Texture2D> back;
        if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back))))return -2;
        *gpu_ms=present_timer.poll(ctx.Get());
        int q=present_timer.begin(dev.Get(),ctx.Get());
        ctx->CopyResource(back.Get(),step==0?previous.tex.Get():step==1?mid.tex.Get():current.tex.Get());
        present_timer.end(ctx.Get(),q);back.Reset();
        HRESULT hr=swap->Present(1,DXGI_PRESENT_DO_NOT_WAIT);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return 3;
        if(hr==DXGI_STATUS_OCCLUDED){hide();return 0;}
        if(FAILED(hr))return -2;
        if(!shown){ShowWindow(window,SW_SHOWNOACTIVATE);shown=true;}
        return 1;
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
API void lf_frame_release(void* f){delete static_cast<lf::SharedRef*>(f);}
API void* lf_engine_create(void* frame,uintptr_t hwnd,uint32_t pid,char* info,int cap){
    if(!frame)return nullptr;
    try{
        auto e=std::make_unique<Engine>();std::string status;
        if(!e->init(**static_cast<lf::SharedRef*>(frame),reinterpret_cast<HWND>(hwnd),pid,status)){msg(info,cap,status.c_str());return nullptr;}
        msg(info,cap,status.c_str());return e.release();
    }catch(...){msg(info,cap,"Native initialization exception");return nullptr;}
}
API int lf_engine_submit(void* e,void* frame){if(!e||!frame)return -2;return static_cast<Engine*>(e)->submit(**static_cast<lf::SharedRef*>(frame));}
API int lf_engine_poll(void* e){return e?static_cast<Engine*>(e)->poll():-2;}
API int lf_engine_draw(void* e,int step,double* gpu_ms){return e&&gpu_ms&&step>=0&&step<=2?static_cast<Engine*>(e)->draw(step,gpu_ms):-2;}
API void lf_engine_advance(void* e){if(e)static_cast<Engine*>(e)->advance();}
API void lf_engine_reset(void* e){if(e)static_cast<Engine*>(e)->reset();}
API void lf_engine_metrics(void* e,double* flow,double* warp){
    if(e&&flow&&warp){auto* p=static_cast<Engine*>(e);*flow=p->flow_timer.poll(p->ctx.Get());*warp=p->warp_timer.poll(p->ctx.Get());}
}
API void lf_engine_destroy(void* e){delete static_cast<Engine*>(e);}
