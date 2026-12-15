// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <array>
#include <ostream>

namespace qw {
// MinUpdateInterval uses 100 ns ticks. Leave a fraction of a millisecond
// before a refresh boundary. Never request zero or a sub-ms interval.
constexpr Us requestedTicks(unsigned cap){
    return (1000/std::clamp(cap,20u,144u))*10000LL;
}
constexpr bool changeInterval(bool optIn,Us before,Us target){
    return optIn && before>=0 && (before<10000 || before>target);
}
constexpr unsigned nextHudMode(unsigned current,bool direct){
    return direct?(current==2?0u:2u):(current+1)%3;
}

// Fixed, allocation-free successful Present completion-gap histogram.
// This is a host metric, not physical refresh/scanout.
struct PresentGaps {
    static constexpr std::array<Us,12> upper{4000,7000,10000,14000,17000,20000,25000,34000,50000,67000,100000,200000};
    std::array<uint64_t,upper.size()+1> counts{};
    Us worst=0;
    void add(Us dt){
        if(dt<=0)return;
        auto pos=std::lower_bound(upper.begin(),upper.end(),dt);
        ++counts[size_t(pos-upper.begin())];
        worst=std::max(worst,dt);
    }
    uint64_t total()const{uint64_t n=0;for(auto x:counts)n+=x;return n;}
    Us percentileUpper(unsigned pct)const{
        const auto n=total();
        if(!n||!pct||pct>100)return 0;
        auto rank=(n*pct+99)/100;
        for(size_t i=0;i<counts.size();++i){
            if(rank<=counts[i])return i<upper.size()?upper[i]:worst;
            rank-=counts[i];
        }
        return worst;
    }
    uint64_t over100()const{return counts[11]+counts[12];}
};
struct Cadence {
    std::array<uint64_t,7> counts{};
    void add(Us dt){
        // Fixed bins around 1/2/3/4 periods at 144 Hz, including outliers.
        ++counts[dt<=0?0:dt<3500?1:dt<10500?2:dt<17500?3:dt<24500?4:dt<31500?5:6];
    }
};
inline std::ostream& operator<<(std::ostream& o,const Cadence& c){
    for(size_t i=0;i<c.counts.size();++i)o<<(i?"/":"")<<c.counts[i];
    return o;
}
inline Cadence difference(Cadence a,const Cadence& b){
    for(size_t i=0;i<a.counts.size();++i)a.counts[i]-=b.counts[i];
    return a;
}

// The caller has already submitted a copy to the protected immediate
// context. Release can block. It only touches the producer's WGC handles.
template<class Offer,class Release>
void finishCopy(Offer offer,Release release){
    offer();
    release();
}

// Per swap chain, owner thread only. No inferred IDs for missing or
// repeated samples, and no interpolation between OS observations.
struct PresentHistory {
    struct Entry {uint32_t id=0;Id token=0;};
    std::array<Entry,128> ids{};
    uint32_t last=0,observed=0,refresh=0;
    Us sync=0;
    void reset(){*this={};}
    bool record(uint32_t id,Id token){
        if(!id||!token||id<=last){reset();return false;}
        ids[id%ids.size()]={id,token};
        last=id;
        return true;
    }
    Id observe(uint32_t id,uint32_t vblank,Us qpc,Us now){
        if(!id||!vblank||qpc<=0||qpc>now||id>last||id<observed||
           vblank<refresh||qpc<sync){reset();return 0;}
        if(id==observed||vblank==refresh)return 0;
        observed=id;refresh=vblank;sync=qpc;
        auto entry=ids[id%ids.size()];
        return entry.id==id?entry.token:0;
    }
};
constexpr unsigned markWidth=56,markHeight=12;
constexpr uint32_t markerPixel(Id token,unsigned x,unsigned y){
    // Fixed border, captured left, generated right. Three low bits of B
    // in the middle (least significant on the left).
    bool bright=false;
    if(y>=2&&y<10){
        if(x>=2&&x<14)bright=!(token&1);
        if(x>=42&&x<54)bright=token&1;
        if(x>=16&&x<40&&(x%8)<6)bright=(((token+1)/2)>>((x-16)/8))&1;
    }
    return bright?0xff989898u:0xff686868u;
}

// Aggregate RGB8 differences only. Alpha is intentionally ignored. This
// classifies a sparse sample, not the whole picture or its visual quality.
struct ContentStats {
    uint64_t pixels=0,ab=0,ag=0,bg=0;
    void add(const uint8_t* a,const uint8_t* b,const uint8_t* g){
        ++pixels;
        for(unsigned c=0;c<3;++c){
            auto delta=[](unsigned x,unsigned y){return x>y?x-y:y-x;};
            ab+=delta(a[c],b[c]);ag+=delta(a[c],g[c]);bg+=delta(b[c],g[c]);
        }
    }
    double mean(uint64_t sum)const{return pixels?double(sum)/(pixels*3):-1.;}
    const char* category()const{
        if(!pixels)return "unavailable";
        auto nearlyEqual=[&](uint64_t n){return n*10<=pixels*3;}; // <=0.1 RGB8 level
        if(nearlyEqual(ab))return "low_motion_sample";
        if(nearlyEqual(ag)||nearlyEqual(bg))return "near_endpoint_sample";
        return "distinct_sample";
    }
};
}
