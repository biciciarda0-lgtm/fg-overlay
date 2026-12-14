// Standalone, deterministic DX11 compute benchmark. No WGC, swap chain or
// readback. The only results fetched from D3D are event and timestamp queries.
#include <windows.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <charconv>
#include <optional>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <vector>
#include "compute_pipeline.h"

namespace {
using Microsoft::WRL::ComPtr;
using Frames=std::array<lf::LocalRef,8>;
using Row=std::array<double,8>;
constexpr const char* names[]={"Quality","Balanced","Performance"};
constexpr const char* stages[]={"Census","Global","Match","MedianScene","Detail","HUD","Warp","Total"};
std::ofstream log_file;

void emit(const std::string& line){
    std::cout<<line<<std::endl;
    log_file<<line<<std::endl;
    if(!log_file)throw std::runtime_error("Cannot write benchmark log");
}
void check(HRESULT hr,const char* where){
    if(FAILED(hr)){
        std::ostringstream out;
        out<<where<<" failed (HRESULT 0x"<<std::hex<<unsigned(hr)<<")";
        throw std::runtime_error(out.str());
    }
}
struct Options {
    bool list=false,large=false,smoke=false,compare=false;
    std::optional<UINT> adapter;
};
bool parse(int argc,char** argv,Options& o){
    for(int i=1;i<argc;++i){
        std::string arg=argv[i];
        if(arg=="--list-adapters"&&argc==2)o.list=true;
        else if(arg=="--warp-smoke"&&!o.smoke)o.smoke=true;
        else if(arg=="--1440p"&&!o.large)o.large=true;
        else if(arg=="--compare-setup"&&!o.compare)o.compare=true;
        else if(arg=="--adapter"&&!o.adapter&&i+1<argc){
            std::string value=argv[++i];
            UINT index=0;
            auto end=value.data()+value.size();
            auto parsed=std::from_chars(value.data(),end,index);
            if(parsed.ec!=std::errc{}||parsed.ptr!=end)return false;
            o.adapter=index;
        }else return false;
    }
    return !(o.smoke&&(o.large||o.adapter));
}
std::string describe(const DXGI_ADAPTER_DESC1& desc){
    char name[512]{};
    if(!WideCharToMultiByte(CP_UTF8,0,desc.Description,-1,name,sizeof(name),nullptr,nullptr))
        throw std::runtime_error("Cannot decode adapter description");
    std::ostringstream out;
    out<<"adapter="<<name<<" vendor=0x"<<std::hex<<desc.VendorId<<" device=0x"<<desc.DeviceId
       <<" luid="<<UINT(desc.AdapterLuid.HighPart)<<':'<<desc.AdapterLuid.LowPart;
    return out.str();
}
// Use the actual DXGI ordinal, including any gaps due to software entries.
ComPtr<IDXGIAdapter1> enumerate(const Options& o,DXGI_ADAPTER_DESC1& selected){
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"CreateDXGIFactory1");
    UINT found=0;
    for(UINT i=0;;++i){
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr=factory->EnumAdapters1(i,&adapter);
        if(hr==DXGI_ERROR_NOT_FOUND)break;
        check(hr,"EnumAdapters1");
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc),"GetDesc1");
        if(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
        ++found;
        if(o.list)emit("index="+std::to_string(i)+" "+describe(desc));
        if(o.adapter&&*o.adapter==i){selected=desc;return adapter;}
    }
    if(o.adapter)throw std::runtime_error("No hardware adapter with this index. Run --list-adapters.");
    emit("hardware_adapters="+std::to_string(found));
    return {};
}
void device(lf::ComputePipeline& p,const Options& o){
    DXGI_ADAPTER_DESC1 selected{};
    ComPtr<IDXGIAdapter1> chosen;
    if(o.adapter)chosen=enumerate(o,selected);
    auto type=chosen?D3D_DRIVER_TYPE_UNKNOWN:o.smoke?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE;
    D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
    check(D3D11CreateDevice(chosen.Get(),type,nullptr,0,&level,1,D3D11_SDK_VERSION,
          &p.dev,nullptr,&p.ctx),"D3D11CreateDevice");
    ComPtr<IDXGIDevice> dx;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter1> ad;
    check(p.dev.As(&dx),"DXGI device");
    check(dx->GetAdapter(&adapter),"GetAdapter");
    check(adapter.As(&ad),"DXGI adapter");
    DXGI_ADAPTER_DESC1 desc{};
    check(ad->GetDesc1(&desc),"GetDesc1");
    if(!o.smoke&&(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE))
        throw std::runtime_error("Software adapter rejected in hardware mode");
    if(chosen&&(desc.AdapterLuid.LowPart!=selected.AdapterLuid.LowPart||
               desc.AdapterLuid.HighPart!=selected.AdapterLuid.HighPart))
        throw std::runtime_error("Created device does not match selected adapter");
    emit(describe(desc)+(o.smoke?" driver=WARP software smoke":" driver=D3D11 hardware"));
    if(!o.smoke)emit(o.adapter?"selection=DXGI index "+std::to_string(*o.adapter):"selection=system default");
}

