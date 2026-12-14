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
    unsigned long long sample_sequence() const {return last_seq;}
    unsigned sample_tag() const {return last_tag;}
    double poll(ID3D11DeviceContext* ctx) {
        for(auto& s:slots) if(s.pending) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            UINT64 a=0,b=0;
            const UINT flag=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            HRESULT rd=ctx->GetData(s.disjoint.Get(),&d,sizeof(d),flag);
            HRESULT ra=ctx->GetData(s.start.Get(),&a,sizeof(a),flag);
            HRESULT rb=ctx->GetData(s.end.Get(),&b,sizeof(b),flag);
            if(FAILED(rd)||FAILED(ra)||FAILED(rb)){s.pending=false;continue;}
            if(rd!=S_OK||ra!=S_OK||rb!=S_OK) continue;
            s.pending=false;
            if(s.sequence>last_seq){last_seq=s.sequence;last_tag=s.tag;last=(!d.Disjoint&&d.Frequency&&b>=a)?1000.0*double(b-a)/double(d.Frequency):-1;}
        }
        return last;
    }
    int begin(ID3D11Device* dev,ID3D11DeviceContext* ctx,unsigned tag=0,UINT64 pair=0) {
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
        poll(ctx);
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
