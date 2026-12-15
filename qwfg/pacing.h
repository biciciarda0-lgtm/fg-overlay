// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <optional>

namespace qw {
using Us=int64_t; // QPC microseconds, including projected WGC SystemRelativeTime
using Id=uint64_t;
// Capture evidence is diagnostic only; never use it to relax clock/sequence gates.
struct CaptureEvidence {
    Us rawSpan=0,hostSpan=0,wait=0,priorClose=0,priorWork=0,drain=0;
    unsigned batch=0;
    bool jumped=false,interrupted=false;
};
struct Frame { Id id{}; Us source{}, arrival{}; bool trusted=true; CaptureEvidence capture{}; bool earlyClock=false; };
enum class Kind {wait, real, mid, expired};
enum class Admission {seed, pressure, cadence, refresh, budget, generate, stale};
enum class Skip {none,replace,worker,credit,retry,cooldown,sequence,sourceFast,sourceSlow,
                 hostFast,hostSlow,budget,clock,pacing,presentPressure,count};
enum class Draw {ok, credit, drawing, late};
constexpr Us period(unsigned hz){return (1000000+hz/2)/hz;}
inline bool doubleRate(unsigned cap,unsigned refresh){
    // Windows can report 59, 119 or 143 for fractional modes.
    return refresh>=2*cap-1;
}

// Single producer gives each accepted frame a unique ID across focus resets.
// Only publish under the same mutex as cancel and arm. The worker can check
// wanted without holding that mutex while recording/draining a job.
struct Completion { Id ready=0,rejected=0; };
struct Publication {
    std::atomic<Id> wanted{0};
    Id ready=0,rejected=0;
    void arm(Id id){ready=rejected=0;wanted=id;}
    void cancel(){arm(0);}
    bool accepts(Id id)const{return id!=0 && wanted.load()==id;}
    bool finish(Id id,bool timely){
        if(!accepts(id))return false;
        ready=timely?id:0;
        rejected=timely?0:id;
        return true;
    }
};
// SystemRelativeTime is a WinRT TimeSpan (100 ns), already on the QPC clock.
// Bound modest positive skew by deferring the real, never shifting the clock.
inline Us qpcUs(Us ticks,Us freq){
    return ticks/freq*1000000+(ticks%freq)*1000000/freq;
}
inline Us wgcUs(Us ticks){return ticks/10;}
// A conservative host-side midpoint spacing guard, not a scanout clock.
// Half a display period leaves normal X2 cadence unchanged.
constexpr Us minPresentGap(unsigned hz){return hz?period(hz)/2:0;}
inline Us maxAge(Us step){return std::max<Us>(50000,2*step);}
constexpr Us adaptiveMaxSpan=50000; // no interpolation across stalls below 20 Hz
constexpr Us adaptiveRetry=1000000; // at most one overload probe per second
constexpr Us transientRetry=250000; // first unqualified excursion
constexpr Us stableRetry=100000; // one early probe after a proven cheap run
constexpr unsigned stableSamples=6;
constexpr Us presentHistoryAge=250000;
inline unsigned autoCap(unsigned hz){return std::clamp((hz+1)/2,20u,144u);}
inline Us maxLead(Us step){return std::min<Us>(8000,step/2);}
// Alpha 2.5 bounded real-only allowance for coherent slightly early WGC stamps.
inline Us earlyRealLead(Us step){return std::min<Us>(12000,maxLead(step)+3500);}
inline bool inFocusEpoch(const Frame& f,Us since){return f.source>=since && f.arrival>=since;}
inline bool hideIdle(Us last,Us now){return last && now-last>=250000;}
struct Source {
    Us interval,last=0,target=0,accepted=0;
    Id serial=0;
    bool interrupted=false,trusted=true,jumped=false;
    bool adaptive,clockRecovery;
    bool earlyClock=false;
    Us clockStamp=0,clockArrival=0;
    unsigned clockRun=0;
    enum class Take {frame,invalid,limited};
    enum class Reject {none,zero,duplicate,backward,future,old};
    Reject reason=Reject::none;
    unsigned bad=0;
    explicit Source(unsigned cap,bool dynamic=false,bool recoverClock=false):interval(period(cap)),adaptive(dynamic),clockRecovery(dynamic&&recoverClock){}
    void gap(){interrupted=true;target=0;clockStamp=clockArrival=0;clockRun=0;earlyClock=false;}
    Take reject(Reject why){
        reason=why;
        if(clockRecovery){clockStamp=clockArrival=0;clockRun=0;earlyClock=false;}
        if(why!=Reject::duplicate && why!=Reject::backward && bad<3)++bad;
        return Take::invalid;
    }
    Take accept(Us stamp,Us now){
        reason=Reject::none;jumped=earlyClock=false;
        // Never let a rejected timestamp poison the watermark or cap phase.
        if(stamp<=0)return reject(Reject::zero);
        if(stamp==last)return reject(Reject::duplicate);
        if(stamp<last)return reject(Reject::backward);
        const Us raw=stamp-clockStamp,host=now-clockArrival;
        const bool coherent=clockStamp&&clockArrival&&raw>=interval*2/3&&host>=interval*2/3&&
            raw<=adaptiveMaxSpan&&host<=adaptiveMaxSpan&&
            std::max(raw,host)-std::min(raw,host)<=maxLead(interval);
        if(stamp>now+maxLead(interval)){
            if(!clockRecovery||clockRun<3||!coherent||stamp>now+earlyRealLead(interval))
                return reject(Reject::future);
            earlyClock=true; // retain original stamp, never interpolate this pair
        }
        if(now-stamp>=maxAge(interval))return reject(Reject::old);
        if(clockRecovery){
            clockRun=coherent?std::min(3u,clockRun+1):1u;
            clockStamp=stamp;clockArrival=now;
        }
        last=stamp;
        if(target && stamp+interval/12<target)return Take::limited;
        // Only a confirmed break in accepted timestamps or a lost lease/focus
        // creates a sequence hole. Never replay old frames after a clock jump.
        jumped=accepted && stamp-accepted>(adaptive?adaptiveMaxSpan:interval*3/2);
        if(jumped)target=0;
        if(serial && (jumped||interrupted))++serial;
        interrupted=false;
        // A bounded lead is common on WGC. Plan checks the two clocks
        // together once there is a pair. Never rewrite either timestamp.
        trusted=bad<3&&!earlyClock;
        bad=0;accepted=stamp;
        if(!target || stamp-target>=interval/2)target=stamp;
        target+=interval;
        ++serial;
        return Take::frame;
    }
};

// A1 uses WGC's QPC domain. Only admission may set the phase of a
// ticket. Keep the largest recent capture lead, relaxing by 125 us per
// input. A rising lead needs immediate headroom before the next callback.
struct RealPhase {
    static constexpr Us limit=12000;
    Us lead=0,offset=0;
    // Only widen after a run of comparable source/arrival intervals.
    // A compressed or discontinuous interval immediately withdraws this
    // evidence. This avoids treating the display-derived cap as game FPS.
    Us cadence=0,candidate=0;
    unsigned cadenceRun=0;
    static constexpr unsigned confirmCadence=8;
    bool missed=false;
    const char* event="off";
    Us plan(Frame f,Frame last,Us step,Us now,Us lastEnd,Us gap,
            bool replacement,bool overload){
        bool seed=!last.id;
        Us skew=(f.source-f.arrival)-(last.source-last.arrival);
        bool swing=(f.source>f.arrival||last.source>last.arrival)&&
                   (skew>maxLead(step)||skew < -maxLead(step));
        bool broken=!f.trusted||(!seed&&(!last.trusted||f.id!=last.id+1||
                    swing||f.source-last.source>adaptiveMaxSpan||f.arrival<=last.arrival));
        bool recover=missed||replacement||broken;
        event=replacement?"replace":broken?"discontinuity":missed?"miss":
              seed?"seed":overload?"overload":"track";
        missed=false;
        lead=std::max({Us(0),f.source-f.arrival,recover||seed?Us(0):lead-125});
        Us span=seed||broken?0:std::min(f.source-last.source,f.arrival-last.arrival);
        if(recover||seed||span<step||span>adaptiveMaxSpan){
            cadence=candidate=0;cadenceRun=0;
        }else{
            Us tolerance=std::max<Us>(1000,candidate/12);
            if(!candidate||(span>candidate+tolerance||span<candidate-tolerance)){
                cadence=0;candidate=span;cadenceRun=1;
            }else{
                // Conservative lower envelope, never extrapolate beyond
                // the observed interval. Confirm again after a step change.
                candidate=std::min(candidate,span);
                cadenceRun=std::min(confirmCadence,cadenceRun+1);
                if(cadenceRun==confirmCadence)cadence=candidate;
            }
        }
        Us target=std::max<Us>(0,std::min(limit,step*3/4)-lead);
        if(cadence>step){
            // Real phase is source-relative; the observed WGC arrival lead
            // is part of the usable window, not extra post-source latency.
            // Preserve the 12 ms source-relative cap. The optional midpoint
            // still cannot extend its original cutoff or the real deadline.
            // Keep room for the next cap-rate arrival if FPS suddenly
            // rises; a longer observed period is not a guaranteed next one.
            constexpr Us nextArrivalGuard=1250;
            target=std::max<Us>(0,std::min({limit,cadence*3/4-lead,
                                            step-nextArrivalGuard-lead}));
        }
        // Reset after genuine real-output loss. Slew back over at most
        // 12 healthy tickets. No attempt to catch up missed slots.
        if(recover)offset=0;
        else if(overload)offset=std::max<Us>(0,offset-1000);
        else offset=seed?target:std::min(target,offset+1000);
        return std::max({now,f.source+offset,lastEnd+gap});
    }
};

// A2 is opt-in on the Legacy timeline. No inference from skipped jobs.
// The peak of the last six cheap published jobs is a separate bound for
// ONE recovery attempt. The normal high estimate and backoff stay intact.
struct BudgetRecovery {
    Us recent[stableSamples]{},peak=0,spikeAt=0;
    unsigned count=0,cursor=0,goodReals=0;
    void observe(Us duration,Us budget,Us now,bool fresh,bool expensive,bool published){
        if(!fresh)*this={};
        if(expensive){
            peak=0;
            if(count==stableSamples&&budget>0&&duration<=budget*3)
                for(Us x:recent)peak=std::max(peak,x);
            spikeAt=now;count=cursor=goodReals=0;
        }else if(published&&budget>0&&duration+350<=budget*2/3){
            peak=0;
            recent[cursor]=duration;
            cursor=(cursor+1)%stableSamples;
            count=std::min(stableSamples,count+1);
        }else *this={};
    }
    bool qualifies(Us now,Us window,Us budget,Us present,Us span,Us host)const{
        return peak&&goodReals>=2&&now-spikeAt>=40000&&now-spikeAt<stableRetry&&
               (peak+700)*3<=window*2&&window>=budget*7/8&&
               present>0&&present<=window/3&&std::max(span,host)<=std::min(span,host)*9/8;
    }
};

// A2.3: one bounded probe after a credible isolated worker-cost excursion.
// Preserve the expensive sample and ordinary A2 backoff. Never extend a
// generation cutoff, ignore a slow presenter or interpolate across an ID hole.
struct SpikeRecovery {
    static constexpr unsigned history=4;
    Us samples[history]{},peak=0,at=0,last=0,probeAt=0;
    unsigned count=0,cursor=0,goodReals=0;
    bool fitOutlier=false;
    void clear(){count=cursor=goodReals=0;peak=at=last=0;fitOutlier=false;}
    void observe(Us duration,Us budget,Us end,bool published){
        if(!last||end<=last||end-last>180000)clear();
        last=end;
        Us recentPeak=0;
        for(unsigned i=0;i<count;++i)recentPeak=std::max(recentPeak,samples[i]);
        // A slow result that still fit a long window can block the next
        // shorter one. Treat both fitting and overrun outliers the same.
        if(count==history&&recentPeak&&budget>0&&duration<=30000&&
           duration>=recentPeak*2+1000&&(published||duration+350>=budget)&&
           (!probeAt||end-probeAt>=150000)){
            peak=recentPeak;at=end;count=cursor=goodReals=0;fitOutlier=published&&duration+350<budget;
        }else if(published&&budget>0&&duration+700<=budget*2/3){
            peak=at=0;goodReals=0;fitOutlier=false;
            samples[cursor]=duration;cursor=(cursor+1)%history;
            count=std::min(history,count+1);
        }else clear();
    }
    void real(bool timely){
        if(!timely)clear();
        else if(peak)goodReals=std::min(2u,goodReals+1);
    }
    bool qualifies(Us now,Us available,Us present,Us span,Us host)const{
        return peak&&goodReals>=(fitOutlier?1u:2u)&&now-at>=(fitOutlier?15000:35000)&&now-at<180000&&
               (!probeAt||now-probeAt>=250000)&&
               available>=4500&&(peak+1000)*3<=available*2&&
               present>0&&present<=std::min<Us>(2500,available/3)&&
               std::max(span,host)<=std::min(span,host)*9/8;
    }
    void consume(Us now){clear();probeAt=now;}
};

// A2.5: narrowly scoped retry for a modest isolated deadline miss.
// A fresh run of three successful jobs is required for each attempt.
// Do not decay the expensive estimate, extend cutoff, or shorten sustained
// overload backoff. Real-only traffic must remain timely during recovery.
struct MildRecovery {
    static constexpr unsigned history=3;
    Us samples[history]{},peak=0,at=0,last=0,probeAt=0;
    unsigned count=0,cursor=0,goodReals=0;
    void clear(){count=cursor=goodReals=0;peak=at=last=0;}
    void observe(Us duration,Us budget,Us end,bool published){
        if(!last||end<=last||end-last>150000)clear();
        last=end;
        if(budget>=6000&&duration+350>=budget&&duration*5<=budget*7&&count==history&&
           (!probeAt||end-probeAt>=300000)){
            Us recent=0;
            for(Us value:samples)recent=std::max(recent,value);
            if((recent+1000)*5<=budget*4){
                peak=recent;at=end;count=cursor=goodReals=0;return;
            }
        }
        if(published&&budget>=6000&&duration+350<budget){
            peak=at=0;goodReals=0;
            samples[cursor]=duration;cursor=(cursor+1)%history;count=std::min(history,count+1);
        }else clear();
    }
    void real(bool timely){
        if(!timely)clear();
        else if(peak)goodReals=std::min(3u,goodReals+1);
    }
    bool qualifies(Us now,Us available,Us present,Us span,Us host)const{
        return peak&&goodReals>=3&&now-at>=75000&&now-at<220000&&
               (!probeAt||now-probeAt>=300000)&&available>=6000&&
               (peak+1000)*5<=available*4&&present>0&&present<=std::min<Us>(2500,available/3)&&
               std::max(span,host)<=std::min(span,host)*9/8;
    }
    void consume(Us now){clear();probeAt=now;}
};

struct BudgetDecision {
    Us age=-1,estimate=0,slack=0,present=0;
    const char* reason="not_evaluated";
};

// A2.1 observes the input stream, independently of the last displayed real.
// A long previous interval is NOT a prediction of the next arrival. A
// bounded lower envelope prevents e.g. a 41.7 -> 20.8 ms cadence from
// scheduling the current real after the already-arriving next source.
struct CadenceGuard {
    static constexpr unsigned history=8;
    Frame previous{};
    Us samples[history]{};
    unsigned count=0,cursor=0;
    Us observe(Frame f,Us minimum,Us maxSkew){
        const Frame old=previous;
        previous=f;
        const Us source=f.source-old.source,host=f.arrival-old.arrival;
        const Us span=std::min(source,host);
        if(!old.id||!old.trusted||!f.trusted||f.id!=old.id+1||
           span<minimum||std::max(source,host)>adaptiveMaxSpan||
           std::max(source,host)-span>maxSkew){
            count=cursor=0;return 0;
        }
        samples[cursor]=span;cursor=(cursor+1)%history;
        count=std::min(history,count+1);
        Us floor=samples[0];
        for(unsigned i=1;i<count;++i)floor=std::min(floor,samples[i]);
        return floor;
    }
};
// A2.2 enables the early real deadline only for a confirmed mixed cadence.
// Separate source timestamps (classify cadence) from host arrival jitter
// (estimate a conservative next-arrival bound). A single short callback
// must not permanently shrink the regular high-rate budget.
struct MixedCadence {
    static constexpr unsigned history=8;
    Frame previous{};
    Us sourceSamples[history]{},arrivalSamples[history]{};
    unsigned count=0,cursor=0;
    Us average=0,lastValid=0;
    Us observe(Frame f,Us minimum,Us maxSkew,Us refreshSpan){
        const Frame old=previous;previous=f;
        const Us source=f.source-old.source,host=f.arrival-old.arrival;
        const Us span=std::min(source,host);
        if(!old.id||!old.trusted||!f.trusted||f.id!=old.id+1||
           span<minimum||std::max(source,host)>adaptiveMaxSpan||
           std::max(source,host)-span>maxSkew){
            // Don't interpolate through a discontinuity. Brief dropped
            // callbacks may retain the cadence *classification* only,
            // never a pending ticket or a previous-frame deadline.
            if(!old.id||!old.trusted||!f.trusted||span<=0||
               std::max(source,host)>100000||f.id-old.id>3||!lastValid||f.arrival-lastValid>180000||
               std::max(source,host)-span>maxSkew){
                count=cursor=0;average=lastValid=0;
            }
            return 0;
        }
        if(lastValid&&f.arrival-lastValid>180000)count=cursor=0;
        lastValid=f.arrival;
        sourceSamples[cursor]=source;arrivalSamples[cursor]=span;
        cursor=(cursor+1)%history;count=std::min(history,count+1);
        average=0;for(unsigned i=0;i<count;++i)average+=sourceSamples[i];
        average/=count;
        if(count<4||average*10<refreshSpan*19)return 0;
        Us ordered[history]{};
        std::copy_n(sourceSamples,count,ordered);std::sort(ordered,ordered+count);
        // Second-lowest/second-highest reject one isolated excursion.
        const Us shortSpan=ordered[1],longSpan=ordered[count-2];
        if(longSpan*100<shortSpan*155||average*100<shortSpan*130)return 0;
        Us shortArrival[history]{};unsigned n=0;
        for(unsigned i=0;i<count;++i)
            if(sourceSamples[i]*100<=shortSpan*115)shortArrival[n++]=arrivalSamples[i];
        if(n<2)return 0;
        std::sort(shortArrival,shortArrival+n);
        return std::min(shortArrival[1],std::max(shortArrival[0],shortSpan-std::max<Us>(2000,shortSpan/8)));
    }
};
// Exactly one ordered output ticket. The worker's result is identified by B.
// A worker completion cannot itself advance the presentation cursor.
struct Plan {
    Us step,midDue=0,cutoff=0,realDue=0,expiry=0,retry=0;
    Us cost=0,costAt=0,cool=0,lastRealPresent=0;
    Us sampleEnd=0;
    Us probeDelay=transientRetry,presentCost=0,presentAt=0;
    Us healthyCost=0,sampleBudget=0;
    unsigned healthyRun=0;
    unsigned failures=0,backoff=0;
    Frame last{}, pending{};
    Skip skip=Skip::none;
    bool mid=false,creditMissing=false,enabled,stopped=false,afterMid=false;
    bool adaptive; Us refreshSpan,minMidGap;
    bool midDelayed=false,overBudget=false,recoveryProbe=false;
    RealPhase phase{};
    BudgetRecovery recovery{};
    BudgetDecision decision{};
    bool stable,a2,a21,a22,a23,a24,a25,clockRecovery;
    CadenceGuard cadenceGuard{};
    MixedCadence mixedCadence{};
    SpikeRecovery spikeRecovery{};
    MildRecovery mildRecovery{};
    Us guardFloor=0,guardAdvance=0,balancedShift=0;
    explicit Plan(unsigned cap,unsigned hz,bool x2,bool dynamic=false,bool a1=false,bool fast=false,bool guarded=false,bool balanced=false,bool stutter=false,bool deadlineGuard=false,bool recoverClock=false):
        step(period(cap)),enabled(x2&&doubleRate(cap,hz)),adaptive(dynamic),
        refreshSpan(hz?period(hz)*2:step),minMidGap(minPresentGap(hz)),stable(a1&&enabled&&dynamic),a2((fast||guarded||balanced||stutter||deadlineGuard||recoverClock)&&!stable&&enabled&&dynamic),a21(guarded&&a2),a22((balanced||stutter||deadlineGuard||recoverClock)&&a2),a23((stutter||deadlineGuard||recoverClock)&&a2),a24((deadlineGuard||recoverClock)&&a2),a25(recoverClock&&a2),clockRecovery(recoverClock&&dynamic){}
    void reset(){
        phase={};recovery={};decision={};cadenceGuard={};mixedCadence={};spikeRecovery={};mildRecovery={};guardFloor=guardAdvance=balancedShift=0;last={};pending={};mid=creditMissing=afterMid=false;
        retry=cost=cool=sampleEnd=costAt=lastRealPresent=presentCost=presentAt=0;
        probeDelay=transientRetry;overBudget=recoveryProbe=false;
        healthyCost=sampleBudget=0;healthyRun=0;
        failures=backoff=0;midDelayed=false;
    }
    void stop(){reset();stopped=true;}
    void sample(Us duration,Us now,Us available=0,bool published=true,Us finished=0){
        if(duration<=0)return;
        // Keep the real deadline, credit and fence gates unchanged. After
        // six recent low-cost samples a single spike gets one 100 ms probe;
        // uncertain or repeated overload keeps the conservative backoff.
        if(adaptive){
            Us budget=available>0?available:step*9/20;
            bool expensive=duration+350>=budget;
            bool fresh=costAt && now-costAt<transientRetry;
            const Us end=finished?finished:now;
            if(a2)recovery.observe(duration,available,end,fresh&&sampleEnd&&end>=sampleEnd&&
                                   end-sampleEnd<transientRetry,expensive,published);
            if(a23)spikeRecovery.observe(duration,available,end,published);
            if(a25)mildRecovery.observe(duration,available,end,published);
            sampleEnd=end;
            bool cheap=available>0 && duration+350<=budget*2/3;
            Us oldWindow=overBudget?probeDelay:adaptiveRetry;
            cost=now-costAt>=oldWindow||(!expensive&&overBudget)
                ?duration:std::max(duration,cost*3/4);
            if(expensive){
                if(overBudget)probeDelay=std::min(adaptiveRetry,std::max(transientRetry,probeDelay*2));
                else probeDelay=fresh&&healthyRun>=stableSamples?stableRetry:transientRetry;
                healthyRun=0;
                if(probeDelay!=stableRetry)healthyCost=0;
            }else{
                probeDelay=transientRetry;
                if(cheap){
                    if(!fresh||!healthyRun)healthyCost=duration;
                    else healthyCost=std::max(duration,healthyCost*3/4);
                    healthyRun=fresh?std::min(stableSamples,healthyRun+1):1;
                }else{healthyRun=0;healthyCost=0;}
            }
            sampleBudget=budget;
            overBudget=expensive;
        }else cost=std::max(duration,cost*3/4);
        costAt=now;
    }
    void samplePresent(Us duration,Us now){
        if(!adaptive||duration<=0)return;
        presentCost=now-presentAt>=presentHistoryAge?duration:std::max(duration,presentCost*3/4);
        presentAt=now;
    }
    void pressure(Us now){
        if(++failures>=2)cool=now+std::max<Us>(100000,step*4);
    }
    Admission take(Frame f,Us now,bool workerFree){
        const bool earlyReal=clockRecovery&&f.earlyClock&&!f.trusted&&f.arrival<=now&&
            f.source>f.arrival+maxLead(step)&&f.source<=f.arrival+earlyRealLead(step);
        if(stopped||!f.id||f.source<=0||(!earlyReal&&f.source>now+maxLead(step))||
           now-f.source>=maxAge(step)||
           f.id<=std::max(last.id,pending.id)||f.source<=std::max(last.source,pending.source))
            return Admission::stale;
        decision={};
        guardAdvance=balancedShift=0;
        if(a22)guardFloor=mixedCadence.observe(f,std::max(step*2/3,refreshSpan*9/10),maxLead(step),refreshSpan);
        else if(a21)guardFloor=cadenceGuard.observe(f,std::max(step*2/3,refreshSpan*9/10),maxLead(step));
        // A2.4: protect a long ticket against repeated short arrivals even
        // when the A2.2 low-FPS mixed classification is not confirmed.
        // Require two short observations in a full, contiguous history.
        // Never extrapolate past a gap, and never extend a cutoff.
        if(a24){
            cadenceGuard.observe(f,std::max(step*2/3,refreshSpan*9/10),maxLead(step));
            if(!guardFloor&&cadenceGuard.count==CadenceGuard::history&&last.id&&f.id==last.id+1){
                Us ordered[CadenceGuard::history];
                std::copy_n(cadenceGuard.samples,CadenceGuard::history,ordered);
                std::sort(ordered,ordered+CadenceGuard::history);
                const Us shortSpan=ordered[1],current=std::min(f.source-last.source,f.arrival-last.arrival);
                if(current*2>=shortSpan*3 && ordered[3]*4<=shortSpan*5)
                    guardFloor=shortSpan;
            }
        }
        skip=Skip::none;midDelayed=recoveryProbe=false;
        bool replacing=pending.id!=0;
        // A drawing retry belongs to a ticket, not the next real after
        // expiry. Native credit ownership is independent and stays latched.
        if(replacing&&now>=expiry)retry=backoff=0;
        // A real waiting for credit is not another failed interpolation.
        // Only an outstanding midpoint can be lost here.
        if(a2&&(replacing||!f.trusted||f.id!=last.id+1||f.source-last.source>adaptiveMaxSpan)){
            recovery={};
            if(a23)spikeRecovery.clear();
            if(a25)mildRecovery.clear();
        }
        if(replacing && mid)dropMid(now);
        pending=f;mid=afterMid=false;
        expiry=f.source+maxAge(step);
        realDue=std::max(now,f.source);
        midDue=cutoff=0;
        if(stable){
            // Observe prolonged backoff only. Never change the estimator
            // or its retry window. Ramp up before the next probe.
            bool overload=overBudget&&probeDelay>=500000&&now-costAt<probeDelay-150000;
            realDue=phase.plan(f,last,step,now,lastRealPresent,minMidGap,replacing,overload);
        }
        if(!last.id)return Admission::seed;
        if(!enabled)return Admission::refresh;
        if(replacing)skip=Skip::replace;
        else if(!workerFree)skip=Skip::worker;
        else if(creditMissing)skip=Skip::credit;
        else if(retry>now)skip=Skip::retry;
        else if(now<cool)skip=Skip::cooldown;
        if(skip!=Skip::none){
            // A short ordinary A2 cooldown may follow the isolated spike;
            // retain only its candidate, but never probe during cooldown.
            if(a23&&skip!=Skip::cooldown)spikeRecovery.clear();
            if(a25&&skip!=Skip::cooldown)mildRecovery.clear();
            return Admission::pressure;
        }
        Us delta=f.source-last.source;
        Us host=f.arrival-last.arrival;
        if(!f.trusted||!last.trusted)skip=Skip::clock;
        else if(f.id!=last.id+1)skip=Skip::sequence;
        else if(delta<(adaptive?std::max(step*2/3,refreshSpan*9/10):step*2/3))skip=Skip::sourceFast;
        else if(delta>(adaptive?adaptiveMaxSpan:step*3/2))skip=Skip::sourceSlow;
        else if(host<(adaptive?delta*2/3:step/2))skip=Skip::hostFast;
        else if(host>(adaptive?delta*3/2:step*7/4))skip=Skip::hostSlow;
        // If either stamp leads, also require source and arrival intervals
        // to agree within the existing skew budget. Large swings reseed.
        else if((f.source>f.arrival || last.source>last.arrival) &&
                (delta-host>maxLead(step) || host-delta>maxLead(step)))skip=Skip::clock;
        if(skip!=Skip::none){
            if(a2)recovery={};
            if(a23)spikeRecovery.clear();
            if(a25)mildRecovery.clear();
            return Admission::cadence;
        }
        // Base pacing on the source interval. Bound host lag and compressed
        // callbacks. Leave room for real even on a late or jittery tick.
        Us span=adaptive?std::min(delta,host):std::min({step,delta,host});
        Us anchor=std::min(f.arrival,f.source+step/2);
        midDue=anchor+span/4;
        cutoff=midDue+span/5;
        Us targetReal=stable?realDue:std::max(f.source,midDue+span/2);
        if((a21||a22)&&guardFloor>0){
            // Reserve time for dispatch/Present before the earliest recently
            // observed next callback. Use only fresh Present costs. Never
            // extend a deadline or hold a source frame before its timestamp.
            const Us draw=presentAt&&now-presentAt<presentHistoryAge?presentCost:0;
            const Us reserve=std::clamp(draw+(a22?1750:1250),a22?Us(2500):Us(2000),Us(6000));
            const Us guardedReal=std::max({f.source,now,f.arrival+guardFloor-reserve});
            if(guardedReal<targetReal){
                guardAdvance=targetReal-guardedReal;
                targetReal=guardedReal;
                cutoff=std::min(cutoff,targetReal-minMidGap);
                if(!a22&&midDue>=cutoff){skip=Skip::pacing;return Admission::pressure;}
            }
            if(a22&&lastRealPresent){
                // Aim for the center of the actual last real and the
                // protected current real. Never extend the original cutoff.
                // Earlier work can use an otherwise idle long callback gap.
                // Later work remains bounded by cutoff and Present headroom.
                cutoff=std::min(cutoff,targetReal-minMidGap-draw);
                const Us latest=cutoff-500;
                const Us earliest=std::max(now,lastRealPresent+minMidGap);
                if(latest<earliest){skip=Skip::pacing;return Admission::pressure;}
                const Us center=lastRealPresent+(targetReal-lastRealPresent)/2;
                const Us balanced=std::clamp(center,earliest,latest);
                balancedShift=balanced-midDue;
                midDue=balanced;
            }
        }
        if(stable){
            // Aim between real slots, never later than the old mid target.
            // Completion and spacing still gate actual submission.
            Us center=lastRealPresent+(realDue-lastRealPresent)/2;
            midDue=std::min(midDue,std::max(f.arrival,center));
            // Leave a half refresh for the real. Only shorten optional work.
            cutoff=std::min(cutoff,realDue-minMidGap);
            if(midDue>=cutoff){skip=Skip::pacing;return Admission::pressure;}
        }
        // A late real may finish just before the next midpoint's original
        // due time. Shift only optional work within its original window.
        // Never extend the cutoff or push out the next real to fit a mid.
        if(adaptive&&lastRealPresent&&minMidGap){
            Us earliest=lastRealPresent+minMidGap;
            if(earliest>=cutoff){skip=Skip::pacing;return Admission::pressure;}
            if(earliest>midDue){midDue=earliest;midDelayed=true;}
        }
        const Us available=cutoff-now;
        Us window=adaptive?(overBudget?probeDelay:adaptiveRetry):350000;
        // A cost measured under a longer source interval can eclipse a
        // tighter interval even without an overrun in its original job.
        // Re-evaluate once after 250 ms instead of suppressing it for 1 s.
        const bool tighter=adaptive&&!overBudget&&sampleBudget>available&&cost+350>=available;
        if(tighter)window=transientRetry;
        // Only use the faster post-spike probe if the previous cheap run
        // would fit the current deadline. No deadline is extended.
        if(adaptive&&overBudget&&window==stableRetry&&healthyCost+350>=available)
            window=transientRetry;
        Us estimate=now-costAt<window ? cost : 0;
        decision.age=sampleEnd?std::max<Us>(0,now-sampleEnd):-1;
        decision.present=presentAt&&now-presentAt<presentHistoryAge?presentCost:0;
        const bool blocked=available<=std::max<Us>(800,estimate+350);
        const bool early=a2&&blocked&&overBudget&&window==stableRetry&&
            recovery.qualifies(now,available,sampleBudget,decision.present,delta,host);
        // Extra guard for dispatch jitter. Do not reset cost on a probe.
        const bool spikeProbe=a23&&blocked&&!early&&(overBudget||tighter)&&
            spikeRecovery.qualifies(now,available,decision.present,delta,host);
        const bool mildProbe=a25&&blocked&&!early&&!spikeProbe&&overBudget&&
            mildRecovery.qualifies(now,available,decision.present,delta,host);
        if(mildProbe)estimate=mildRecovery.peak+650;
        if(early)estimate=recovery.peak+350;
        if(spikeProbe)estimate=spikeRecovery.peak+650;
        decision.estimate=estimate;
        decision.slack=available-std::max<Us>(800,estimate+350);
        if(decision.slack<=0){
            decision.reason=available<=800?"window_floor":tighter?"tighter":
                            overBudget?"overrun_backoff":"estimate";
            skip=Skip::budget;return Admission::budget;
        }
        // A long draw can occupy the presenter through the next real target
        // even when interpolation itself is cheap. Never move the real target.
        if(adaptive&&presentAt&&now-presentAt<presentHistoryAge&&
           std::max(midDue,now+std::max<Us>(800,estimate+350))+presentCost>=targetReal){
            decision.reason="present_pressure";
            skip=Skip::presentPressure;return Admission::pressure;
        }
        recoveryProbe=mildProbe||spikeProbe||early||(adaptive&&(overBudget||tighter)&&cost&&now-costAt>=window);
        decision.reason=mildProbe?"mild_probe":spikeProbe?"spike_probe":early?"early_probe":recoveryProbe?"retry_probe":!estimate?"cold":"fit";
        if(a2&&recoveryProbe)recovery={};
        if(a23&&(spikeProbe||early))spikeRecovery.consume(now);
        if(a25&&recoveryProbe)mildRecovery.consume(now);
        realDue=targetReal;
        mid=true;
        return Admission::generate;
    }
    // Output must own an actual credit before launching optional GPU work.
    // A missing credit is not an interpolation failure.
    void deferForCredit(Us now){
        if(a2)recovery={};
        if(a23)spikeRecovery.clear();
        if(a25)mildRecovery.clear();
        mid=false;afterMid=false;retry=backoff=0;
        if(!stable)realDue=std::max(now,pending.source);
        creditMissing=true;skip=Skip::credit;
    }
    void dropMid(Us now){
        if(!mid)return;
        pressure(now);mid=false;retry=backoff=0;
        if(!stable)realDue=std::max(now,pending.source);
    }
    void grant(){creditMissing=false;}
    Kind action(Us now,Id completed,Id rejected=0){
        if(stopped||!pending.id)return Kind::wait;
        if(now>=expiry){
            if(a23)spikeRecovery.clear();
            if(a25)mildRecovery.clear();
            phase.missed=true;pending={};mid=false;afterMid=false;retry=backoff=0;return Kind::expired;
        }
        // Once the worker has definitively rejected the active result,
        // stop waiting for that ID. A1 keeps its original real slot.
        if(mid&&(now>=cutoff||rejected==pending.id))dropMid(now);
        if(creditMissing||now<retry)return Kind::wait;
        if(mid)return now>=midDue && completed==pending.id?Kind::mid:Kind::wait;
        return now>=realDue?Kind::real:Kind::wait;
    }
    Us sleep(Us now,Id ready=0)const{
        Us until=now+8000;
        if(pending.id){
            until=std::min(until,expiry);
            if(mid)until=std::min(until,cutoff);
            if(!creditMissing){
                Us due=std::max(retry,mid?midDue:realDue);
                if(due>now)until=std::min(until,due);
                else if(!mid||pending.id==ready)until=now;
                // If due but the worker has not finished, its event wakes us.
            }
        }
        return std::clamp<Us>(until-now,150,8000);
    }
    void result(Kind k,Draw r,Us now){
        if(a2&&r!=Draw::ok)recovery={};
        if(a23&&r!=Draw::ok)spikeRecovery.clear();
        if(a25&&r!=Draw::ok)mildRecovery.clear();
        if(r==Draw::credit){creditMissing=true;return;}
        if(r==Draw::drawing){
            backoff=std::clamp(backoff*2,1u,8u);
            retry=now+1000*backoff;return;
        }
        retry=backoff=0;
        if(r==Draw::late){
            if(k==Kind::mid)dropMid(now);
            else {phase.missed=true;pending={};afterMid=false;}
            return;
        }
        if(k==Kind::mid){
            mid=false;afterMid=true;
            // A slow native Present must not slide the real deadline.
            // A new grant is still required for the real.
        }else{
            if(afterMid){failures=0;cool=0;}
            phase.missed=now-realDue>=step/2;
            if(a2){
                if(phase.missed)recovery={};
                else if(recovery.peak)recovery.goodReals=std::min(2u,recovery.goodReals+1);
            }
            if(a23)spikeRecovery.real(!phase.missed);
            if(a25)mildRecovery.real(!phase.missed);
            last=pending; lastRealPresent=now;pending={};afterMid=false;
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
// The worker owns the two shared input slots. A B image becomes reusable
// only after all its D3D writes have been flushed and the key has returned
// to 0 (either by an aborted D3D transaction or a completed Vulkan fence).
// Frame serials do not repeat in a session, even across focus resets.
struct InputCache {
    unsigned front=0;
    Id id=0;
    bool fromCanceled=false;
    bool hit(Id a)const{return id!=0&&id==a;}
    void publishB(Id b,bool canceled){front^=1;id=b;fromCanceled=canceled;}
};
inline bool copyBudget(Us now,Us deadline,Us margin=0){
    return deadline>now && deadline-now>margin;
}
// Counts only application-issued D3D11 image copies: not shader traffic,
// compositor traffic, physical bus bandwidth or allocation size.
struct CopyCounts {
    uint64_t capture=0,input=0,result=0,back=0;
    uint64_t total()const{return capture+input+result+back;}
    double logicalMiBs(uint64_t frameBytes,double seconds)const{
        return seconds>0?double(total())*double(frameBytes)/(1048576.*seconds):0.;
    }
};
struct Keys {
    uint64_t acquire[3],release[3];
    explicit Keys(bool cached):acquire{cached?0u:1u,1,0},release{0,0,1}{}
};
}
