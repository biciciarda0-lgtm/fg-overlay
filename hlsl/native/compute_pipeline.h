#pragma once
// Shared by the overlay, offline benchmark and WARP tests. The caller owns
// context serialization, query policy, capture and presentation.
#include <string>
#include <utility>
#include "local_frame.h"
#include "gpu_timer.h"
#include "compiled_shaders.h"
namespace lf {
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
struct ComputePipeline{
    UINT w=0,h=0,gw=0,gh=0;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    LocalRef previous,current;
    bool seeded=false,computed=false,cached=false,prior_valid=false,hud_valid=false,pair_hud=false;
    Tex mid,coarseA,coarseB,fineA,fineB,raw,filtered,raw_conf,filtered_conf,scene_flag,global_hint,global_candidates,prior_flow,prior_conf,prior_scene,detail_motion,hud_current,hud_previous;
    ComPtr<ID3D11ComputeShader> census,global_predict,global_resolve,match,median,scene_gate,warp,detail,hud_age;
    ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11SamplerState> sampler;
    bool init_compute(std::string& error){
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
        if(FAILED(dev->CreateBuffer(&bd,nullptr,&constants))||FAILED(dev->CreateSamplerState(&sd,&sampler))){
            error="Shader resources failed";return false;
        }
        if(!textures()){error="GPU texture allocation failed";return false;}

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
    // Each pass replaces all 15 SRVs before setting UAVs. Clear every UAV
    // immediately, then release SRVs and the shader once at the pair boundary.
    // FullCleanup provides the 0.2.3 control in offline tests/benchmarks.
    void clear_inputs(){
        ID3D11ShaderResourceView* noneS[15]={};
        ctx->CSSetShaderResources(0,15,noneS);
        ctx->CSSetShader(nullptr,nullptr,0);
    }
    template<bool FullCleanup>
    void pass(ID3D11ComputeShader* shader,UINT x,UINT y,ID3D11ShaderResourceView* const* srvs,ID3D11UnorderedAccessView* const* uavs){
        ctx->CSSetShader(shader,nullptr,0);
        ctx->CSSetShaderResources(0,15,srvs);ctx->CSSetUnorderedAccessViews(0,7,uavs,nullptr);
        ctx->Dispatch((x+7)/8,(y+7)/8,1);
        ID3D11UnorderedAccessView* noneU[7]={};
        if constexpr(FullCleanup){
            ID3D11ShaderResourceView* noneS[15]={};
            ctx->CSSetShaderResources(0,15,noneS);
        }
        ctx->CSSetUnorderedAccessViews(0,7,noneU,nullptr);
        if constexpr(FullCleanup)ctx->CSSetShader(nullptr,nullptr,0);
    }
    template<bool FullCleanup=false>
    void dispatch(UINT tier,UINT debug,PairTimer& compute){
        // Three constant uploads per pair: two Census levels and one block
        // shared by every subsequent dispatch. No other writer under the guard.
        ID3D11Buffer* cb=constants.Get();ID3D11SamplerState* s=sampler.Get();
        ctx->CSSetConstantBuffers(0,1,&cb);ctx->CSSetSamplers(0,1,&s);
        for(UINT divisor:{8u,4u}){
            UINT lw=(w+divisor-1)/divisor,lh=(h+divisor-1)/divisor;
            Params p{w,h,gw,gh,lw,lh,divisor,cached?1u:0u};
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={cached?nullptr:(divisor==8?coarseA.uav.Get():fineA.uav.Get()),divisor==8?coarseB.uav.Get():fineB.uav.Get()};
            ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
            pass<FullCleanup>(census.Get(),lw,lh,srvs,uavs);
        }
        compute.mark(ctx.Get(),1);
        const bool use_detail=tier<2u;
        pair_hud=tier==0u;
        const UINT flags=(prior_valid?1u:0u)|(hud_valid?2u:0u)|(use_detail?4u:0u)|(pair_hud?8u:0u);
        Params p{w,h,gw,gh,flags,debug,0,tier};
        ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,fineA.srv.Get(),fineB.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_candidates.uav.Get()};
            pass<FullCleanup>(global_predict.Get(),32,1,srvs,uavs); // four 64-lane workgroups
        }
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_candidates.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,global_hint.uav.Get()};
            pass<FullCleanup>(global_resolve.Get(),1,1,srvs,uavs); // GPU-only reduction
        }
        compute.mark(ctx.Get(),2);
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),coarseA.srv.Get(),coarseB.srv.Get(),fineA.srv.Get(),fineB.srv.Get(),nullptr,nullptr,nullptr,global_hint.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,raw.uav.Get(),nullptr,raw_conf.uav.Get()};
            pass<FullCleanup>(match.Get(),gw,gh,srvs,uavs);
        }
        compute.mark(ctx.Get(),3);
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,raw.srv.Get(),raw_conf.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,filtered.uav.Get(),nullptr,filtered_conf.uav.Get()};
            pass<FullCleanup>(median.Get(),gw,gh,srvs,uavs);
        }
        {
            ID3D11ShaderResourceView* srvs[15]={nullptr,nullptr,coarseA.srv.Get(),coarseB.srv.Get(),nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get()};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,scene_flag.uav.Get()};
            pass<FullCleanup>(scene_gate.Get(),1,1,srvs,uavs); // one group; result remains GPU-only
        }
        compute.mark(ctx.Get(),4);
        if(use_detail){
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get(),scene_flag.srv.Get(),nullptr,
                prior_valid?prior_flow.srv.Get():nullptr,prior_valid?prior_conf.srv.Get():nullptr,prior_valid?prior_scene.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,detail_motion.uav.Get()};
            pass<FullCleanup>(detail.Get(),(w+7)/8,(h+7)/8,srvs,uavs);
        }
        compute.mark(ctx.Get(),5);
        if(pair_hud){
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,scene_flag.srv.Get(),
                nullptr,nullptr,nullptr,nullptr,nullptr,hud_valid?hud_previous.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,nullptr,nullptr,hud_current.uav.Get()};
            pass<FullCleanup>(hud_age.Get(),(w+1)/2,(h+1)/2,srvs,uavs);
        }
        compute.mark(ctx.Get(),6);
        {
            ID3D11ShaderResourceView* srvs[15]={previous->srv.Get(),current->srv.Get(),nullptr,nullptr,nullptr,nullptr,filtered.srv.Get(),filtered_conf.srv.Get(),scene_flag.srv.Get(),
                nullptr,nullptr,nullptr,nullptr,use_detail?detail_motion.srv.Get():nullptr,pair_hud?hud_current.srv.Get():nullptr};
            ID3D11UnorderedAccessView* uavs[7]={nullptr,nullptr,nullptr,mid.uav.Get()};
            pass<FullCleanup>(warp.Get(),w,h,srvs,uavs);
        }
        if constexpr(!FullCleanup)clear_inputs();
        compute.mark(ctx.Get(),7);
        computed=true;
    }
    void advance(){
        if(!computed)return;
        previous=std::move(current);std::swap(coarseA,coarseB);std::swap(fineA,fineB);
        // Handles can swap before the GPU completes: the immediate context
        // retains resources and executes the passes in submission order.
        std::swap(filtered,prior_flow);std::swap(filtered_conf,prior_conf);std::swap(scene_flag,prior_scene);
        prior_valid=true;
        if(pair_hud)std::swap(hud_current,hud_previous);
        hud_valid=pair_hud;cached=true;computed=false;
    }
    void clear_pair(){seeded=false;computed=false;cached=false;prior_valid=false;hud_valid=false;pair_hud=false;previous.reset();current.reset();}
};
}
