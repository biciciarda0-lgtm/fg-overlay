// Capture-side D3D11 resize and nonblocking staging ring.
// Operates only on the capture callback's own device/context; no game injection.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <new>
#include <cstdlib>
#include "shared_frame.h"
#include "gpu_timer.h"
using Microsoft::WRL::ComPtr;
#define API extern "C" __declspec(dllexport)
namespace {
const char shader_source[] = R"(
Texture2D<float4> src : register(t0);
RWTexture2D<float4> dst : register(u0);
SamplerState linear_clamp : register(s0);
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h; dst.GetDimensions(w,h);
    if (id.x >= w || id.y >= h) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(w,h);
    dst[id.xy] = float4(src.SampleLevel(linear_clamp,uv,0).rgb,1.0);
}
)";
struct Slot { ComPtr<ID3D11Texture2D> tex; uint64_t token=0; bool pending=false; lf::SharedRef gpu; };
struct Reader {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Texture2D> input, resized;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    std::array<Slot,3> slots;
    std::array<lf::SharedRef,8> pool;
    lf::GpuTimer timer;
    bool sharing=true;
    UINT sw=0,sh=0,w=0,h=0;
    bool scaled=false;
    void reset(){ for(auto& s:slots) {s.pending=false;s.gpu.reset();} }
    bool setup(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& src, UINT dw, UINT dh) {
        if (device.Get()==dev && sw==src.Width && sh==src.Height && w==dw && h==dh) return true;
        reset(); for(auto& s:slots) s.tex.Reset();
        for(auto& f:pool) f.reset(); timer=lf::GpuTimer();
        sharing=std::getenv("LARPFG_DISABLE_SHARED_ORIGINALS")==nullptr;
        shader.Reset(); sampler.Reset(); input.Reset(); resized.Reset(); srv.Reset(); uav.Reset();
        device=dev; sw=0;sh=0;w=0;h=0;
        if (src.Format!=DXGI_FORMAT_R8G8B8A8_UNORM || src.SampleDesc.Count!=1 || src.ArraySize!=1 || src.MipLevels!=1) return false;
        scaled = src.Width!=dw || src.Height!=dh;
        D3D11_TEXTURE2D_DESC d{};
        d.Width=dw; d.Height=dh; d.MipLevels=1; d.ArraySize=1;
        d.Format=DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count=1;
        d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        for(auto& s:slots) if(FAILED(dev->CreateTexture2D(&d,nullptr,&s.tex))) return false;
        if(scaled) {
            ComPtr<ID3DBlob> code, errors;
            if(FAILED(D3DCompile(shader_source,sizeof(shader_source)-1,nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors))) return false;
            if(FAILED(dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader))) return false;
            D3D11_SAMPLER_DESC sd{};
            sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD=D3D11_FLOAT32_MAX; sd.ComparisonFunc=D3D11_COMPARISON_NEVER;
            if(FAILED(dev->CreateSamplerState(&sd,&sampler))) return false;
            d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
            if(FAILED(dev->CreateTexture2D(&d,nullptr,&resized)) || FAILED(dev->CreateUnorderedAccessView(resized.Get(),nullptr,&uav))) return false;
            d.Width=src.Width; d.Height=src.Height;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            if(FAILED(dev->CreateTexture2D(&d,nullptr,&input)) || FAILED(dev->CreateShaderResourceView(input.Get(),nullptr,&srv))) return false;
        }
        sw=src.Width; sh=src.Height; w=dw; h=dh; return true;
    }
    int read(ID3D11DeviceContext* ctx,uint8_t* out,uint64_t* token,void** gpu) {
        // Try the newest completed copy first; never block the capture callback.
        bool tried[3]={false,false,false};
        for(int attempt=0;attempt<3;++attempt) {
            int idx=-1;
            for(int i=0;i<3;++i) if(!tried[i] && slots[i].pending && (idx<0 || slots[i].token>slots[idx].token)) idx=i;
            if(idx<0) return 0;
            tried[idx]=true; auto& s=slots[idx];
            D3D11_MAPPED_SUBRESOURCE m{};
            HRESULT hr=ctx->Map(s.tex.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
            if(hr==DXGI_ERROR_WAS_STILL_DRAWING) continue;
            if(FAILED(hr)) return -2;
            if(!m.pData || m.RowPitch<w*4) { ctx->Unmap(s.tex.Get(),0); return -2; }
            for(UINT y=0;y<h;++y) std::memcpy(out+size_t(y)*w*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,w*4);
            ctx->Unmap(s.tex.Get(),0);
            *token=s.token;
            if(s.gpu) *gpu=new(std::nothrow) lf::SharedRef(s.gpu);
            // Command ordering makes it safe to reuse older slots even if their
            // copies were still queued: the next copy executes after the old one.
            for(auto& old:slots) if(old.pending && old.token<=*token) {old.pending=false;old.gpu.reset();}
            return 1;
        }
        return 0;
    }
    void submit(ID3D11DeviceContext* ctx,ID3D11Texture2D* texture,uint64_t token) {
        Slot* free=nullptr; for(auto& s:slots) if(!s.pending) { free=&s; break; }
        if(!free) return;
        const int q=timer.begin(device.Get(),ctx);
        if(scaled) {
            ctx->CopyResource(input.Get(),texture);
            ID3D11ShaderResourceView* v=srv.Get();
            ID3D11UnorderedAccessView* u=uav.Get();
            ID3D11SamplerState* a=sampler.Get();
            ctx->CSSetShader(shader.Get(),nullptr,0);
            ctx->CSSetShaderResources(0,1,&v);
            ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);
            ctx->CSSetSamplers(0,1,&a);
            ctx->Dispatch((w+7)/8,(h+7)/8,1);
            v=nullptr;u=nullptr;a=nullptr;
            ctx->CSSetShaderResources(0,1,&v);
            ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);
            ctx->CSSetSamplers(0,1,&a);
            ctx->CSSetShader(nullptr,nullptr,0);
            ctx->CopyResource(free->tex.Get(),resized.Get());
        } else ctx->CopyResource(free->tex.Get(),texture);
        // Only original-frame presentation uses the shared GPU texture.
        // RIFE still needs the staging pixels; do not label this end-to-end zero-copy.
        free->gpu.reset();
        if(sharing) {
            for(auto& f:pool) {
                if(!f) {
                    f=lf::create_shared(device.Get(),w,h);
                    if(!f) { sharing=false; break; }
                }
                if(f.use_count()!=1) continue;
                if(f->mutex->AcquireSync(f->published?1:0,0)!=S_OK) continue;
                ctx->CopyResource(f->texture.Get(),scaled?resized.Get():texture);
                ctx->Flush();
                if(f->mutex->ReleaseSync(1)==S_OK) {f->published=true;free->gpu=f;}
                else {f.reset();sharing=false;}
                break;
            }
        }
        timer.end(ctx,q);
        free->token=token; free->pending=true;
        ctx->Flush();
    }
};
}
API void* lf_capture_create(){return new(std::nothrow) Reader();}
API void lf_capture_destroy(void* p){delete static_cast<Reader*>(p);}
API void lf_capture_reset(void* p){if(p)static_cast<Reader*>(p)->reset();}
API int lf_capture_read(void* p,void* texture_ptr,void* context_ptr,UINT w,UINT h,
                       uint64_t token,uint8_t* out,size_t bytes,uint64_t* captured,void** gpu,double* gpu_ms) {
    if(!p||!texture_ptr||!context_ptr||!out||!captured||!gpu||!gpu_ms||!w||!h||w>1920||h>1080||bytes!=size_t(w)*h*4) return -1;
    auto* texture=static_cast<ID3D11Texture2D*>(texture_ptr);
    auto* ctx=static_cast<ID3D11DeviceContext*>(context_ptr);
    ComPtr<ID3D11Device> dev; texture->GetDevice(&dev);
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    auto* r=static_cast<Reader*>(p);
    if(!dev || !r->setup(dev.Get(),desc,w,h)) return -1;
    *gpu=nullptr; *gpu_ms=r->timer.poll(ctx);
    int ready=r->read(ctx,out,captured,gpu);
    if(ready<0) return ready;
    r->submit(ctx,texture,token);
    if(ready==0) ready=r->read(ctx,out,captured,gpu);
    if(ready==1) for(size_t i=3;i<bytes;i+=4) out[i]=255;
    return ready;
}

API void lf_gpu_frame_release(void* p){delete static_cast<lf::SharedRef*>(p);}
