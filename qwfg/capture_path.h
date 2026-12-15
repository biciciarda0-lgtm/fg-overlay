// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <array>
#include <utility>

namespace qw {
struct WgcOption {bool paced,trace,buffered;};
constexpr WgcOption wgcOption(unsigned index){
    return {bool(index&1),bool(index&2),bool(index&4)};
}
constexpr unsigned wgcBuffers(bool buffered){return buffered?4u:3u;}

// Single consumer, possibly concurrent callbacks. Claim the first outstanding
// notification before signaling. The consumer clears the latch BEFORE polling
// WGC so arrivals racing the drain always have another chance to wake it.
struct NoticeLatch {
    std::atomic<Us> first{-1};
    std::atomic<uint64_t> count{0},merged{0};
    bool notify(Us now,bool buffered){
        count.fetch_add(1,std::memory_order_relaxed);
        Us empty=-1;
        if(first.compare_exchange_strong(empty,now))return true;
        merged.fetch_add(1,std::memory_order_relaxed);
        return !buffered;
    }
    Us take(){return first.exchange(-1);}
};

// Producer-local ownership. Move out before Close so a failed Close cannot
// trigger a retry on unwind. Normal-path errors propagate to Session::protect.
template<class Handle>
struct CaptureFrame {
    Handle value{nullptr};
    CaptureFrame()=default;
    explicit CaptureFrame(Handle h):value(std::move(h)){}
    CaptureFrame(const CaptureFrame&)=delete;
    CaptureFrame& operator=(const CaptureFrame&)=delete;
    ~CaptureFrame() noexcept {
        try{if(value)value.Close();}catch(...){}
    }
    template<class Clock> Us close(Clock clock){
        auto frame=std::exchange(value,Handle{nullptr});
        Us start=clock();
        frame.Close();
        return clock()-start;
    }
};
struct Retirement {
    Us release=0,closeOnly=0,combined=0;
};
template<class Handle,class Release,class Clock>
Retirement retireCapture(CaptureFrame<Handle>& frame,Release release,Clock clock){
    Us start=clock();
    release();
    Us released=clock();
    Us closeOnly=frame.close(clock);
    return {released-start,closeOnly,clock()-start};
}

struct Drain {
    unsigned count=0;
    Us callbackDelay=-1,discardClose=0;
};
// At most two frames held. Only the final frame reaches timestamp evaluation.
template<class Handle,class Poll,class Clock>
Drain drainLatest(CaptureFrame<Handle>& latest,unsigned limit,Us notice,Poll poll,Clock clock){
    Drain d;
    while(d.count<limit){
        CaptureFrame<Handle> next(poll());
        if(!next.value)break;
        if(!d.count){
            Us dequeued=clock();
            if(notice>=0&&notice<=dequeued)d.callbackDelay=dequeued-notice;
        }else d.discardClose+=latest.close(clock);
        latest.value=std::move(next.value);
        ++d.count;
    }
    return d;
}

inline const char* deliveryName(Delivery hint){
    switch(hint){
        case Delivery::producerBusy:return "producer_busy";
        case Delivery::lateNotice:return "late_notice";
        case Delivery::unclear:return "unclear";
        default:return "none";
    }
}
// Descriptive only. Compare with recent focused raw intervals, never infer
// game cadence from the cap. A callback is a batch hint, not a frame ID.
struct DeliveryHistory {
    std::array<Us,3> spans{};
    unsigned samples=0;
    bool valid=false;
    Delivery observe(const CaptureEvidence& c,bool usable,Us notice,Us priorEnd){
        if(!usable||c.interrupted){
            *this={};
            return Delivery::normal;
        }
        bool pair=valid;
        valid=true;
        if(!pair||c.rawSpan<=0||c.hostSpan<=0)return Delivery::normal;
        Us baseline=*std::max_element(spans.begin(),spans.end());
        bool longSpan=samples>=spans.size()&&c.rawSpan>baseline+baseline/2;
        spans[samples++%spans.size()]=c.rawSpan;
        if(!longSpan)return Delivery::normal;
        if(c.callbackDelay<0||c.batch!=1||c.hostSpan<=baseline||!priorEnd)
            return Delivery::unclear;
        if(notice>=priorEnd-c.priorWork&&notice<priorEnd&&
           priorEnd-notice>=baseline/2&&c.callbackDelay>=priorEnd-notice)
            return Delivery::producerBusy;
        if(notice>=priorEnd&&notice-priorEnd>=baseline+baseline/2&&
           c.wait>=baseline&&c.priorWork<=baseline/4&&c.callbackDelay<=baseline/4&&
           c.drain<=baseline/4)return Delivery::lateNotice;
        return Delivery::unclear;
    }
};
}
