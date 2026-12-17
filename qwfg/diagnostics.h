// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <algorithm>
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
// Compare against one watermark. A drained batch can consume at most one
// serial and one cap interval, even if several frames were eligible.
inline bool preferCapture(const Source& source,Us retained,Us candidate,Us now){
    auto eligible=[&](Us stamp){
        auto trial=source;
        return trial.accept(stamp,now)==Source::Take::frame;
    };
    return !eligible(retained)||(candidate>retained&&eligible(candidate));
}
constexpr unsigned nextHudMode(unsigned current,bool direct){
    return direct?(current==2?0u:2u):(current+1)%3;
}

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

// Fixed-size ring buffer for accurate presentation frame-interval percentiles
// (P50 / P95 / P99) in milliseconds without heap allocation. Returns -1 when empty.
struct FrameIntervalStats {
    static constexpr size_t kCapacity = 256;
    std::array<Us, kCapacity> samplesUs{};
    size_t count = 0;
    size_t cursor = 0;

    void reset() { *this = {}; }

    void addUs(Us dtUs) {
        if (dtUs <= 0) return;
        samplesUs[cursor] = dtUs;
        cursor = (cursor + 1) % kCapacity;
        if (count < kCapacity) ++count;
    }

    double percentileMs(double p) const {
        if (count == 0) return -1.0;
        std::array<Us, kCapacity> sorted{};
        for (size_t i = 0; i < count; ++i) sorted[i] = samplesUs[i];
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count));
        const double clampedP = std::clamp(p, 0.0, 1.0);
        const size_t idx = std::min(count - 1, static_cast<size_t>(clampedP * static_cast<double>(count - 1)));
        return static_cast<double>(sorted[idx]) / 1000.0;
    }

    double p50Ms() const { return percentileMs(0.50); }
    double p95Ms() const { return percentileMs(0.95); }
    double p99Ms() const { return percentileMs(0.99); }
};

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