// Pre-upload a looping pan, independently translating patch and fixed reticle.
// Identical phase and inputs for every tier, including warmup.
Frames prepare(lf::ComputePipeline& p){
    Frames frames;
    std::vector<uint32_t> pixels(size_t(p.w)*p.h);
    for(UINT i=0;i<frames.size();++i){
        UINT phase=i<=4?i:8-i;
        UINT left=p.w/4+phase*6,top=p.h/3;
        for(UINT y=0;y<p.h;++y)for(UINT x=0;x<p.w;++x){
            bool patch=x>=left&&x<left+p.w/5&&y>=top&&y<top+p.h/4;
            UINT u=patch?x-left:x+phase*4,v=patch?y-top:y+phase*2;
            UINT hash=(u/5+1)*73856093u^(v/5+7)*19349663u;
            hash^=hash>>13;hash*=0x85ebca6bu;
            uint32_t rgb=(hash&0x00ffffffu)^(patch?0x00a55aa5u:0u);
            if((x==p.w/2&&y+12>=p.h/2&&y<=p.h/2+12)||
               (y==p.h/2&&x+12>=p.w/2&&x<=p.w/2+12))rgb=0xffffffu;
            pixels[size_t(y)*p.w+x]=0xff000000u|rgb;
        }
        auto& frame=frames[i];
        frame=lf::create_local(p.dev.Get(),p.w,p.h);
        if(!frame)throw std::runtime_error("Input texture allocation failed");
        p.ctx->UpdateSubresource(frame->texture.Get(),0,nullptr,pixels.data(),4*p.w,0);
    }
    return frames;
}

