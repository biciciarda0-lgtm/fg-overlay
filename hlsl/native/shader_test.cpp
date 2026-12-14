// Offline regression harness only. WARP software D3D11, synthetic pixels;
// staging/readback below is deliberately NOT linked into the live engine DLL.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <stdexcept>
#include <cstdlib>
#include <string>
#include "compiled_shaders.h"
using Microsoft::WRL::ComPtr;
using Bytes=std::vector<uint8_t>;
void check(HRESULT hr,const char* where){
    if(FAILED(hr)){std::fprintf(stderr,"%s: HRESULT %08lx\n",where,static_cast<unsigned long>(hr));throw std::runtime_error(where);}
}
struct Texture{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    UINT w=0,h=0,bpp=0;
};
struct Params{UINT w,h,gw,gh,lw,lh,divisor,cached;};
using Shaders=std::array<ComPtr<ID3D11ComputeShader>,4>;
struct Result{
    std::array<Bytes,4> descriptors;
    Bytes raw,median,output;
};
struct Harness{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> constants;
    Harness(){
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0,actual{};
        check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,&level,1,D3D11_SDK_VERSION,&dev,&actual,&ctx),"WARP device");
        D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;s.MaxLOD=D3D11_FLOAT32_MAX;
        check(dev->CreateSamplerState(&s,&sampler),"sampler");
        D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(Params);d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        check(dev->CreateBuffer(&d,nullptr,&constants),"constants");
    }
    ComPtr<ID3D11ComputeShader> shader(const void* data,size_t len){
        ComPtr<ID3D11ComputeShader> s;
        check(dev->CreateComputeShader(data,len,nullptr,&s),"compute shader");return s;
    }
    Shaders optimized(){
        return {shader(shader_Census,sizeof(shader_Census)),shader(shader_Match,sizeof(shader_Match)),
                shader(shader_Median,sizeof(shader_Median)),shader(shader_Warp,sizeof(shader_Warp))};
    }
    Shaders reference(const wchar_t* path){
        Shaders shaders;
        const char* entries[]={"Census","Match","Median","Warp"};
        for(size_t i=0;i<shaders.size();++i){
            ComPtr<ID3DBlob> code,errors;
            HRESULT hr=D3DCompileFromFile(path,nullptr,nullptr,entries[i],"cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
            if(FAILED(hr)&&errors)std::fprintf(stderr,"%s\n",static_cast<const char*>(errors->GetBufferPointer()));
            check(hr,"reference compile");
            shaders[i]=shader(code->GetBufferPointer(),code->GetBufferSize());
        }
        return shaders;
    }
    Texture make(UINT w,UINT h,DXGI_FORMAT fmt,UINT bpp,bool writable,const Bytes* input=nullptr){
        Texture t;t.w=w;t.h=h;t.bpp=bpp;
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;d.Format=fmt;d.SampleDesc.Count=1;
        d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(writable?D3D11_BIND_UNORDERED_ACCESS:0);
        D3D11_SUBRESOURCE_DATA data{};if(input){data.pSysMem=input->data();data.SysMemPitch=w*bpp;}
        check(dev->CreateTexture2D(&d,input?&data:nullptr,&t.tex),"texture");
        check(dev->CreateShaderResourceView(t.tex.Get(),nullptr,&t.srv),"SRV");
        if(writable)check(dev->CreateUnorderedAccessView(t.tex.Get(),nullptr,&t.uav),"UAV");
        return t;
    }
    void pass(ID3D11ComputeShader* shader,UINT x,UINT y,const Params& p,ID3D11ShaderResourceView** srvs,ID3D11UnorderedAccessView** uavs){
        ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
        ID3D11Buffer* cb=constants.Get();ID3D11SamplerState* s=sampler.Get();
        ctx->CSSetShader(shader,nullptr,0);ctx->CSSetConstantBuffers(0,1,&cb);ctx->CSSetSamplers(0,1,&s);
        ctx->CSSetShaderResources(0,7,srvs);ctx->CSSetUnorderedAccessViews(0,4,uavs,nullptr);
        ctx->Dispatch((x+7)/8,(y+7)/8,1);
        ID3D11ShaderResourceView* noneS[7]={};ID3D11UnorderedAccessView* noneU[4]={};
        ctx->CSSetShaderResources(0,7,noneS);ctx->CSSetUnorderedAccessViews(0,4,noneU,nullptr);
        ctx->CSSetShader(nullptr,nullptr,0);
    }
    Bytes read(const Texture& t){
        D3D11_TEXTURE2D_DESC d{};t.tex->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stage;check(dev->CreateTexture2D(&d,nullptr,&stage),"test readback texture");
        ctx->CopyResource(stage.Get(),t.tex.Get());
        D3D11_MAPPED_SUBRESOURCE m{};check(ctx->Map(stage.Get(),0,D3D11_MAP_READ,0,&m),"test readback map");
        Bytes out(size_t(t.w)*t.h*t.bpp);
        for(UINT y=0;y<t.h;++y)std::memcpy(out.data()+size_t(y)*t.w*t.bpp,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,size_t(t.w)*t.bpp);
        ctx->Unmap(stage.Get(),0);return out;
    }
    Result run(const Shaders& sh,UINT w,UINT h,const Bytes& a,const Bytes& b){
        const auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,desc=DXGI_FORMAT_R32_UINT,mv=DXGI_FORMAT_R32G32B32A32_FLOAT;
        const UINT gw=(w+15)/16,gh=(h+15)/16,cw=(w+7)/8,ch=(h+7)/8,fw=(w+3)/4,fh=(h+3)/4;
        auto A=make(w,h,rgba,4,false,&a),B=make(w,h,rgba,4,false,&b);
        auto ca=make(cw,ch,desc,4,true),cb=make(cw,ch,desc,4,true);
        auto fa=make(fw,fh,desc,4,true),fb=make(fw,fh,desc,4,true);
        auto raw=make(gw,gh,mv,16,true),median=make(gw,gh,mv,16,true),output=make(w,h,rgba,4,true);
        for(UINT divisor:{8u,4u}){
            UINT lw=(w+divisor-1)/divisor,lh=(h+divisor-1)/divisor;
            auto& x=divisor==8?ca:fa;auto& y=divisor==8?cb:fb;
            Params p{w,h,gw,gh,lw,lh,divisor,0};
            ID3D11ShaderResourceView* srvs[7]={A.srv.Get(),B.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={x.uav.Get(),y.uav.Get()};
            pass(sh[0].Get(),lw,lh,p,srvs,uavs);
            // Exercise the normal cached-previous path too (slot u0 is null).
            p.cached=1;uavs[0]=nullptr;pass(sh[0].Get(),lw,lh,p,srvs,uavs);
        }
        Params p{w,h,gw,gh,0,0,0,0};
        {
            ID3D11ShaderResourceView* srvs[7]={nullptr,nullptr,ca.srv.Get(),cb.srv.Get(),fa.srv.Get(),fb.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,raw.uav.Get()};
            pass(sh[1].Get(),gw,gh,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,raw.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,median.uav.Get()};
            pass(sh[2].Get(),gw,gh,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[7]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,median.srv.Get()};
            ID3D11UnorderedAccessView* uavs[4]={nullptr,nullptr,nullptr,output.uav.Get()};
            pass(sh[3].Get(),w,h,p,srvs,uavs);
        }
        Result r;r.descriptors={read(ca),read(cb),read(fa),read(fb)};
        r.raw=read(raw);r.median=read(median);r.output=read(output);return r;
    }
};
// Deterministic textured image without external assets.
Bytes pattern(UINT w,UINT h){
    Bytes pixels(size_t(w)*h*4);
    for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
        const uint32_t k=(x/4u+1u)*73856093u^(y/4u+7u)*19349663u;
        auto i=(size_t(y)*w+x)*4;
        pixels[i]=uint8_t(k);pixels[i+1]=uint8_t(k>>8);pixels[i+2]=uint8_t(k>>16);pixels[i+3]=255;
    }
    return pixels;
}
Bytes shifted(const Bytes& a,UINT w,UINT h,int dx,int dy){
    Bytes b(a.size());
    for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
        int sx=std::clamp(int(x)-dx,0,int(w)-1),sy=std::clamp(int(y)-dy,0,int(h)-1);
        std::memcpy(b.data()+(size_t(y)*w+x)*4,a.data()+(size_t(sy)*w+sx)*4,4);
    }
    return b;
}
bool same_motion(const Bytes& a,const Bytes& b){
    if(a.size()!=b.size()||a.size()%sizeof(float)!=0)return false;
    for(size_t i=0;i<a.size();i+=sizeof(float)){
        float x,y;std::memcpy(&x,a.data()+i,sizeof(float));std::memcpy(&y,b.data()+i,sizeof(float));
        // Compare numeric values, so positive/negative zero do not differ.
        if(x!=y)return false;
    }
    return true;
}
int max_delta(const Bytes& a,const Bytes& b){
    if(a.size()!=b.size())return 256;
    int m=0;for(size_t i=0;i<a.size();++i)m=std::max(m,std::abs(int(a[i])-int(b[i])));return m;
}
int wmain(int argc,wchar_t** argv){
    if(argc!=2){std::fprintf(stderr,"usage: shader_test <reference.hlsl>\n");return 2;}
    try{
        Harness h;auto ref=h.reference(argv[1]),opt=h.optimized();
        struct Case{const char* name;UINT w,h;int dx,dy;bool cut;};
        Case cases[]={{"static-odd",97,71,0,0,false},{"translation",128,96,16,8,false},
                      {"negative-odd",131,91,-12,4,false},{"scene-cut",103,79,0,0,true}};
        for(const auto& c:cases){
            auto a=pattern(c.w,c.h),b=shifted(a,c.w,c.h,c.dx,c.dy);
            if(c.cut)for(size_t i=0;i<b.size();++i)if(i%4!=3)b[i]=255-b[i];
            auto r=h.run(ref,c.w,c.h,a,b),o=h.run(opt,c.w,c.h,a,b);
            const bool desc=r.descriptors==o.descriptors;
            const bool raw=same_motion(r.raw,o.raw),med=same_motion(r.median,o.median);
            const int delta=max_delta(r.output,o.output);
            const int static_delta=(!c.dx&&!c.dy&&!c.cut)?max_delta(a,o.output):0;
            std::printf("%s: descriptor=%d motion=%d median=%d max_rgba_delta=%d static_delta=%d\n",
                        c.name,int(desc),int(raw),int(med),delta,static_delta);
            if(!desc||!raw||!med||delta>1||static_delta>1)return 1;
        }
        std::puts("WARP shader regression cases passed; no physical GPU performance test.");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
