// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <array>
#include <memory>
#include <utility>

namespace qw {
// This controls WGC's minimum interval only. Source still applies the user's
// exact cap in the original timestamp domain. Never slow down an already
// faster nonzero system setting. A zero setting is WGC's system default.
struct CaptureInterval {
    Us ceiling=0,current=0,previous=0,changed=0,mean=0;
    unsigned run=0;
    bool enabled=false,fixed=false;

    Us start(unsigned cap,unsigned hz,Us before,bool fixedInterval=false){
        *this={};
        // Leave an existing sub-millisecond interval untouched even though
        // QWFG never requests one itself.
        if(before<0||(before>0&&before<10000))return before;
        const Us display=hz?period(hz):period(cap);
        ceiling=std::max<Us>(1000,std::min(display,period(cap)*3/4))*10;
        if(before>=10000)ceiling=std::min(before,ceiling);
        enabled=true;fixed=fixedInterval;
        current=ceiling;
        return current;
    }
    void gap(){previous=mean=0;run=0;}
    // Only validated raw timestamps (including cap-limited ones). Confirm
    // a new cadence before changing it, with 20% hysteresis and a 0.5 s dwell.
    std::optional<Us> observe(Us stamp,Us now){
        if(!enabled||fixed)return {};
        const Us prior=std::exchange(previous,stamp);
        const Us span=stamp-prior;
        if(!prior||span<1000||span>adaptiveMaxSpan){
            run=0;mean=0;return {};
        }
        if(!mean||span<mean*3/4||span>mean*5/4){
            mean=span;run=1;return {};
        }
        mean=(mean*7+span)/8;
        run=std::min(16u,run+1);
        if(run<16||(changed&&now-changed<500000))return {};
        const Us target=std::clamp<Us>(mean*5,10000,ceiling);
        if(target>current*4/5&&target<current*6/5)return {};
        current=target;changed=now;run=0;
        return target;
    }
};

// Serialized by Session::mutex. Two waiting leases leave room in the six
// texture pool for last/current, producer and recycling. The committed
// ticket is outside the FIFO. Capacity one implements the old mailbox.
template<class Image> struct CaptureBuffer {
    using Lease=std::shared_ptr<Image>;
    struct Entry {Lease lease; Us at=0;};
    std::array<Entry,2> entries{};
    unsigned count=0;
    const unsigned capacity;
    explicit CaptureBuffer(bool buffered):capacity(buffered?2:1){}
    Entry pop(){
        if(!count)return {};
        Entry first=std::move(entries[0]);
        if(--count)entries[0]=std::move(entries[1]);
        return first;
    }
    Entry push(Lease lease,Us now){
        Entry displaced;
        if(count==capacity)displaced=pop();
        entries[count++]={std::move(lease),now};
        return displaced;
    }
    bool behind(Us now,Us step)const{
        return count==2&&now-entries[0].at>=step;
    }
    void clear(){while(count)pop();}
};
}