// Four pairs can run before draining. No waits or allocations between the
// first and last marker of a pair. Only this offline executable drains batches.
void drain(ID3D11DeviceContext* ctx,ID3D11Query* done){
    ctx->End(done);ctx->Flush();
    const ULONGLONG start=GetTickCount64();
    for(;;){
        HRESULT hr=ctx->GetData(done,nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        check(hr,"Batch event");
        if(hr==S_OK)return;
        if(GetTickCount64()-start>15000)throw std::runtime_error("GPU batch timeout");
        Sleep(1);
    }
}
std::pair<double,double> summary(std::vector<double> v){
    std::sort(v.begin(),v.end());
    size_t n=v.size();
    return {(v[(n-1)/2]+v[n/2])*0.5,v[(95*n+99)/100-1]};
}
template<bool FullCleanup>
void measure(lf::ComputePipeline& p,const Frames& frames,UINT tier,UINT warm,UINT count){
    ComPtr<ID3D11Query> done;
    D3D11_QUERY_DESC d{D3D11_QUERY_EVENT,0};
    check(p.dev->CreateQuery(&d,&done),"Batch query");
    std::array<lf::PairTimer,4> timers;
    std::vector<Row> results;
    results.reserve(count);
    p.clear_pair();p.previous=frames.front();
    for(UINT base=0;base<warm+count;base+=4){
        for(UINT i=0;i<4;++i){
            const UINT id=base+i+1;
            p.current=frames[id%frames.size()];
            timers[i].begin(p.dev.Get(),p.ctx.Get(),id,tier,true);
            p.dispatch<FullCleanup>(tier,0,timers[i]);
            p.advance();
        }
        drain(p.ctx.Get(),done.Get());
        for(UINT i=0;i<4;++i){
            auto& timer=timers[i];
            timer.poll(p.ctx.Get());
            if(base<warm||timer.completed!=base+i+1||timer.profile!=tier)continue;
            Row row{};
            std::copy_n(timer.ms,7,row.begin());
            if(std::any_of(row.begin(),row.begin()+7,[](double ms){return !std::isfinite(ms)||ms<0;}))continue;
            row[7]=std::accumulate(row.begin(),row.begin()+7,0.0);
            if(row[7]>0)results.push_back(row);
        }
    }
    check(p.dev->GetDeviceRemovedReason(),"GPU device");
    emit(std::string("profile=")+names[tier]+" valid_pairs="+std::to_string(results.size())+"/"+std::to_string(count));
    for(UINT i=0;i<8;++i){
        std::ostringstream line;
        line<<"  "<<stages[i]<<" ";
        if((i==4&&tier==2)||(i==5&&tier!=0))line<<"skipped";
        else if(results.size()<count*3/4)line<<"unavailable";
        else{
            std::vector<double> column;
            for(const auto& row:results)column.push_back(row[i]);
            auto [median,p95]=summary(std::move(column));
            line<<std::fixed<<std::setprecision(4)<<"median_ms="<<median<<" p95_ms="<<p95;
        }
        emit(line.str());
    }
}
}
int main(int argc,char** argv){
    Options o;
    if(!parse(argc,argv,o)){
        std::cerr<<"Usage: larpfg-benchmark.exe --list-adapters | [--adapter N] [--1440p] [--compare-setup] | --warp-smoke [--compare-setup]\n";
        return 2;
    }
    const bool smoke=o.smoke,large=o.large;
    try{
        wchar_t path[32768]{};
        DWORD n=GetModuleFileNameW(nullptr,path,32768);
        if(!n||n>=32768)throw std::runtime_error("Cannot locate benchmark directory");
        auto file=std::filesystem::path(path).parent_path()/L"larpfg-benchmark.log";
        log_file.open(file,std::ios::app);
        if(!log_file)throw std::runtime_error("Extract to a writable directory for larpfg-benchmark.log");
        SYSTEMTIME t{};GetSystemTime(&t);
        std::ostringstream header;
        header<<"LarpFG HLSL 0.2.4 Alpha | UTC "<<t.wYear<<'-'<<t.wMonth<<'-'<<t.wDay<<' '
              <<t.wHour<<':'<<t.wMinute<<':'<<t.wSecond;
        emit(header.str());
        emit("Isolated synthetic compute only. Excludes WGC, game FPS, Present, scanout and input latency. WGC adapter may differ.");
        if(o.list){
            DXGI_ADAPTER_DESC1 unused{};
            enumerate(o,unused);
            return 0;
        }
        if(smoke)emit("WARP SOFTWARE SMOKE ONLY. No hardware results.");
        if(summary({4,2,3,1})!=std::make_pair(2.5,4.0))throw std::runtime_error("Percentile self-test failed");
        lf::ComputePipeline p;
        p.w=smoke?128:large?2560:1920;p.h=smoke?96:large?1440:1080;
        const UINT warm=smoke?4:8,count=smoke?4:64;
        device(p,o);
        emit("scene=pan-patch-hud-v1 dimensions="+std::to_string(p.w)+"x"+std::to_string(p.h)+
             " warmup="+std::to_string(warm)+" measured="+std::to_string(count)+" batch=4");
        std::string error;
        if(!p.init_compute(error))throw std::runtime_error(error);
        auto frames=prepare(p);
        if(o.compare){
            emit("Same shader bytecode, native binding cleanup comparison only. Fixed order, separate warmups.");
            emit("setup=v023-full-clear");
            for(UINT tier=0;tier<3;++tier)measure<true>(p,frames,tier,warm,count);
        }
        emit("setup=v024-pair-clear");
        for(UINT tier=0;tier<3;++tier)measure<false>(p,frames,tier,warm,count);
        emit("Benchmark complete. Results appended to larpfg-benchmark.log");
        return 0;
    }catch(const std::exception& e){
        std::cerr<<e.what()<<std::endl;
        if(log_file)log_file<<"ERROR "<<e.what()<<std::endl;
        return 1;
    }
}
