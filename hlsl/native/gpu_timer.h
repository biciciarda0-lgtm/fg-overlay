#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
namespace lf {
// Fixed-size timestamp ring. Never wait for GPU results or flush to read them.
class GpuTimer {
    using Query=Microsoft::WRL::ComPtr<ID3D11Query>;
    struct Slot { Query disjoint,start,end; bool pending=false; unsigned long long sequence=0; unsigned tag=0; };
    std::array<Slot,4> slots;
    bool initialized=false,disabled=false;
    unsigned long long seq=0,last_seq=0;
    double last=-1; unsigned last_tag=0;
public:
    unsigned long long sequence() const {return last_seq;}
    double latest() const {return last;}
    unsigned sample_tag() const {return last_tag;}
    double poll(ID3D11DeviceContext* ctx) {
        for(auto& s:slots) if(s.pending) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            UINT64 a=0,b=0;
            const UINT flag=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            HRESULT rd=ctx->GetData(s.disjoint.Get(),&d,sizeof(d),flag);
            if(rd==S_FALSE)continue;
            if(FAILED(rd)){s.pending=false;continue;}
            HRESULT ra=ctx->GetData(s.start.Get(),&a,sizeof(a),flag);
            HRESULT rb=ctx->GetData(s.end.Get(),&b,sizeof(b),flag);
            if(FAILED(ra)||FAILED(rb)){s.pending=false;continue;}
            if(ra!=S_OK||rb!=S_OK) continue;
            s.pending=false;
            if(s.sequence>last_seq){last_seq=s.sequence;last_tag=s.tag;last=(!d.Disjoint&&d.Frequency&&b>=a)?1000.0*double(b-a)/double(d.Frequency):-1;}
        }
        return last;
    }
    // Both copy paths poll once immediately before calling this method.
    int begin_after_poll(ID3D11Device* dev,ID3D11DeviceContext* ctx,unsigned tag=0,UINT64 pair=0) {
        if(disabled) return -1;
        if(!initialized){
            for(auto& s:slots){
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
                if(FAILED(dev->CreateQuery(&d,&s.disjoint))){disabled=true;return -1;}
                d.Query=D3D11_QUERY_TIMESTAMP;
                if(FAILED(dev->CreateQuery(&d,&s.start))||FAILED(dev->CreateQuery(&d,&s.end))){disabled=true;return -1;}
            }
            initialized=true;
        }
        for(int i=0;i<int(slots.size());++i)if(!slots[i].pending){
            auto& s=slots[i];s.sequence=pair?pair:++seq;s.tag=tag;
            ctx->Begin(s.disjoint.Get());ctx->End(s.start.Get());return i;
        }
        return -1;
    }
    void end(ID3D11DeviceContext* ctx,int i){
        if(i<0) return;
        auto& s=slots[i];ctx->End(s.end.Get());ctx->End(s.disjoint.Get());s.pending=true;
    }
};
}

namespace lf {
// One outstanding sample. Eight boundaries share one frequency and pair ID.
// Never overwrite an unread batch or wait for the driver to return it.
class PairTimer {
    using Query=Microsoft::WRL::ComPtr<ID3D11Query>;
    Query disjoint;
    std::array<Query,8> ticks;
    bool disabled=false,pending=false,recording=false;
    UINT64 id=0;
    UINT tier=0;
public:
    bool outstanding() const {return pending;}
    UINT64 completed=0;
    UINT profile=~0u;
    double ms[7]={-1,-1,-1,-1,-1,-1,-1};
    void begin(ID3D11Device* dev,ID3D11DeviceContext* ctx,UINT64 pair,UINT mode,bool every_pair=false){
        if(disabled||pending||(!every_pair&&mode==tier&&(pair-1)%4!=0))return;
        if(!disjoint){
            D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
            if(FAILED(dev->CreateQuery(&d,&disjoint))){disabled=true;return;}
            d.Query=D3D11_QUERY_TIMESTAMP;
            for(auto& t:ticks)if(FAILED(dev->CreateQuery(&d,&t))){disabled=true;return;}
        }
        tier=mode;id=pair;recording=true;
        ctx->Begin(disjoint.Get());mark(ctx,0);
    }
    void mark(ID3D11DeviceContext* ctx,UINT i){
        if(!recording)return;
        ctx->End(ticks[i].Get());
        if(i==7){ctx->End(disjoint.Get());pending=true;recording=false;}
    }
    void poll(ID3D11DeviceContext* ctx){
        if(!pending)return;
        constexpr UINT flags=D3D11_ASYNC_GETDATA_DONOTFLUSH;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
        HRESULT hr=ctx->GetData(disjoint.Get(),&d,sizeof(d),flags);
        if(hr==S_FALSE)return;
        UINT64 t[8]{};
        bool valid=hr==S_OK&&!d.Disjoint&&d.Frequency;
        for(UINT i=0;valid&&i<8;++i){
            hr=ctx->GetData(ticks[i].Get(),&t[i],sizeof(t[i]),flags);
            if(hr==S_FALSE)return;
            valid=hr==S_OK&&(!i||t[i]>=t[i-1]);
        }
        for(UINT i=0;i<7;++i)ms[i]=valid?1000.0*double(t[i+1]-t[i])/d.Frequency:-1;
        profile=tier;completed=id;pending=false;
    }
};
}
