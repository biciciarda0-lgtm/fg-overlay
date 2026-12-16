// SPDX-License-Identifier: MIT
#include "pacing.h"
#include <iostream>
#include <stdexcept>
using namespace qw;
#define VERIFY(expr) do{if(!(expr))throw std::runtime_error(#expr);}while(0)
static constexpr Us start=1000000;
void replay(unsigned cap,unsigned hz){
    Plan p(cap,hz,true);
    Source source(cap);
    unsigned real=0,synth=0;
    Id cursor=0;
    for(unsigned i=0;i<120;i++){
        Us t=start+i*p.step;
        Us arrive=t+1000+(i%4)*90;
        VERIFY(source.accept(t,arrive)==Source::Take::frame);
        bool pair=p.take({source.serial,t,arrive},arrive,true)==Admission::generate;
        if(pair){
            VERIFY(p.last.id==i);
            VERIFY(p.action(p.midDue-1,i+1)==Kind::wait);
            VERIFY(p.action(p.midDue,i)==Kind::wait);
            VERIFY(p.action(p.midDue,i+1)==Kind::mid);
            VERIFY(cursor<2*p.pending.id-1);
            cursor=2*p.pending.id-1;
            p.result(Kind::mid,Draw::ok,p.midDue);++synth;
            VERIFY(p.action(p.realDue-1,i+1)==Kind::wait);
        }
        VERIFY(p.action(p.realDue,0)==Kind::real);
        VERIFY(2*p.pending.id>cursor);
        cursor=2*p.pending.id;
        p.result(Kind::real,Draw::ok,p.realDue);++real;
        VERIFY(p.action(p.realDue+1,i+1)==Kind::wait);
    }
    VERIFY(real==120 && synth==(2*cap<=hz?119u:0u));
    std::cout<<"jitter cap="<<cap<<" hz="<<hz<<" real="<<real<<" midpoint="<<synth<<"\n";
}
void capturePolicy(unsigned cap){
    using T=Source::Take;
    using R=Source::Reject;
    Source s(cap);
    const Us step=s.interval;
    VERIFY(s.accept(start,start)==T::frame);
    Us phase=s.target;
    for(int i=0;i<8;++i){
        VERIFY(s.accept(start,start+50)==T::invalid&&s.reason==R::duplicate);
        VERIFY(s.accept(start-50,start+100)==T::invalid&&s.reason==R::backward);
    }
    VERIFY(s.accept(start+step/3,start+step/3)==T::limited);
    VERIFY(s.target==phase&&s.serial==1);
    VERIFY(s.accept(start+step,start+step+500)==T::frame&&s.serial==2&&s.trusted);
    phase=s.target;
    VERIFY(s.accept(start-500000,start+step)==T::invalid&&s.reason==R::backward);
    VERIFY(s.accept(0,start+step)==T::invalid&&s.reason==R::zero);
    VERIFY(s.accept(start+step+maxLead(step)+1,start+step)==T::invalid&&s.reason==R::future);
    VERIFY(s.target==phase&&s.serial==2);
    VERIFY(s.accept(start+2*step,start+2*step)==T::frame&&s.serial==3&&s.trusted);
    Us t=start+500000;
    for(int i=0;i<3;++i){
        VERIFY(s.accept(t-100000+i,t)==T::invalid&&s.reason==R::old);
    }
    VERIFY(s.accept(t,t)==T::frame&&s.jumped&&!s.trusted&&s.serial==5);
    Plan p(cap,144,true);
    auto admit=[&](Us stamp,Us arrival){
        return p.take({s.serial,stamp,arrival,s.trusted},arrival,true);
    };
    VERIFY(admit(t,t)==Admission::seed);
    p.result(Kind::real,Draw::ok,t);
    t+=step;
    VERIFY(s.accept(t,t)==T::frame&&s.trusted);
    VERIFY(admit(t,t)==Admission::cadence&&p.skip==Skip::clock);
    p.result(Kind::real,Draw::ok,t);
    t+=step;
    VERIFY(s.accept(t,t)==T::frame&&admit(t,t)==Admission::generate);
    p.reset();s.gap();s.gap();
    t+=step;
    Us early=t-3000;
    VERIFY(s.accept(t,early)==T::frame&&s.trusted&&s.serial==9);
    VERIFY(admit(t,early)==Admission::seed);
    VERIFY(p.action(t-1,0)==Kind::wait&&p.action(t,0)==Kind::real);
    p.result(Kind::real,Draw::ok,t);
    t+=step;
    VERIFY(s.accept(t,t-500)==T::frame&&s.trusted);
    VERIFY(admit(t,t-500)==Admission::generate);
    VERIFY(p.action(t-1,0)==Kind::wait&&p.action(t,0)==Kind::wait);
    VERIFY(p.action(p.midDue,s.serial)==Kind::mid);
    p.result(Kind::mid,Draw::ok,p.midDue);
    VERIFY(p.action(p.realDue,0)==Kind::real);
    p.result(Kind::real,Draw::ok,p.realDue);
    VERIFY(!inFocusEpoch({8,t,t-2000},t-1000));
    VERIFY(!inFocusEpoch({8,t-2000,t},t-1000));
    VERIFY(inFocusEpoch({8,t,t},t));
    VERIFY(!hideIdle(t,t+190000)&&hideIdle(t,t+260000));
    t+=300000;
    VERIFY(s.accept(t,t)==T::frame&&s.jumped);
    VERIFY(admit(t,t)==Admission::cadence&&p.skip==Skip::sequence);
    VERIFY(p.action(t,9)==Kind::real);
    p.result(Kind::real,Draw::ok,t);
    t+=step;
    VERIFY(s.accept(t,t)==T::frame&&admit(t,t)==Admission::generate);
    // Lost worker, no result by cutoff. The real remains independent.
    VERIFY(p.action(p.cutoff,0)==Kind::real);
    p.result(Kind::real,Draw::ok,p.cutoff);
    VERIFY(p.action(p.cutoff+100,s.serial)==Kind::wait);
    // Jittered 144 Hz callbacks with a lower source limiter. Only successful
    // real tickets count, and intermediate capped callbacks preserve phase.
    Source stream(cap);
    Plan real(cap,144,false);
    unsigned shown=0;
    for(unsigned i=0;i<1440;++i){
        Us stamp=start+(Us(i)*1000000)/144;
        Us arrival=stamp+600+(i%5)*100;
        auto r=stream.accept(stamp,arrival);
        if(r==T::limited)continue;
        VERIFY(r==T::frame);
        auto a=real.take({stream.serial,stamp,arrival},arrival,true);
        VERIFY(a==(shown?Admission::refresh:Admission::seed));
        VERIFY(real.action(arrival,0)==Kind::real);
        real.result(Kind::real,Draw::ok,arrival);
        ++shown;
    }
    VERIFY(shown==cap*10&&stream.serial==shown);
}
void pressureReplay(){
    Plan p(60,144,true);
    auto at=[&](Id i){return start+Us(i)*p.step;};
    auto take=[&](Id i){return p.take({i,at(i),at(i)},at(i),true);};
    auto real=[&](Id i){
        VERIFY(p.pending.id==i&&p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);
    };
    VERIFY(take(1)==Admission::seed);real(1);
    VERIFY(take(2)==Admission::generate);
    VERIFY(p.action(p.midDue,2)==Kind::mid);
    p.result(Kind::mid,Draw::ok,p.midDue);
    VERIFY(p.action(p.realDue,0)==Kind::real);
    p.result(Kind::real,Draw::credit,p.realDue);
    // One real after a midpoint, then a long run of blocked real-only
    // replacements. Only the latest ID can use the eventual credit.
    for(Id i=3;i<=32;++i){
        VERIFY(take(i)==Admission::pressure && p.skip==Skip::replace);
        VERIFY(p.pending.id==i&&p.action(at(i),2)==Kind::wait);
        VERIFY(!p.mid&&!p.cool&&!p.failures);
    }
    VERIFY(take(31)==Admission::stale&&p.pending.id==32);
    p.grant();real(32);
    VERIFY(take(33)==Admission::generate);
    // A lost midpoint counts once, even if the real is also replaced.
    VERIFY(p.action(p.midDue,33)==Kind::mid);
    p.result(Kind::mid,Draw::credit,p.midDue);
    VERIFY(p.action(p.cutoff,33)==Kind::wait&&p.failures==1);
    VERIFY(take(34)==Admission::pressure&&p.failures==1&&!p.cool);
    p.grant();real(34);
    VERIFY(take(35)==Admission::generate);
    VERIFY(take(36)==Admission::pressure&&p.failures==2&&p.cool>at(36));
    real(36);
    VERIFY(take(37)==Admission::pressure&&p.skip==Skip::cooldown);real(37);
    VERIFY(take(45)==Admission::cadence);real(45);
    VERIFY(take(46)==Admission::generate);
}
void leadBoundary(){
    Plan p(60,144,true);
    Source s(60);
    auto t=start;
    auto accept=[&](Us arrival){
        VERIFY(s.accept(t,arrival)==Source::Take::frame);
        return p.take({s.serial,t,arrival,s.trusted},arrival,true);
    };
    VERIFY(accept(t-8000)==Admission::seed);
    VERIFY(p.action(t-1,0)==Kind::wait&&p.action(t,0)==Kind::real);
    p.result(Kind::real,Draw::ok,t);
    t+=p.step;
    // A sudden 9 ms age change passes the independent host/source
    // interval checks, but cannot authorize a pair.
    VERIFY(accept(t+1000)==Admission::cadence&&p.skip==Skip::clock);
    p.result(Kind::real,Draw::ok,t+1000);
    t+=p.step;
    VERIFY(accept(t-6200)==Admission::generate);
    VERIFY(p.realDue>=t&&p.action(p.midDue,s.serial)==Kind::mid);
    p.result(Kind::mid,Draw::ok,p.midDue);
    VERIFY(p.action(t-1,s.serial)==Kind::wait);
    VERIFY(p.action(p.realDue,s.serial)==Kind::real);
    p.result(Kind::real,Draw::ok,p.realDue);
    t+=p.step;
    VERIFY(s.accept(t,t-8001)==Source::Take::invalid&&s.reason==Source::Reject::future);
    VERIFY(accept(t-8000)==Admission::generate);
    p.dropMid(t-4000);
    VERIFY(p.action(t-1,0)==Kind::wait&&p.action(t,0)==Kind::real);
}
// Use the production adaptive flags and a 144 Hz display. These are policy
// replays, not measurements of Windows or the GPU.
void adaptiveReplay(){
    VERIFY(autoCap(144)==72&&autoCap(143)==72&&autoCap(60)==30&&autoCap(120)==60);
    Source s(72,true);Plan p(72,144,true,true);
    Us raw=start;
    unsigned generated=0,pacingSkipped=0;
    Us priorEnd=0;
    for(unsigned i=0;i<150;++i){
        // 72 -> 48 -> 36 -> 60 -> 72, measured source and host intervals.
        constexpr Us intervals[]={13889,20833,27778,16667,13889};
        raw+=intervals[i/30];
        Us arrival=raw-4000;
        VERIFY(s.accept(raw,arrival)==Source::Take::frame);
        auto a=p.take({s.serial,raw,arrival,s.trusted},std::max(arrival+300,priorEnd),true);
        VERIFY(!s.jumped&&s.serial==i+1);
        if(i){
            if(a==Admission::pressure&&p.skip==Skip::pacing){
                // A faster source transition can squeeze the next mid
                // against the preceding real. Preserve the real.
                VERIFY(!p.mid&&i%30==0);
                ++pacingSkipped;
            }else{
                VERIFY(a==Admission::generate);
                VERIFY(p.cutoff-p.midDue<=intervals[i/30]/5);
                VERIFY(p.midDue>=priorEnd+minPresentGap(144));
                VERIFY(p.action(p.midDue,s.serial)==Kind::mid);
                p.result(Kind::mid,Draw::ok,p.midDue);
                ++generated;
            }
        }else VERIFY(a==Admission::seed);
        VERIFY(p.realDue>=raw&&p.action(p.realDue,s.serial)==Kind::real);
        priorEnd=p.realDue;
        p.result(Kind::real,Draw::ok,priorEnd);
    }
    VERIFY(generated+pacingSkipped==149&&pacingSkipped<=2);
    raw+=100000;
    VERIFY(s.accept(raw,raw-2000)==Source::Take::frame&&s.jumped);
    VERIFY(p.take({s.serial,raw,raw-2000},raw-1800,true)==Admission::cadence&&p.skip==Skip::sequence);
    p.result(Kind::real,Draw::ok,p.realDue);
    // Missing preflight credit never launches, never counts a midpoint failure;
    // a subsequent grant authorizes only the latest real.
    raw+=20833;
    VERIFY(s.accept(raw,raw-2000)==Source::Take::frame);
    VERIFY(p.take({s.serial,raw,raw-2000},raw-1800,true)==Admission::generate);
    p.deferForCredit(raw-1800);
    VERIFY(p.skip==Skip::credit&&!p.mid&&!p.failures&&p.creditMissing);
    VERIFY(p.action(raw,s.serial)==Kind::wait);
    p.grant();
    VERIFY(p.action(raw,s.serial)==Kind::real);
    p.result(Kind::real,Draw::ok,raw);
    std::cout<<"Adaptive 72/48/36/60 Hz: 150 real, "<<generated<<" midpoint, "<<pacingSkipped<<" pacing skips; discontinuity and preflight credit passed\n";
}

