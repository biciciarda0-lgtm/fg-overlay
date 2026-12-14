// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>

namespace qw {
using Us=int64_t; // QPC microseconds, including projected WGC SystemRelativeTime
using Id=uint64_t;
struct Frame { Id id{}; Us source{}, arrival{}; };
enum class Kind {wait, real, mid, expired};
enum class Admission {seed, pressure, cadence, refresh, budget, generate, stale};
enum class Draw {ok, credit, drawing, late};
constexpr Us period(unsigned hz){return (1000000+hz/2)/hz;}
inline bool doubleRate(unsigned cap,unsigned refresh){
    // Windows can report 59, 119 or 143 for fractional modes.
    return refresh>=2*cap-1;
}

struct Source {
    Us interval, last=0, target=0;
    Id serial=0;
    explicit Source(unsigned cap):interval(period(cap)){}
    void gap(){target=0; ++serial;}
    enum class Take {frame,invalid,limited};
    Take accept(Us stamp,Us now){
        if(stamp<=0 || stamp<=last || stamp>now+1000 ||
           now-stamp>std::max<Us>(50000,2*interval)){
            gap();return Take::invalid;
        }
        last=stamp;
        if(target && stamp+interval/12<target)return Take::limited;
        // Keep phase under small jitter, never catch up in a burst after a stall.
        if(!target || stamp-target>=interval/2)target=stamp;
        target+=interval;
        ++serial;
        return Take::frame;
    }
};

// Exactly one ordered output ticket. The worker's result is identified by B.
// A worker completion cannot itself advance the presentation cursor.
struct Plan {
    Us step,refreshStep,midDue=0,cutoff=0,realDue=0,expiry=0,retry=0;
    Us cost=0,costAt=0,cool=0;
    unsigned failures=0,backoff=0;
    Frame last{}, pending{};
    bool mid=false,creditMissing=false,enabled,stopped=false,afterMid=false;
    explicit Plan(unsigned cap,unsigned hz,bool x2):
        step(period(cap)),refreshStep(period(hz?hz:cap)),enabled(x2&&doubleRate(cap,hz)){}
    void reset(){
        last={};pending={};mid=creditMissing=afterMid=false;
        retry=cost=cool=costAt=0; failures=backoff=0;
    }
    void stop(){reset();stopped=true;}
    void sample(Us duration,Us now){
        if(duration<=0)return;
        cost=std::max(duration,cost*3/4);costAt=now;
    }
    void pressure(Us now){
        if(++failures>=2)cool=now+std::max<Us>(100000,step*4);
    }
    Admission take(Frame f,Us now,bool workerFree){
        if(stopped||!f.id||f.source<=0||f.source>now+1000||
           now-f.source>std::max<Us>(50000,step*2)||
           f.id<=std::max(last.id,pending.id)||f.source<=std::max(last.source,pending.source))
            return Admission::stale;
        bool replacing=pending.id!=0;
        if(replacing)pressure(now);
        pending=f;mid=afterMid=false;
        expiry=f.source+std::max<Us>(50000,step*2);
        realDue=now;
        if(!last.id)return Admission::seed;
        if(!enabled)return Admission::refresh;
        if(replacing || !workerFree || creditMissing || retry>now || now<cool)return Admission::pressure;
        Us delta=f.source-last.source;
        Us host=f.arrival-last.arrival;
        if(f.id!=last.id+1 || delta<step*2/3 || delta>step*3/2 ||
           host<step/2 || host>step*7/4)return Admission::cadence;
        // Base pacing on the source interval. Bound host lag and compressed
        // callbacks. Leave room for real even on a late or jittery tick.
        Us span=std::min({step,delta,host});
        Us anchor=std::min(f.arrival,f.source+step/2);
        midDue=anchor+span/4;
        cutoff=midDue+span/5;
        Us estimate=now-costAt<350000 ? cost : 0;
        if(now+std::max<Us>(800,estimate+350)>=cutoff)return Admission::budget;
        realDue=midDue+span/2;
        mid=true;
        return Admission::generate;
    }
    void dropMid(Us now){
        if(mid){pressure(now);mid=false;realDue=now;}
    }
    void grant(){creditMissing=false;}
    Kind action(Us now,Id completed){
        if(stopped||!pending.id)return Kind::wait;
        if(now>=expiry){pending={};mid=false;afterMid=false;return Kind::expired;}
        if(mid&&now>=cutoff)dropMid(now);
        if(creditMissing||now<retry)return Kind::wait;
        if(mid)return now>=midDue && completed==pending.id?Kind::mid:Kind::wait;
        return now>=realDue?Kind::real:Kind::wait;
    }
    Us sleep(Us now)const{
        Us until=now+8000;
        if(pending.id){
            until=std::min(until,expiry);
            if(mid)until=std::min(until,cutoff);
            if(!creditMissing){
                Us due=std::max(retry,mid?midDue:realDue);
                if(due>now)until=std::min(until,due);
                // If due but the worker has not finished, its event wakes us.
            }
        }
        return std::clamp<Us>(until-now,150,8000);
    }
    void result(Kind k,Draw r,Us now){
        if(r==Draw::credit){creditMissing=true;return;}
        if(r==Draw::drawing){
            backoff=std::clamp(backoff*2,1u,8u);
            retry=now+1000*backoff;return;
        }
        retry=backoff=0;
        if(r==Draw::late){
            if(k==Kind::mid)dropMid(now);
            else {pending={};afterMid=false;}
            return;
        }
        if(k==Kind::mid){
            mid=false;afterMid=true;
            // A delayed Present must not manufacture a second immediate
            // slot. Keep the original deadline if it still has headroom.
            realDue=std::max(realDue,now+std::min(step/4,refreshStep/2));
        }else{
            if(afterMid){failures=0;cool=0;}
            last=pending; pending={};afterMid=false;
        }
    }
};

inline bool compatibleLuid(bool valid,const void* a,const void* b){
    return valid&&std::memcmp(a,b,8)==0;
}
struct Import {
    bool importable,compatible,sample;
    unsigned maxW,maxH;
    bool accepts(unsigned w,unsigned h)const{
        return importable&&compatible&&sample&&w>=64&&h>=64&&w<=maxW&&h<=maxH;
    }
};
inline int memoryIndex(uint32_t image,uint32_t handle,uint32_t local){
    uint32_t mask=image&handle&local;
    for(unsigned i=0;i<32;++i)if(mask&(1u<<i))return int(i);
    return -1;
}
struct Keys {
    uint64_t acquire[3],release[3];
    explicit Keys(bool cached):acquire{cached?0u:1u,1,0},release{0,0,1}{}
};
}
