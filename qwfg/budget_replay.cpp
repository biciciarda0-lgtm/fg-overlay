// SPDX-License-Identifier: MIT
// Deterministic scheduler-only replay; no GPU, clocks, game or scanout.
// Use the same source against the pinned 1.0.3.6 header for comparison.
#include <pacing.h>
#include <iostream>
#include <stdexcept>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(#x);}while(0)
constexpr Us start=1000000;

void stableSpike(Us span){
    Plan p(72,144,true,true);
    CHECK(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    unsigned real=1,mid=0,skips=0,probes=0;
    Us spikeEnd=0,recovery=0;
    for(Id i=2;i<=120;++i){
        Us now=start+Us(i-1)*span;
        auto a=p.take({i,now,now},now,true);
        if(a==Admission::generate){
            const Us budget=p.cutoff-now;
            if(i==12){
                // A single real submitted overrun; the real still survives.
                CHECK(p.action(p.cutoff,0)==Kind::real);
                p.result(Kind::real,Draw::ok,p.realDue);++real;
                spikeEnd=now+12000;
                p.sample(12000,spikeEnd,budget);
                continue;
            }
            if(spikeEnd&&!recovery){recovery=now-spikeEnd;probes+=p.recoveryProbe;}
            p.sample(1800,now+1800,budget);
            CHECK(p.action(p.midDue,i)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);++mid;
        }else{
            CHECK(a==Admission::budget);
            ++skips;
        }
        CHECK(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);++real;
    }
#ifdef QWFG_BUDGET_BASELINE
    const Us expected=250000;
#else
    const Us expected=100000;
#endif
    CHECK(real==120&&probes==1&&recovery>=expected&&recovery<expected+span);
    CHECK(mid+skips==118);
    std::cout<<"stable-spike span_us="<<span<<" real="<<real<<" mid="<<mid
             <<" budget_skips="<<skips<<" recovery_us="<<recovery<<"\n";
}

void tighterCadence(){
    Plan p(72,144,true,true);
    CHECK(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    // Job fit a 48 Hz budget. The subsequent 72 Hz arrivals cannot fit
    // that old estimate, although their actual worker has become cheap.
    p.sample(7500,start,9300);
    unsigned real=1,mid=0;Us recovery=0;
    for(Id i=2;i<=120;++i){
        Us now=start+Us(i-1)*p.step;
        auto a=p.take({i,now,now},now,true);
        if(a==Admission::generate){
            if(!recovery){
                recovery=now-start;
#ifndef QWFG_BUDGET_BASELINE
                CHECK(p.recoveryProbe);
#endif
            }
            p.sample(1800,now+1800,p.cutoff-now);
            CHECK(p.action(p.midDue,i)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);++mid;
        }else CHECK(a==Admission::budget);
        CHECK(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);++real;
    }
#ifdef QWFG_BUDGET_BASELINE
    const Us expected=1000000;
#else
    const Us expected=250000;
#endif
    CHECK(real==120&&recovery>=expected&&recovery<expected+p.step);
    std::cout<<"tighter-cadence real="<<real<<" mid="<<mid
             <<" recovery_us="<<recovery<<"\n";
}

#ifndef QWFG_BUDGET_BASELINE
void guards(){
    Plan p(72,144,true,true);
    for(unsigned i=0;i<stableSamples;++i)p.sample(1800,start+i*20000,9000);
    Us t=start+stableSamples*20000;
    p.sample(12000,t,9000);
    CHECK(p.overBudget&&p.probeDelay==stableRetry&&!p.healthyRun);
    p.sample(12000,t+stableRetry,9000);
    CHECK(p.probeDelay==transientRetry);
    p.sample(12000,t+stableRetry+transientRetry,9000);
    CHECK(p.probeDelay==500000);
    p.sample(12000,t+stableRetry+transientRetry+500000,9000);
    CHECK(p.probeDelay==adaptiveRetry);
    p.reset();
    CHECK(!p.healthyRun&&!p.healthyCost&&!p.sampleBudget);
    // No early probe from a stale healthy history or a nearly-full budget.
    for(unsigned i=0;i<stableSamples;++i)p.sample(1800,start+i*20000,9000);
    p.sample(12000,t+transientRetry,9000);
    CHECK(p.probeDelay==transientRetry);
    p.reset();
    for(unsigned i=0;i<stableSamples;++i)p.sample(5500,start+i*20000,6000);
    p.sample(12000,t,6000);
    CHECK(p.probeDelay==transientRetry);
    // A 100 ms probe is still forbidden if the old cheap cost cannot fit.
    p.reset();
    CHECK(p.take({1,t,t},t,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,t);
    for(unsigned i=0;i<stableSamples;++i)p.sample(5700,t+i*20000,9300);
    t+=stableSamples*20000;
    p.sample(12000,t,9300);
    CHECK(p.probeDelay==stableRetry);
    // Keep a valid 72 Hz pair with only 5.5 ms remaining at admission.
    Us b=t+stableRetry+1000;
    p.last={1,b-p.step,b-p.step};
    CHECK(p.take({2,b,b},b+750,true)==Admission::budget&&!p.mid);
    CHECK(p.realDue==b+750);
    p.result(Kind::real,Draw::ok,p.realDue);
    // Even an expired prediction cannot bypass the hard minimum window.
    b+=p.step;
    CHECK(p.take({3,b,b},b+p.step*9/20-790,true)==Admission::budget&&!p.mid);
    p.reset();
    std::cout<<"stable, repeated, stale, tight and hard-deadline guards passed\n";
}
#endif

int main(){
    stableSpike(20833);
    stableSpike(13889);
    tighterCadence();
#ifndef QWFG_BUDGET_BASELINE
    guards();
#endif
}