void overloadReplay(){
    Plan p(72,144,true,true);
    constexpr Us span=20833;
    Id gpuId=0;Us gpuDone=0;unsigned jobs=0,mids=0,reals=0,overloadJobs=0,skips=0;
    for(Id i=1;i<=480;++i){
        Us t=start+Us(i)*span;
        // Simulate a submitted job draining after its presentation ticket
        // expired. The worker keeps that measured cost even if cancelled.
        if(gpuId&&t>=gpuDone){p.sample(35000,gpuDone);gpuId=0;}
        auto a=p.take({i,t,t},t,!gpuId);
        if(a==Admission::generate){
            ++jobs;
            if(i<=240){
                ++overloadJobs;gpuId=i;gpuDone=t+35000;
                VERIFY(p.action(p.cutoff,0)==Kind::real);
                p.result(Kind::real,Draw::ok,p.cutoff);
                ++reals;continue;
            }
            p.sample(2000,t+2000);
            VERIFY(p.action(p.midDue,i)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);
            ++mids;
        }else skips+=a==Admission::budget;
        VERIFY(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);
        ++reals;
    }
    VERIFY(reals==480&&overloadJobs<=6&&skips>=200&&mids>=190&&jobs==overloadJobs+mids);
    std::cout<<"Overload/recovery: real="<<reals<<" overload_probes="<<overloadJobs
             <<" recovered_mids="<<mids<<" budget_skips="<<skips<<"\n";
}

