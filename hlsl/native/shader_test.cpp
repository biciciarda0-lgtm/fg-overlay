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
#include <cmath>
#include <string>
#include <utility>
#include "compiled_shaders.h"
#include "present_ticket.h"
#include "output_wait.h"
#include "compute_pipeline.h"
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
using Shaders=std::array<ComPtr<ID3D11ComputeShader>,9>;
struct Result{
    std::array<Bytes,4> descriptors;
    Bytes raw,median,output,confidence;
    uint32_t scene=0;
    float hint[4]={};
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
        return {shader(shader_Census,sizeof(shader_Census)),shader(shader_GlobalPredict,sizeof(shader_GlobalPredict)),shader(shader_Match,sizeof(shader_Match)),
                shader(shader_Median,sizeof(shader_Median)),shader(shader_SceneGate,sizeof(shader_SceneGate)),shader(shader_Warp,sizeof(shader_Warp)),shader(shader_GlobalResolve,sizeof(shader_GlobalResolve)),shader(shader_Detail,sizeof(shader_Detail)),shader(shader_HudAge,sizeof(shader_HudAge))};
    }
    Shaders reference(const wchar_t* path,bool global,bool parallel=false,bool temporal=false){
        Shaders shaders;
        const char* entries[]={"Census","GlobalPredict","Match","Median","SceneGate","Warp","GlobalResolve","Detail","HudAge"};
        for(size_t i=0;i<(temporal?9u:parallel?7u:6u);++i){
            if(i==1&&!global)continue;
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
        ctx->CSSetShaderResources(0,15,srvs);ctx->CSSetUnorderedAccessViews(0,7,uavs,nullptr);
        ctx->Dispatch((x+7)/8,(y+7)/8,1);
        ID3D11ShaderResourceView* noneS[15]={};ID3D11UnorderedAccessView* noneU[7]={};
        ctx->CSSetShaderResources(0,15,noneS);ctx->CSSetUnorderedAccessViews(0,7,noneU,nullptr);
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
    // Run the exact overlay/benchmark dispatch against the independent
    // per-pass bindings below. Only the offline harness reads this texture.
    Bytes shared_output(UINT w,UINT h,const Bytes& a,const Bytes& b,UINT tier){
        lf::ComputePipeline pipe;
        pipe.w=w;pipe.h=h;pipe.dev=dev;pipe.ctx=ctx;
        std::string error;
        if(!pipe.init_compute(error))throw std::runtime_error(error);
        auto input=[&](const Bytes& bytes){
            auto f=lf::create_local(dev.Get(),w,h);
            if(!f)throw std::runtime_error("shared input");
            ctx->UpdateSubresource(f->texture.Get(),0,nullptr,bytes.data(),w*4,0);
            return f;
        };
        pipe.previous=input(a);pipe.current=input(b);
        lf::PairTimer unused;
        pipe.dispatch(tier,0,unused);
        Texture t;t.tex=pipe.mid.tex;t.w=w;t.h=h;t.bpp=4;
        return read(t);
    }
    // Isolate Warp from flow estimation with a controlled, discontinuous
    // motion grid. This tests the actual compiled HLSL, not a CPU reimplementation.
    Bytes warp_only(const Shaders& sh,UINT w,UINT h,const Bytes& a,const Bytes& b,
                    const Bytes& vectors,const Bytes& confidence,UINT tier,const Bytes* previousVectors=nullptr,
                    const Bytes* previousConfidence=nullptr,bool priorCut=false,Bytes* detailRead=nullptr){
        const UINT gw=(w+15)/16,gh=(h+15)/16;
        const auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,mv=DXGI_FORMAT_R32G32B32A32_FLOAT;
        Bytes clearFlag(4,0);
        auto A=make(w,h,rgba,4,false,&a),B=make(w,h,rgba,4,false,&b);
        auto motion=make(gw,gh,mv,16,false,&vectors),conf=make(gw,gh,mv,16,false,&confidence);
        auto flag=make(1,1,DXGI_FORMAT_R32_UINT,4,false,&clearFlag),out=make(w,h,rgba,4,true);
        Params p{w,h,gw,gh,0,0,0,tier};
        auto detail=make((w+7)/8,(h+7)/8,mv,16,true);
        if(sh[7]&&previousVectors&&previousConfidence){
            Bytes priorFlag(4,0);priorFlag[0]=priorCut?1:0;
            auto prior=make(gw,gh,mv,16,false,previousVectors),priorConf=make(gw,gh,mv,16,false,previousConfidence);
            auto prevScene=make(1,1,DXGI_FORMAT_R32_UINT,4,false,&priorFlag);
            p.lw=1|4;
            ID3D11ShaderResourceView* detailS[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,motion.srv.Get(),conf.srv.Get(),flag.srv.Get(),nullptr,prior.srv.Get(),priorConf.srv.Get(),prevScene.srv.Get()};
            ID3D11UnorderedAccessView* detailU[7]={nullptr,nullptr,detail.uav.Get()};
            pass(sh[7].Get(),(w+7)/8,(h+7)/8,p,detailS,detailU);
            if(detailRead)*detailRead=read(detail);
        }
        ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,motion.srv.Get(),conf.srv.Get(),flag.srv.Get(),nullptr,nullptr,nullptr,nullptr,p.lw?detail.srv.Get():nullptr};
        ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,out.uav.Get()};
        pass(sh[5].Get(),w,h,p,srvs,uavs);
        return read(out);
    }
    Bytes hud_age(const Shaders& sh,UINT w,UINT h,const Bytes& a,const Bytes& b,const Bytes* prior,bool cut){
        UINT qw=(w+1)/2,qh=(h+1)/2;
        const auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,ui=DXGI_FORMAT_R32_UINT;
        Bytes scene(4,0);scene[0]=cut?1:0;
        auto A=make(w,h,rgba,4,false,&a),B=make(w,h,rgba,4,false,&b);
        auto flag=make(1,1,ui,4,false,&scene),old=make(qw,qh,ui,4,false,prior),out=make(qw,qh,ui,4,true);
        Params p{w,h,(w+15)/16,(h+15)/16,prior?2u:0u,0,0,0};
        ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,flag.srv.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,prior?old.srv.Get():nullptr};
        ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,out.uav.Get()};
        pass(sh[8].Get(),qw,qh,p,srvs,uavs);return read(out);
    }
    Result run(const Shaders& sh,UINT w,UINT h,const Bytes& a,const Bytes& b,UINT tier=0){
        const auto rgba=DXGI_FORMAT_R8G8B8A8_UNORM,desc=DXGI_FORMAT_R32_UINT,mv=DXGI_FORMAT_R32G32B32A32_FLOAT;
        const UINT gw=(w+15)/16,gh=(h+15)/16,cw=(w+7)/8,ch=(h+7)/8,fw=(w+3)/4,fh=(h+3)/4;
        auto A=make(w,h,rgba,4,false,&a),B=make(w,h,rgba,4,false,&b);
        auto ca=make(cw,ch,desc,4,true),cb=make(cw,ch,desc,4,true);
        auto fa=make(fw,fh,desc,4,true),fb=make(fw,fh,desc,4,true);
        auto raw=make(gw,gh,mv,16,true),median=make(gw,gh,mv,16,true),output=make(w,h,rgba,4,true);
        auto raw_conf=make(gw,gh,mv,16,true),filtered_conf=make(gw,gh,mv,16,true),flag=make(1,1,desc,4,true);
        auto global=make(1,1,mv,16,true);
        auto candidates=make(4,1,mv,16,true);
        const bool quality=true,has_global=sh[1].Get()!=nullptr;
        for(UINT divisor:{8u,4u}){
            UINT lw=(w+divisor-1)/divisor,lh=(h+divisor-1)/divisor;
            auto& x=divisor==8?ca:fa;auto& y=divisor==8?cb:fb;
            Params p{w,h,gw,gh,lw,lh,divisor,0};
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={x.uav.Get(),y.uav.Get()};
            pass(sh[0].Get(),lw,lh,p,srvs,uavs);
            // Exercise the normal cached-previous path too (slot u0 is null).
            p.cached=1;uavs[0]=nullptr;pass(sh[0].Get(),lw,lh,p,srvs,uavs);
        }
        Params p{w,h,gw,gh,0,0,0,tier};
        if(has_global){
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,fa.srv.Get(),fb.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,sh[6]?candidates.uav.Get():global.uav.Get()};
            pass(sh[1].Get(),sh[6]?32:1,1,p,srvs,uavs);
            if(sh[6]){
                ID3D11ShaderResourceView* resolveS[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,candidates.srv.Get()};
                ID3D11UnorderedAccessView* resolveU[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global.uav.Get()};
                pass(sh[6].Get(),1,1,p,resolveS,resolveU);
            }
        }
        {
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),ca.srv.Get(),cb.srv.Get(),fa.srv.Get(),fb.srv.Get(),nullptr,nullptr,nullptr,has_global?global.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,raw.uav.Get(),nullptr,quality?raw_conf.uav.Get():nullptr};
            pass(sh[2].Get(),gw,gh,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,raw.srv.Get(),quality?raw_conf.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,median.uav.Get(),nullptr,quality?filtered_conf.uav.Get():nullptr};
            pass(sh[3].Get(),gw,gh,p,srvs,uavs);
        }
        if(quality){
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,ca.srv.Get(),cb.srv.Get(),nullptr,nullptr,median.srv.Get(),filtered_conf.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,flag.uav.Get()};
            pass(sh[4].Get(),1,1,p,srvs,uavs);
        }
        auto detail=make((w+7)/8,(h+7)/8,mv,16,true),hud=make((w+1)/2,(h+1)/2,desc,4,true);
        if(sh[7]&&tier<2){
            p.lw|=4;
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,median.srv.Get(),filtered_conf.srv.Get(),flag.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,detail.uav.Get()};
            pass(sh[7].Get(),(w+7)/8,(h+7)/8,p,srvs,uavs);
        }
        if(sh[8]&&tier==0){
            p.lw|=8;
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,flag.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,hud.uav.Get()};
            pass(sh[8].Get(),(w+1)/2,(h+1)/2,p,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[15]={A.srv.Get(),B.srv.Get(),nullptr,nullptr,nullptr,nullptr,median.srv.Get(),quality?filtered_conf.srv.Get():nullptr,quality?flag.srv.Get():nullptr,
                nullptr,nullptr,nullptr,nullptr,(p.lw&4)?detail.srv.Get():nullptr,(p.lw&8)?hud.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,output.uav.Get()};
            pass(sh[5].Get(),w,h,p,srvs,uavs);
        }
        Result r;r.descriptors={read(ca),read(cb),read(fa),read(fb)};
        r.raw=read(raw);r.median=read(median);r.output=read(output);
        if(quality){r.confidence=read(filtered_conf);auto bytes=read(flag);std::memcpy(&r.scene,bytes.data(),sizeof(r.scene));}
        if(has_global){auto bytes=read(global);std::memcpy(r.hint,bytes.data(),sizeof(r.hint));}
        return r;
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
double mae(const Bytes& a,const Bytes& b,UINT w,UINT h,UINT margin=0){
    double sum=0;size_t n=0;
    for(UINT y=margin;y<h-margin;++y)for(UINT x=margin;x<w-margin;++x){
        size_t i=(size_t(y)*w+x)*4;
        for(int c=0;c<3;++c){sum+=std::abs(int(a[i+c])-int(b[i+c]));++n;}
    }
    return n?sum/double(n):0.0;
}
double region_mae(const Bytes& a,const Bytes& b,UINT w,int x0,int y0,int x1,int y1){
    double sum=0;size_t n=0;
    for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x){
        size_t i=(size_t(y)*w+x)*4;
        for(int ch=0;ch<3;++ch){sum+=std::abs(int(a[i+ch])-int(b[i+ch]));++n;}
    }
    return n?sum/double(n):0;
}
void stamp(Bytes& dst,UINT w,const Bytes& sprite,int size,int x,int y){
    for(int j=0;j<size;++j)for(int i=0;i<size;++i){
        size_t from=(size_t(j)*size+i)*4,to=(size_t(y+j)*w+x+i)*4;
        std::memcpy(dst.data()+to,sprite.data()+from,4);
    }
}
bool fractional_motion(const Bytes& c){
    for(size_t i=0;i+sizeof(float)<=c.size();i+=sizeof(float)){
        float x;std::memcpy(&x,c.data()+i,sizeof(x));
        if(std::isfinite(x)&&std::abs(x/4.0f-std::round(x/4.0f))>0.01f)return true;
    }
    return false;
}
bool valid_confidence(const Bytes& c){
    if(c.empty()||c.size()%sizeof(float))return false;
    for(size_t i=0;i<c.size();i+=sizeof(float)){
        float v;std::memcpy(&v,c.data()+i,sizeof(v));
        if(!(v>=0&&v<=1))return false;
    }
    return true;
}
Bytes flat(UINT w,UINT h,uint8_t v){
    Bytes a(size_t(w)*h*4,v);for(size_t i=3;i<a.size();i+=4)a[i]=255;return a;
}
// Exercise the production ping-pong state, not just independent cold pairs.
// The control keeps temporal history but always recomputes both Census inputs
// and clears all bindings after each pass as in 0.2.3.
void replay_pipeline(Harness& h,const Shaders& sh){
    constexpr UINT w=105,height=77;
    auto upload=[&](const Bytes& pixels){
        auto f=lf::create_local(h.dev.Get(),w,height);
        if(!f)throw std::runtime_error("sequence input");
        h.ctx->UpdateSubresource(f->texture.Get(),0,nullptr,pixels.data(),4*w,0);
        return f;
    };
    auto read=[&](const lf::Tex& tex,UINT bpp=4){
        D3D11_TEXTURE2D_DESC d{};tex.tex->GetDesc(&d);
        Texture t;t.w=d.Width;t.h=d.Height;t.bpp=bpp;t.tex=tex.tex;
        return h.read(t);
    };
    auto same=[&](const lf::Tex& a,const lf::Tex& b,UINT bpp=4){
        auto left=read(a,bpp),right=read(b,bpp);
        if(left!=right)throw std::runtime_error("cached/full setup mismatch");
        return left;
    };
    auto image=[&](int i){
        if(i>=12)return shifted(pattern(w,height),w,height,4*(i-12),0);
        auto pixels=flat(w,height,i>=10?110:40);
        if(i<9)for(int k=0;k<3;++k)pixels[(32*w+48)*4+k]=255;
        return pixels;
    };
    for(UINT mode=0;mode<4;++mode){
        lf::ComputePipeline live,control;
        std::string error;
        auto first=upload(image(0));
        for(auto* p:{&live,&control}){
            p->dev=h.dev;p->ctx=h.ctx;p->w=w;p->h=height;
            if(!p->init_compute(error))throw std::runtime_error(error);
            p->previous=first;p->seeded=true;
        }
        lf::PairTimer unused;
        lf::GpuTimer copy;
        for(int i=1;i<=16;++i){
            UINT tier=mode==3?UINT(i%3):mode;
            if(i==13){
                auto seed=upload(image(i-1));
                for(auto* p:{&live,&control}){
                    p->clear_pair();
                    if(p->cached||p->hud_valid||p->prior_valid||p->previous||p->current)
                        throw std::runtime_error("history survived reset");
                    p->previous=seed;p->seeded=true;
                }
            }
            if(live.cached!=(i!=1&&i!=13)||live.prior_valid!=live.cached)
                throw std::runtime_error("unexpected cache state");
            auto f=upload(image(i));
            live.current=f;control.current=f;
            control.cached=false;
            live.dispatch(tier,0,unused);
            control.dispatch<true>(tier,0,unused);
            auto out=same(live.mid,control.mid);
            same(live.coarseA,control.coarseA);same(live.coarseB,control.coarseB);
            same(live.fineA,control.fineA);same(live.fineB,control.fineB);
            same(live.filtered,control.filtered,16);same(live.filtered_conf,control.filtered_conf,16);
            if(tier<2)same(live.detail_motion,control.detail_motion,16);
            auto flag=same(live.scene_flag,control.scene_flag);
            if(i==10&&(flag[0]!=1||out!=image(i)))throw std::runtime_error("cut fallback");
            if(i==11&&read(live.prior_scene)[0]!=1)throw std::runtime_error("lost prior cut");
            if(tier==0){
                auto ages=same(live.hud_current,control.hud_current);
                UINT age=ages[4*(16*((w+1)/2)+24)]&15u;
                if((mode==0&&i==8&&age!=8)||(i==9&&age!=0)||(i==10&&age!=0)||
                   (mode==0&&i==11&&age!=1)||(mode==3&&age>1))
                    throw std::runtime_error("packed HUD history transition");
            }
            if(i==13&&out!=h.run(sh,w,height,image(12),image(13),tier).output)
                throw std::runtime_error("reset differs from cold pair");
            // Copy timer ring and the actual CopyResource path, offline only.
            copy.poll(h.ctx.Get());
            int q=copy.begin_after_poll(h.dev.Get(),h.ctx.Get());
            h.ctx->CopyResource(control.mid.tex.Get(),live.mid.tex.Get());
            copy.end(h.ctx.Get(),q);
            if(read(control.mid)!=out||!std::isfinite(copy.poll(h.ctx.Get())))
                throw std::runtime_error("copy regression");
            live.advance();control.advance();
            if(live.hud_valid!=(tier==0)||live.previous!=f||live.computed)
                throw std::runtime_error("advance state");
        }
        std::printf("Shared sequence mode=%u pairs=16 cached=14 reset=1 passed\n",mode);
    }
}
int wmain(int argc,wchar_t** argv){
    const auto start=lf::HostDeadline::Clock::time_point{};
    const lf::HostDeadline deadline(750,start);
    if(deadline.expired(start+std::chrono::microseconds(749))||
       !deadline.expired(start+std::chrono::microseconds(750)))return 1;
    {
        lf::Wake wake;
        lf::OutputCredit credit{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
        if(!credit.handle||credit.acquire()!=3||wake.wait(250,&credit)!=0)return 1;
        SetEvent(credit.handle);
        wake.signal(); // simultaneous capture/stop wins without losing credit
        if(wake.wait(1000,&credit)!=1||credit.held)return 1;
        if(wake.wait(1000,&credit)!=2||!credit.held)return 1;
        if(WaitForSingleObject(credit.handle,0)!=WAIT_TIMEOUT)return 1;
        // Cancellation, a newer ticket or STILL_DRAWING must reuse this grant.
        if(credit.acquire()!=1||credit.acquire()!=1)return 1;
        credit.presented();
        if(credit.acquire()!=3)return 1;
        SetEvent(credit.handle);
        if(credit.acquire()!=1||!credit.held)return 1;
        CloseHandle(credit.handle);
        std::puts("Output credit regression passed (Win32 auto-reset events, simulated DXGI).");
    }
    lf::PresentTicket ticket;
    if(!ticket.needs_copy(0))return 1;
    ticket.copied(0);
    // Busy retries of the same presentation must not submit more copies.
    for(int retry=0;retry<100;++retry)if(ticket.needs_copy(0))return 1;
    if(!ticket.needs_copy(1))return 1; // real slot following midpoint
    ticket.copied(1);
    if(ticket.needs_copy(1)||!ticket.needs_copy(2))return 1; // superseding frame
    ticket.invalidate();
    if(!ticket.needs_copy(1))return 1; // terminal Present, focus loss, or reset
    std::puts("Present ticket regression passed (pure state, not native DXGI timing).");
    if(argc!=8){std::fprintf(stderr,"usage: shader_test <v014.hlsl> <v015.hlsl> <v016.hlsl> <v017.hlsl> <v0181.hlsl> <v019.hlsl> <v021.hlsl>\n");return 2;}
    try{
        Harness h;auto ref=h.reference(argv[1],false),prior=h.reference(argv[2],true),latest=h.reference(argv[3],true),v017=h.reference(argv[4],true),v0181=h.reference(argv[5],true),v019=h.reference(argv[6],true,true),v021=h.reference(argv[7],true,true,true),opt=h.optimized();
        replay_pipeline(h,opt);
        // Offline smoke test only. WARP may report disjoint timestamps.
        lf::PairTimer timer;
        timer.begin(h.dev.Get(),h.ctx.Get(),1,1);
        for(UINT i=1;i<=7;++i)timer.mark(h.ctx.Get(),i);
        timer.begin(h.dev.Get(),h.ctx.Get(),2,0); // must not replace pending batch
        h.ctx->Flush();
        // GPU-only temporal detail path: deliberately unreliable current
        // flow (4px or zero) versus correct prior 8px. Revalidation must recover
        // the known midpoint; a scene cut must suppress all prior evidence.
        for(float base:{4.0f,0.0f}){
            const UINT w=97,hg=65,gw=(w+15)/16,gh=(hg+15)/16;
            auto a=pattern(w,hg),b=shifted(a,w,hg,8,0),expected=shifted(a,w,hg,4,0);
            Bytes vectors(size_t(gw)*gh*16),prior(vectors.size()),conf(vectors.size()),priorConf(vectors.size());
            for(size_t i=0;i<vectors.size();i+=16){
                float v[4]={base,0,-base,0},correct[4]={8,0,-8,0},weak[4]={0.5f,0.5f,0,0},strong[4]={1,1,0,0};
                std::memcpy(vectors.data()+i,v,16);std::memcpy(prior.data()+i,correct,16);
                std::memcpy(conf.data()+i,weak,16);std::memcpy(priorConf.data()+i,strong,16);
            }
            Bytes detail,cutDetail;
            auto old=h.warp_only(v019,w,hg,a,b,vectors,conf,0);
            auto improved=h.warp_only(opt,w,hg,a,b,vectors,conf,0,&prior,&priorConf,false,&detail);
            auto rejected=h.warp_only(opt,w,hg,a,b,vectors,conf,0,&prior,&priorConf,true,&cutDetail);
            auto baseline=h.warp_only(v021,w,hg,a,b,vectors,conf,0,&prior,&priorConf,false);
            if(max_delta(baseline,improved)>1)return 1;
            size_t matches=0;
            for(size_t i=0;i<detail.size();i+=16){float v[4];std::memcpy(v,detail.data()+i,16);matches+=v[2]>0.55f&&std::abs(v[0]-8.0f)<0.01f;}
            double before=mae(old,expected,w,hg,12),after=mae(improved,expected,w,hg,12);
            std::printf("temporal 8x8 base=%.0f: MAE before=%.3f after=%.3f valid subtiles=%zu cut delta=%d\n",base,before,after,matches,max_delta(old,rejected));
            if(matches<10||after>=before*0.85||max_delta(old,rejected)>1||
                std::any_of(cutDetail.begin(),cutDetail.end(),[](uint8_t x){return x!=0;}))return 1;
        }
        {
            const UINT w=9,hg=7;
            auto a=pattern(w,hg);Bytes previous;
            for(int n=1;n<=9;++n){
                auto next=h.hud_age(opt,w,hg,a,a,n==1?nullptr:&previous,false);
                uint32_t packed=0;std::memcpy(&packed,next.data(),4);
                if(packed!=uint32_t(n)*0x1111u)return 1;
                previous=std::move(next);
            }
            auto changed=a;changed[0]^=255;
            auto next=h.hud_age(opt,w,hg,a,changed,&previous,false);
            uint32_t packed=0;std::memcpy(&packed,next.data(),4);
            if(packed!=0xaaa0u)return 1;
            auto cut=h.hud_age(opt,w,hg,a,a,&next,true);
            auto reset=h.hud_age(opt,w,hg,a,a,nullptr,false);
            std::memcpy(&packed,reset.data(),4);
            if(packed!=0x1111u||std::any_of(cut.begin(),cut.end(),[](uint8_t b){return b!=0;}))return 1;
            std::puts("Temporal HUD age: accumulation, changed pixel, cut and reseed passed on odd dimensions.");
        }
        // A synthetic seam in the estimated flow: true translation on both
        // sides, but one half of the motion grid was misclassified as static.
        // Neighbor hypotheses should recover the correct intermediate color.
        for(int dx:{8,-8}){
            const UINT w=97,hg=65,gw=(w+15)/16,gh=(hg+15)/16;
            auto a=pattern(w,hg),b=shifted(a,w,hg,dx,0),expected=shifted(a,w,hg,dx/2,0);
            Bytes vectors(size_t(gw)*gh*16),confidence(vectors.size());
            for(UINT y=0;y<gh;++y)for(UINT x=0;x<gw;++x){
                float d=x<2?float(dx):0.0f;
                float v[4]={d,0,-d,0},conf[4]={1,1,0,0};
                size_t i=(size_t(y)*gw+x)*16;std::memcpy(vectors.data()+i,v,16);std::memcpy(confidence.data()+i,conf,16);
            }
            auto old=h.warp_only(v0181,w,hg,a,b,vectors,confidence,0);
            auto quality=h.warp_only(opt,w,hg,a,b,vectors,confidence,0);
            auto balanced=h.warp_only(opt,w,hg,a,b,vectors,confidence,1);
            auto fast=h.warp_only(opt,w,hg,a,b,vectors,confidence,2);
            double before=region_mae(old,expected,w,27,12,36,52);
            double after=region_mae(quality,expected,w,27,12,36,52);
            double bal=region_mae(balanced,expected,w,27,12,36,52);
            std::printf("boundary hypothesis dx=%d: MAE prior=%.3f Q=%.3f B=%.3f performance delta=%d\n",dx,before,after,bal,max_delta(old,fast));
            if(before<=0.5||after>=before*0.95||bal>=before*0.95||max_delta(old,fast)>1)return 1;
        }

        // Frozen full-pipeline comparison. Includes both motion directions.
        auto parity=[&](const char* name,UINT w,UINT height,const Bytes& a,const Bytes& b,UINT tier,const Result& now){
            auto old=h.run(v021,w,height,a,b,tier);
            auto shared=h.shared_output(w,height,a,b,tier);
            if(shared!=now.output)throw std::runtime_error("shared dispatch output mismatch");
            int diff=max_delta(old.output,now.output);
            std::printf("v021 parity %s tier=%u max_delta=%d\n",name,tier,diff);
            if(diff>1||old.scene!=now.scene||!same_motion(old.raw,now.raw)||
               !same_motion(old.median,now.median)||!same_motion(old.confidence,now.confidence))
                throw std::runtime_error("v021 regression");
        };
        for(int kind=0;kind<3;++kind){
            const UINT w=161,height=113;
            auto a=pattern(w,height),b=a;
            if(kind==2){
                auto sprite=pattern(20,20);
                stamp(a,w,sprite,20,32,42);stamp(b,w,sprite,20,80,42);
            }else{
                double angle=kind==0?0.12:0,scale=kind==1?0.89:1;
                for(int y=0;y<int(height);++y)for(int x=0;x<int(w);++x){
                    int u=int(std::lround(80+scale*((x-80)*std::cos(angle)-(y-56)*std::sin(angle))));
                    int v=int(std::lround(56+scale*((x-80)*std::sin(angle)+(y-56)*std::cos(angle))));
                    u=std::clamp(u,0,160);v=std::clamp(v,0,112);
                    std::memcpy(&b[(y*w+x)*4],&a[(v*w+u)*4],4);
                }
            }
            for(UINT tier=0;tier<3;++tier)
                parity(kind==0?"rotation":kind==1?"zoom":"fast-occlusion",w,height,a,b,tier,h.run(opt,w,height,a,b,tier));
        }
        timer.poll(h.ctx.Get());
        if(timer.completed&&(timer.completed!=1||timer.profile!=1))return 1;
        std::printf("WARP timestamp batch id=%llu (0 if unavailable)\n",timer.completed);
        struct Case{const char* name;UINT w,h;int dx,dy;int kind;};
        Case cases[]={{"static-odd",97,71,0,0,0},{"translation",128,96,16,8,0},
                      {"negative-odd",131,91,-12,4,0},{"fast-camera",192,144,40,8,0},{"subpixel-refine",160,112,14,6,0},{"subpixel-negative",168,120,18,-10,0},{"scene-cut",103,79,0,0,1},
                      {"flat-cut",105,77,0,0,2},{"local-change",128,96,0,0,3},{"moving-hud",160,112,16,8,4},
                      {"independent-object",224,160,6,2,5},{"independent-small",224,160,-6,2,6}};
        for(const auto& c:cases){
            auto a=pattern(c.w,c.h),b=shifted(a,c.w,c.h,c.dx,c.dy);
            if(c.kind==1)for(size_t i=0;i<b.size();++i)if(i%4!=3)b[i]=255-b[i];
            if(c.kind==2){a=flat(c.w,c.h,40);b=flat(c.w,c.h,110);}
            if(c.kind==3)for(UINT y=40;y<56;++y)for(UINT x=56;x<72;++x){
                auto i=(size_t(y)*c.w+x)*4;b[i]=255;b[i+1]=0;b[i+2]=255;
            }
            // Fixed one-pixel crosshair over independently translating background.
            std::vector<size_t> hud;
            if(c.kind==4){
                UINT cx=c.w/2,cy=c.h/2;
                for(int k=-9;k<=9;++k){
                    for(auto xy:{std::pair<int,int>{int(cx)+k,int(cy)},std::pair<int,int>{int(cx),int(cy)+k}}){
                        size_t i=(size_t(xy.second)*c.w+xy.first)*4;
                        if(std::find(hud.begin(),hud.end(),i)==hud.end())hud.push_back(i);
                        for(int ch=0;ch<3;++ch)a[i+ch]=b[i+ch]=255;
                    }
                }
            }
            Bytes sprite,ground;
            const int ox=64,oy=48,side=c.kind==6?32:48;
            if(c.kind==5||c.kind==6){
                a=pattern(c.w,c.h);b=a;ground=a;
                sprite=pattern(side,side);
                for(size_t i=0;i<sprite.size();i+=4){
                    sprite[i]=255-sprite[i];
                    sprite[i+1]^=0xA5;
                    sprite[i+2]^=0x5A;
                }
                stamp(a,c.w,sprite,side,ox,oy);
                stamp(b,c.w,sprite,side,ox+c.dx,oy+c.dy);
                stamp(ground,c.w,sprite,side,ox+c.dx/2,oy+c.dy/2);
            }
            auto r=h.run(ref,c.w,c.h,a,b),p=h.run(prior,c.w,c.h,a,b),l=h.run(latest,c.w,c.h,a,b),q=h.run(v017,c.w,c.h,a,b),o=h.run(opt,c.w,c.h,a,b);
            auto balanced=h.run(opt,c.w,c.h,a,b,1),fast=h.run(opt,c.w,c.h,a,b,2);
            parity(c.name,c.w,c.h,a,b,0,o);
            parity(c.name,c.w,c.h,a,b,1,balanced);
            parity(c.name,c.w,c.h,a,b,2,fast);
            auto oldQ=h.run(v0181,c.w,c.h,a,b,0),oldB=h.run(v0181,c.w,c.h,a,b,1),oldP=h.run(v0181,c.w,c.h,a,b,2);
            auto same_flow=[](const Result& old,const Result& now){
                return old.scene==now.scene&&same_motion(old.raw,now.raw)&&same_motion(old.median,now.median)
                    &&same_motion(old.confidence,now.confidence)&&
                    old.hint[0]==now.hint[0]&&old.hint[1]==now.hint[1]&&
                    std::abs(old.hint[2]-now.hint[2])<=0.00001f&&std::abs(old.hint[3]-now.hint[3])<=0.00001f;
            };
            auto prevQ=h.run(v019,c.w,c.h,a,b,0),prevB=h.run(v019,c.w,c.h,a,b,1),prevP=h.run(v019,c.w,c.h,a,b,2);
            bool parallel_equal=same_flow(oldQ,o)&&same_flow(oldB,balanced)&&same_flow(oldP,fast)
                &&same_flow(prevQ,o)&&same_flow(prevB,balanced)&&same_flow(prevP,fast)&&max_delta(prevP.output,fast.output)<=1;
            std::printf("%s: parallel predictor parity=%d performance output delta=%d\n",c.name,int(parallel_equal),max_delta(oldP.output,fast.output));
            const bool desc=r.descriptors==o.descriptors&&p.descriptors==o.descriptors&&l.descriptors==o.descriptors,raw=same_motion(r.raw,o.raw);
            const bool med=same_motion(r.median,o.median);
            const int delta=max_delta(r.output,o.output);
            bool ok=desc&&q.descriptors==o.descriptors&&balanced.descriptors==o.descriptors&&fast.descriptors==o.descriptors
                &&parallel_equal&&max_delta(oldP.output,fast.output)<=1&&q.scene==o.scene
                &&valid_confidence(balanced.confidence)&&valid_confidence(fast.confidence)&&balanced.scene<=1&&fast.scene<=1
                &&valid_confidence(o.confidence)&&o.scene<=1&&std::isfinite(o.hint[0])&&std::isfinite(o.hint[1])&&o.hint[2]>=0&&o.hint[2]<=1;
            // Descriptors remain invariant; the new camera predictor deliberately changes raw motion.
            if(c.kind==0&&!c.dx&&!c.dy){
                ok=ok&&o.scene==0&&raw&&med&&max_delta(a,o.output)==0&&max_delta(a,balanced.output)==0&&max_delta(a,fast.output)==0;
            }
            if(c.kind==0&&(c.dx||c.dy)){
                auto expected=shifted(a,c.w,c.h,c.dx/2,c.dy/2);
                UINT margin=(std::abs(c.dx)>24)?48:24;
                double old_err=mae(r.output,expected,c.w,c.h,margin),new_err=mae(o.output,expected,c.w,c.h,margin);
                double real_err=mae(b,expected,c.w,c.h,margin),prior_err=mae(p.output,expected,c.w,c.h,margin);
                std::printf("%s: midpoint MAE v014=%.3f v015=%.3f new=%.3f real-only=%.3f hint=(%.1f,%.1f) confidence=%.3f fractional=%d\n",c.name,old_err,prior_err,new_err,real_err,o.hint[0]*4,o.hint[1]*4,o.hint[2],int(fractional_motion(o.raw)));
                double latest_err=mae(l.output,expected,c.w,c.h,margin);
                double balanced_err=mae(balanced.output,expected,c.w,c.h,margin),fast_err=mae(fast.output,expected,c.w,c.h,margin);
                std::printf("%s: tier MAE quality=%.3f balanced=%.3f performance=%.3f, performance hint=(%.1f,%.1f)\n",c.name,new_err,balanced_err,fast_err,fast.hint[0]*4,fast.hint[1]*4);
                ok=ok&&balanced.scene==0&&balanced_err<=new_err+0.5;
                ok=ok&&new_err<=mae(oldQ.output,expected,c.w,c.h,margin)+0.10
                      &&balanced_err<=mae(oldB.output,expected,c.w,c.h,margin)+0.10
                      &&new_err<=mae(prevQ.output,expected,c.w,c.h,margin)+0.10
                      &&balanced_err<=mae(prevB.output,expected,c.w,c.h,margin)+0.10;
                // Initial v0.1.8's sparse global samples lost fractional
                // motion. Require Performance to preserve both exact AND
                // non-multiple-of-four coherent camera quality.
                ok=ok&&fast.scene==0&&fast_err<=new_err+0.75&&fast_err<=real_err*0.20;
                ok=ok&&o.scene==0&&new_err<=old_err+1.0&&new_err<=prior_err+1.0&&new_err<=latest_err+0.5&&new_err<real_err;
                if(c.dx%4==0&&c.dy%4==0){
                    ok=ok&&std::abs(o.hint[0]*4-c.dx)<=4.0&&std::abs(o.hint[1]*4-c.dy)<=4.0&&o.hint[2]>=0.3f;
                    // Strong improvement on the deliberately difficult exact translations.
                    ok=ok&&new_err<=old_err*0.80&&new_err<=real_err*0.80;
                }else{
                    // Require genuine improvement, not merely a fractional-valued vector.
                    ok=ok&&fractional_motion(o.raw)&&o.hint[2]>=0.7f&&std::abs(o.hint[0]*4-c.dx)<=1.0&&std::abs(o.hint[1]*4-c.dy)<=1.0;
                    ok=ok&&new_err<=prior_err*0.70&&new_err<=real_err*0.70;
                }
            }
            if(c.kind==1){
                double old_err=mae(r.output,b,c.w,c.h),new_err=mae(o.output,b,c.w,c.h);
                std::printf("%s: cut error old=%.3f new=%.3f\n",c.name,old_err,new_err);
                ok=ok&&new_err<=old_err+0.5&&o.scene==1&&max_delta(b,o.output)==0
                    &&balanced.scene==1&&fast.scene==1&&max_delta(b,balanced.output)==0&&max_delta(b,fast.output)==0;
            }
            if(c.kind==2){
                // A medium flat luminance jump used to blend; conservative
                // whole-scene fallback must give exactly the current real frame.
                ok=ok&&o.scene==1&&max_delta(b,o.output)==0
                    &&balanced.scene==1&&fast.scene==1&&max_delta(b,balanced.output)==0&&max_delta(b,fast.output)==0;
            }
            if(c.kind==3){
                // Local changes must not trip the global gate or alter distant pixels.
                ok=ok&&o.scene==0;
                for(UINT y=0;y<16;++y)for(UINT x=0;x<16;++x){
                    size_t i=(size_t(y)*c.w+x)*4;
                    for(int k=0;k<4;++k)ok=ok&&o.output[i+k]==a[i+k]&&balanced.output[i+k]==a[i+k]&&fast.output[i+k]==a[i+k];
                }
            }
            if(c.kind==4){
                size_t old_good=0,new_good=0,balanced_good=0,fast_good=0;
                for(size_t i:hud){
                    old_good+=std::memcmp(p.output.data()+i,b.data()+i,4)==0;
                    new_good+=std::memcmp(o.output.data()+i,b.data()+i,4)==0;
                    balanced_good+=std::memcmp(balanced.output.data()+i,b.data()+i,4)==0;
                    fast_good+=std::memcmp(fast.output.data()+i,b.data()+i,4)==0;
                }
                auto expected=shifted(pattern(c.w,c.h),c.w,c.h,c.dx/2,c.dy/2);
                for(size_t i:hud)for(int ch=0;ch<3;++ch)expected[i+ch]=255;
                double prior_err=mae(p.output,expected,c.w,c.h,24),new_err=mae(o.output,expected,c.w,c.h,24);
                std::printf("%s: preserved HUD %zu/%zu -> %zu/%zu, whole interior MAE %.3f -> %.3f\n",c.name,old_good,hud.size(),new_good,hud.size(),prior_err,new_err);
                std::printf("%s: tier HUD quality=%zu balanced=%zu performance=%zu / %zu\n",c.name,new_good,balanced_good,fast_good,hud.size());
                ok=ok&&o.scene==0&&new_good==hud.size()&&new_good>=old_good&&new_err<=prior_err+2.0&&balanced_good==hud.size()&&fast_good==hud.size()
                    &&new_err<=mae(oldQ.output,expected,c.w,c.h,24)+0.5;
            }
            if(c.kind==5||c.kind==6){
                const int mx=ox+c.dx/2,my=oy+c.dy/2;
                double old_core=region_mae(l.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10);
                double new_core=region_mae(o.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10);
                // Include both disoccluded and newly covered boundaries in
                // the wider region. A better core must not destroy the edges.
                int x0=ox+std::min(0,c.dx)-8,y0=oy+std::min(0,c.dy)-8;
                int x1=ox+side+std::max(0,c.dx)+8,y1=oy+side+std::max(0,c.dy)+8;
                double old_region=region_mae(l.output,ground,c.w,x0,y0,x1,y1);
                double new_region=region_mae(o.output,ground,c.w,x0,y0,x1,y1);
                size_t verified=0;UINT gw=(c.w+15)/16,gh=(c.h+15)/16;
                for(UINT y=0;y<gh;++y)for(UINT x=0;x<gw;++x){
                    int px=int(x*16+8),py=int(y*16+8);
                    if(px<ox+5||px>=ox+side-5||py<oy+5||py>=oy+side-5)continue;
                    size_t i=(size_t(y)*gw+x)*16;
                    float v[4],cf[4];std::memcpy(v,o.median.data()+i,16);std::memcpy(cf,o.confidence.data()+i,16);
                    if(cf[2]>0.5f&&std::abs(v[0]-c.dx)<0.01f&&std::abs(v[1]-c.dy)<0.01f)++verified;
                }
                std::printf("%s: core MAE v016=%.3f new=%.3f, boundary-inclusive MAE %.3f -> %.3f, verified object tiles=%zu hint=(%.1f,%.1f) score=%.3f\n",
                    c.name,old_core,new_core,old_region,new_region,verified,o.hint[0]*4,o.hint[1]*4,o.hint[3]);
                ok=ok&&o.scene==0&&verified>=1&&new_core<=old_core*0.80&&new_region<=old_region+0.5;
                double bal_core=region_mae(balanced.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10);
                double fast_core=region_mae(fast.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10);
                double bal_roi=region_mae(balanced.output,ground,c.w,x0,y0,x1,y1);
                double fast_roi=region_mae(fast.output,ground,c.w,x0,y0,x1,y1);
                std::printf("%s: tier core MAE quality=%.3f balanced=%.3f performance=%.3f; ROI %.3f / %.3f / %.3f\n",c.name,new_core,bal_core,fast_core,new_region,bal_roi,fast_roi);
                ok=ok&&balanced.scene==0&&bal_core<=old_core*0.80&&bal_roi<=old_region+0.5;
                ok=ok&&new_core<=region_mae(oldQ.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10)+0.15
                    &&new_region<=region_mae(oldQ.output,ground,c.w,x0,y0,x1,y1)+0.15
                    &&bal_core<=region_mae(oldB.output,ground,c.w,mx+10,my+10,mx+side-10,my+side-10)+0.15
                    &&bal_roi<=region_mae(oldB.output,ground,c.w,x0,y0,x1,y1)+0.15
                    &&new_region<=region_mae(prevQ.output,ground,c.w,x0,y0,x1,y1)+0.15
                    &&bal_roi<=region_mae(prevB.output,ground,c.w,x0,y0,x1,y1)+0.15;
                // The reduced tier must retain the v0.1.7 independent-object
                // gain, not merely pass by falling back to its older baseline.
                ok=ok&&fast.scene==0&&fast_core<=old_core*0.80&&fast_roi<=old_region+0.5;
                // Pixels well outside the object's swept region are unchanged.
                ok=ok&&region_mae(o.output,ground,c.w,0,0,32,32)==0.0
                    &&region_mae(balanced.output,ground,c.w,0,0,32,32)==0.0&&region_mae(fast.output,ground,c.w,0,0,32,32)==0.0;
            }
            std::printf("%s: descriptor=%d raw=%d median_same=%d max_rgba_delta=%d gate=%u ok=%d\n",
                        c.name,int(desc),int(raw),int(med),delta,o.scene,int(ok));
            if(!ok)return 1;
        }
        std::puts("WARP shader quality regression cases passed (all three profiles); no physical GPU performance test.");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