void rejectedWorkerRegression(){
    Plan p(60,144,true,true);
    Publication output;
    Us t=start;
    VERIFY(p.take({1,t,t},t,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,t);
    t+=p.step;
    VERIFY(p.take({2,t,t},t,true)==Admission::generate);
    output.arm(2);
    // A prior rejection must not affect the current ticket.
    VERIFY(!output.finish(1,false)&&!output.ready&&!output.rejected);
    VERIFY(p.action(t+500,output.ready,1)==Kind::wait);
    VERIFY(output.finish(2,false)&&output.rejected==2&&!output.ready);
    VERIFY(t+600<p.midDue&&t+600<p.cutoff);
    VERIFY(p.action(t+600,output.ready,output.rejected)==Kind::real);
    VERIFY(!p.mid&&p.realDue==t+600&&p.failures==1);
    p.result(Kind::real,Draw::ok,t+600);
    output.cancel();
    VERIFY(!output.ready&&!output.rejected&&!output.finish(2,false));
    t+=p.step;
    // Preserve the raw timestamp floor on a coherent leading pair.
    VERIFY(p.take({3,t,t-2000},t-1900,true)==Admission::generate);
    output.arm(3);
    VERIFY(output.finish(3,false));
    VERIFY(p.action(t-1000,output.ready,output.rejected)==Kind::wait);
    VERIFY(!p.mid&&p.realDue==t);
    VERIFY(p.action(t,0)==Kind::real);
    p.result(Kind::real,Draw::ok,t);
    output.arm(4);VERIFY(output.finish(4,true)&&output.ready==4&&!output.rejected);
    output.arm(5);VERIFY(!output.ready&&!output.rejected);
    Plan blocked(60,144,true,true);
    VERIFY(blocked.take({6,start,start},start,true)==Admission::seed);
    blocked.result(Kind::real,Draw::ok,start);
    Us next=start+blocked.step;
    VERIFY(blocked.take({7,next,next},next,true)==Admission::generate);
    blocked.creditMissing=true; // native credit is still unavailable
    VERIFY(blocked.action(next+600,0,7)==Kind::wait&&!blocked.mid);
    blocked.grant();
    VERIFY(blocked.action(next+700,0,7)==Kind::real);
    std::cout<<"Rejected current worker result promotes real immediately; stale results and source floor passed\n";
}
void transientRecoveryRegression(){
    Plan p(72,144,true,true);
    p.sample(30000,start,6000);
    VERIFY(p.overBudget&&p.probeDelay==250000&&p.cost==30000);
    p.sample(30000,start+250000,6000);
    VERIFY(p.probeDelay==500000);
    p.sample(30000,start+750000,6000);
    VERIFY(p.probeDelay==1000000);
    p.sample(30000,start+1750000,6000);
    VERIFY(p.probeDelay==1000000);
    p.sample(1800,start+2750000,6000);
    VERIFY(!p.overBudget&&p.probeDelay==250000&&p.cost==1800);
    p.reset();
    VERIFY(!p.overBudget&&!p.cost&&!p.recoveryProbe&&!p.presentCost);
    // Single spike and then a sustained cheap stream. Every real survives,
    // and recovery occurs on the first eligible input after 250 ms.
    VERIFY(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    p.sample(30000,start,6000);
    unsigned reals=1,probes=0,mids=0;Us recovered=0;
    for(Id i=2;i<=90;++i){
        Us now=start+Us(i-1)*p.step;
        auto decision=p.take({i,now,now},now,true);
        if(decision==Admission::generate){
            if(p.recoveryProbe){++probes;recovered=now;}
            p.sample(1800,now+1800,p.cutoff-now);
            VERIFY(p.action(p.midDue,i)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);++mids;
        }else VERIFY(decision==Admission::budget);
        VERIFY(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);++reals;
    }
    VERIFY(reals==90&&probes==1&&recovered>=start+250000&&recovered<start+250000+p.step&&mids>65);
    std::cout<<"Transient overload recovery: real="<<reals<<" mid="<<mids
             <<" first probe at "<<(recovered-start)/1000.<<" ms; bounded backoff passed\n";
}
void slowDrawRegression(){
    Plan p(72,144,true,true);
    VERIFY(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    p.samplePresent(9000,start);
    auto t=start+p.step;
    VERIFY(p.take({2,t,t},t,true)==Admission::pressure&&p.skip==Skip::presentPressure);
    VERIFY(p.realDue==t&&!p.mid&&!p.failures);
    VERIFY(p.action(t,0)==Kind::real);
    p.result(Kind::real,Draw::ok,t);
    p.samplePresent(200,t);
    p.samplePresent(200,t+1);
    t+=p.step;
    VERIFY(p.take({3,t,t},t,true)==Admission::generate);
    VERIFY(p.cutoff==t+p.step/4+p.step/5&&p.realDue==t+p.step/4+p.step/2);
    std::cout<<"Slow draw pressure skips optional midpoint without moving real target; cheap draws recover\n";
}
void retiredRetryRegression(){
    for(bool replace:{false,true}){
        Plan p(60,144,false,true);
        Us now=start;
        VERIFY(p.take({1,now,now},now,true)==Admission::seed);
        VERIFY(p.action(now,0)==Kind::real);
        Us end=p.expiry;
        // A slow Present returning WAS_STILL_DRAWING near the ticket expiry.
        p.result(Kind::real,Draw::drawing,end-100);
        VERIFY(p.retry>end);
        if(!replace)VERIFY(p.action(end,0)==Kind::expired);
        VERIFY(p.take({2,end,end},end,true)==Admission::seed);
        VERIFY(!p.retry&&!p.backoff&&p.action(end,0)==Kind::real);
        p.result(Kind::real,Draw::ok,end);
    }
    Plan p(60,144,true,true);
    VERIFY(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    Us now=start+p.step;
    VERIFY(p.take({2,now,now},now,false)==Admission::pressure&&p.skip==Skip::worker);
    VERIFY(p.take({1,start,start},now,true)==Admission::stale&&p.skip==Skip::worker);
    VERIFY(p.take({3,now-maxAge(p.step),now},now,true)==Admission::stale);
    Source s(60,true);
    VERIFY(s.accept(start,start+maxAge(s.interval))==Source::Take::invalid&&s.reason==Source::Reject::old);
    std::cout<<"Expired retry retirement, stale skip preservation and exact age boundary passed\n";
}
void lateRealPacingRegression(){
    // Same frames and cap as the old adaptive policy, but the successful
    // real returns late. A 144 Hz display gets a half-period host guard.
    for(unsigned hz:{120u,144u,165u,240u}){
        Plan p(60,hz,true,true);
        Us b=start+p.step;
        Us originalDue=b+p.step/4,originalCutoff=originalDue+p.step/5;
        Us originalReal=originalDue+p.step/2;
        Us gap=minPresentGap(hz);
        VERIFY(gap>0);
        VERIFY(p.take({1,start,start},start,true)==Admission::seed);
        // End the old real one quarter of a refresh before nominal mid.
        Us oldEnd=originalDue-gap/2;
        p.result(Kind::real,Draw::ok,oldEnd);
        VERIFY(p.take({2,b,b},oldEnd+100,true)==Admission::generate);
        VERIFY(p.midDelayed&&p.midDue==oldEnd+gap&&p.midDue>originalDue);
        VERIFY(p.cutoff==originalCutoff&&p.realDue==originalReal);
        VERIFY(p.action(p.midDue-1,2)==Kind::wait);
        VERIFY(p.action(p.midDue,2)==Kind::mid);
        p.result(Kind::mid,Draw::ok,p.midDue);
        VERIFY(p.action(originalReal,0)==Kind::real);
        p.result(Kind::real,Draw::ok,originalReal);
        p.reset();
        VERIFY(!p.lastRealPresent&&!p.midDelayed);
        // Exact lockout boundary: no optional job, no extra delay to real.
        VERIFY(p.take({3,start,start},start,true)==Admission::seed);
        oldEnd=originalCutoff-gap;
        p.result(Kind::real,Draw::ok,oldEnd);
        Us now=std::max(b,oldEnd);
        VERIFY(p.take({4,b,b},now,true)==Admission::pressure&&p.skip==Skip::pacing);
        VERIFY(!p.mid&&!p.failures&&p.realDue==now&&p.action(now,0)==Kind::real);
        p.result(Kind::real,Draw::ok,now);
        // Real-only and focus reset never inherit a midpoint guard.
        p.reset();p.enabled=false;
        VERIFY(p.take({5,b,b},now,true)==Admission::seed);
        p.result(Kind::real,Draw::ok,now);
        VERIFY(p.take({6,b+p.step,b+p.step},b+p.step,true)==Admission::refresh);
        VERIFY(p.action(b+p.step,0)==Kind::real);
    }
    VERIFY(minPresentGap(0)==0);
    std::cout<<"Late real pacing: 120/144/165/240 Hz, unchanged cutoff/real deadline, exact boundary skip and reset passed\n";
}
void copyPolicyRegression(){
    InputCache cache;
    VERIFY(!cache.hit(0)&&!cache.hit(1)&&cache.front==0);
    // A completed Vulkan pair returns B on key 0.
    cache.publishB(2,false);
    VERIFY(cache.hit(2)&&cache.front==1&&!cache.fromCanceled&&Keys(cache.hit(2)).acquire[0]==0);
    // Cancellation while waiting for locks or before writing does not
    // publish anything: the previous valid cache remains untouched.
    VERIFY(!copyBudget(start+950,start+1000,500));
    VERIFY(cache.hit(2)&&!cache.hit(3)&&cache.front==1);
    // Cancellation after copy/flush/release: exact B can be the next A.
    cache.publishB(3,true);
    VERIFY(cache.hit(3)&&!cache.hit(2)&&cache.front==0&&cache.fromCanceled);
    unsigned oldCopies=2,patchedCopies=cache.hit(3)?1:2;
    VERIFY(patchedCopies==1&&Keys(cache.hit(3)).acquire[0]==0);
    // A later real or focus discontinuity has a different ID: never reuse
    // an unrelated image just because it occupies the previous slot.
    VERIFY(!cache.hit(5)&&Keys(cache.hit(5)).acquire[0]==1);
    cache.publishB(6,false);
    VERIFY(cache.front==1&&cache.hit(6)&&!cache.fromCanceled);
    VERIFY(copyBudget(start,start+501,500)&&!copyBudget(start,start+500,500));
    VERIFY(!copyBudget(start,start)&&!copyBudget(start+1,start));
    CopyCounts counts{2,3,1,4};
    VERIFY(counts.total()==10&&counts.logicalMiBs(1048576,2.)==5.);
    VERIFY(counts.logicalMiBs(1048576,0.)==0.);
    std::cout<<"Cancelled-input reuse: "<<oldCopies<<" -> "<<patchedCopies
             <<" copies in matching pair; stale ID, deadline and payload accounting passed\n";
}
void dynamic28(){
    Keys privateA(true,true);
    VERIFY(privateA.first==1&&privateA.count()==2);
    VERIFY(privateA.acquire[1]==1&&privateA.acquire[2]==0);
    VERIFY(privateA.release[1]==0&&privateA.release[2]==1);
    VERIFY(Keys(true).count()==3&&Keys(false).first==0);

    SubmitReserve reserve;
    reserve.observe(4000,start);reserve.observe(2000,start+16000);
    VERIFY(reserve.margin(start+20000,6000)==300);
    reserve.observe(3500,start+32000);
    VERIFY(reserve.margin(start+34000,6000)==1500);
    VERIFY(reserve.margin(start+34000,2000)==1000);
    VERIFY(reserve.margin(start+400000,6000)==300);

    Plan p(60,120,true,true,false,false,false,false,true,true,true);
    VERIFY(p.a28&&p.a27);
    Us when=start;
    for(unsigned i=0;i<stableSamples;++i){
        p.sample(2100,when+40,7500,true,when);
        when+=16667;
    }
    VERIFY(p.frameBudget.margin(when,500)==200);
    VERIFY(p.frameBudget.margin(when,2500)==350);
    p.sample(8300,when+40,7500,false,when);
    VERIFY(p.frameBudget.isolated);
    p.recovery27.real(true);p.recovery27.real(true);
    VERIFY(!p.recovery27.probeEstimate(when+30000,7500,500,16667,16667,when));
    VERIFY(p.recovery27.probeEstimate(when+30000,7500,500,16667,16667,when,true));
    p.sample(2200,when+40000,7500,true,when+39000);
    VERIFY(p.frameBudget.margin(when+41000,500)==1000);
    p.sample(2200,when+60000,7500,true,when+59900,true);
    VERIFY(!p.frameBudget.run&&!p.frameBudget.isolated);

    p.reset();
    VERIFY(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start+500);
    p.samplePresent(1500,start+500);
    Us t=start+16667;
    VERIFY(p.take({2,t,t},t,true)==Admission::generate);
    VERIFY(p.cutoff+p.minMidGap+1500<=p.realDue);
    Us real=p.realDue;
    VERIFY(p.action(p.midDue,2)==Kind::mid);
    p.result(Kind::mid,Draw::drawing,p.midDue);
    VERIFY(p.retry==p.midDue+500&&p.realDue==real);
    VERIFY(p.action(p.cutoff,2)==Kind::real&&p.realDue<=real);
    p.result(Kind::real,Draw::ok,real);
    t+=16667;
    VERIFY(p.take({3,t,t},t,false)==Admission::pressure&&p.skip==Skip::worker);
    p.reset();
    VERIFY(!p.frameBudget.run&&!p.pending.id);
}
int main(){
    dynamic28();
    lateRealPacingRegression();
    copyPolicyRegression();
    rejectedWorkerRegression();
    retiredRetryRegression();
    adaptiveReplay();
    overloadReplay();
    transientRecoveryRegression();
    slowDrawRegression();
    pressureReplay();
    leadBoundary();
    VERIFY(wgcUs(10000019)==1000001);
    VERIFY(qpcUs(10000019,10000000)==wgcUs(10000019));
    VERIFY(qpcUs(24000000000012LL,24000000)==1000000000000LL);
    for(auto cap:{30u,60u,72u})capturePolicy(cap);
    for(auto cap:{30u,60u,72u})for(auto hz:{60u,120u,144u})replay(cap,hz);
    Plan p(60,144,true);
    auto take=[&](Id id,bool free=true){
        Us now=start+Us(id)*p.step;
        return p.take({id,now,now},now,free);
    };
    auto real=[&]{
        VERIFY(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);
    };
    VERIFY(take(1)==Admission::seed);real();
    VERIFY(take(2)==Admission::generate);
    VERIFY(p.action(p.cutoff,2)==Kind::real);
    VERIFY(!p.mid);
    p.result(Kind::real,Draw::credit,p.cutoff);
    VERIFY(p.sleep(p.cutoff)>1000);
    VERIFY(take(3)==Admission::pressure);
    VERIFY(p.action(p.realDue,2)==Kind::wait);
    p.grant();real();
    VERIFY(p.last.id==3);
    VERIFY(p.failures==1 && p.cool==0);
    VERIFY(take(4)==Admission::generate);
    VERIFY(p.action(p.midDue,4)==Kind::mid);
    p.result(Kind::mid,Draw::ok,p.midDue);real();
    VERIFY(take(12)==Admission::cadence);real();
    VERIFY(take(13,false)==Admission::pressure);real();
    VERIFY(take(14)==Admission::generate);
    Us t=p.midDue;
    for(int ms:{1,2,4}){
        p.result(Kind::mid,Draw::drawing,t);
        VERIFY(p.action(std::min(t+ms*1000,p.cutoff)-1,14)==Kind::wait);
        t+=ms*1000;
    }
    VERIFY(t>p.cutoff&&p.action(p.cutoff,14)==Kind::real&&p.retry==0);
    p.result(Kind::real,Draw::ok,t);
    p.reset(); // resize/focus invalidates both halves, even if GPU completes
    VERIFY(p.action(t,14)==Kind::wait);
    VERIFY(take(15)==Admission::seed);real();
    p.sample(20000,p.realDue);
    VERIFY(take(16)==Admission::budget);real();
    VERIFY(take(16)==Admission::stale);
    VERIFY(take(48)==Admission::cadence);real();
    VERIFY(take(49)==Admission::generate);
    VERIFY(p.action(p.expiry,49)==Kind::expired);
    VERIFY(p.action(p.expiry+100,49)==Kind::wait);
    VERIFY(take(55)==Admission::cadence);
    p.stop();
    VERIFY(p.action(p.realDue,55)==Kind::wait && take(56)==Admission::stale);
    Source s(60);
    VERIFY(s.accept(start,start)==Source::Take::frame);
    VERIFY(s.accept(start+1000,start+1000)==Source::Take::limited);
    for(auto bad:{Us(0),start-1,start+90000})VERIFY(s.accept(bad,start+3000)==Source::Take::invalid);
    VERIFY(s.accept(start+2000,start+80000)==Source::Take::invalid);
    VERIFY(s.accept(start+90000,start+90000)==Source::Take::frame&&s.serial>2);
    // A completion racing a focus/reset cannot publish into the new epoch.
    Publication result;
    result.arm(73);
    result.cancel();
    VERIFY(!result.finish(73,true)&&!result.ready);
    result.arm(75);
    VERIFY(!result.finish(73,true)&&!result.ready);
    VERIFY(result.finish(75,true)&&result.ready==75);
    result.cancel();
    VERIFY(!result.accepts(75)&&!result.ready);
    result.arm(80);
    VERIFY(result.finish(80,false)&&!result.ready);
    Plan guarded(60,144,true);
    VERIFY(guarded.take({1,start,start},start,true)==Admission::seed);
    guarded.result(Kind::real,Draw::ok,start);
    Us b=start+guarded.step;
    VERIFY(guarded.take({2,b,b},b,true)==Admission::generate);
    VERIFY(guarded.sleep(guarded.midDue,2)<=200);
    VERIFY(guarded.sleep(guarded.midDue,1)>1000);
    VERIFY(guarded.action(guarded.midDue,1)==Kind::wait);
    guarded.reset();
    VERIFY(guarded.action(guarded.midDue,2)==Kind::wait);
    VERIFY(guarded.take({3,b+20000,b+20000},b+20000,true)==Admission::seed);
    VERIFY(guarded.action(b+20000,2)==Kind::real);
    uint64_t id=5,other=42;
    VERIFY(compatibleLuid(true,&id,&id)&&!compatibleLuid(false,&id,&id)&&!compatibleLuid(true,&id,&other));
    Import f{true,true,true,1920,1080};
    VERIFY(f.accepts(1280,720)&&!f.accepts(1921,1080));
    f.compatible=false;VERIFY(!f.accepts(1280,720));
    f.compatible=true;f.importable=false;VERIFY(!f.accepts(1280,720));
    VERIFY(memoryIndex(6,5,4)==2 && memoryIndex(6,5,2)==-1);
    VERIFY(Keys(false).acquire[0]==1&&Keys(true).acquire[0]==0&&Keys(false).release[2]==1);
    std::cout<<"pressure, stale, retry, reset, shutdown, clock and interop gates passed\n";
}
