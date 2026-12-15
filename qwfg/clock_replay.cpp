// SPDX-License-Identifier: MIT
// Compile unchanged against each production header. No graphics or sleeps.
#include <pacing.h>
#include <iostream>
#include <stdexcept>
using namespace qw;
#define VERIFY(expr) do{if(!(expr))throw std::runtime_error(#expr);}while(0)
int main(){
    Source source(60);
    Plan p(60,144,true);
    unsigned real=0,mid=0,jobs=0,clockSkips=0;
    Id cursor=0;
    Us priorEnd=0;
    // One source sample per three refresh periods, with small source jitter
    // and a varying, positive SystemRelativeTime lead. No offset correction.
    constexpr Us jitter[]={0,80,-60,0,0,0,0,0};
    constexpr Us lead[]={3000,3850,4500,4200,6000,4000,3700,3300};
    for(unsigned i=0;i<120;++i){
        Us raw=1000000+Us(i)*1000000/48+jitter[i%8];
        Us arrival=raw-lead[i%8];
        VERIFY(arrival>priorEnd);
        VERIFY(source.accept(raw,arrival)==Source::Take::frame);
        Id id=source.serial;
        Us now=arrival+300; // simulated ownership copy
        auto a=p.take({id,raw,arrival,source.trusted},now,true);
        VERIFY(p.pending.source==raw && p.pending.arrival==arrival);
        clockSkips+=p.skip==Skip::clock;
        VERIFY(p.realDue>=raw);
        if(a==Admission::generate){
            ++jobs;
            Us cost=1900+100*(i%3);
            Us ready=now+cost;
            VERIFY(p.action(ready-1,0)==Kind::wait);
            p.sample(cost,ready);
            Us due=std::max(ready,p.midDue);
            if(raw-1>=ready&&raw-1<due)VERIFY(p.action(raw-1,id)==Kind::wait);
            VERIFY(p.action(due,id)==Kind::mid && cursor<2*id-1);
            p.result(Kind::mid,Draw::ok,due);
            ++mid;cursor=2*id-1;
            if(raw-1>=due)VERIFY(p.action(raw-1,id)==Kind::wait);
        }else VERIFY(p.action(raw-1,id)==Kind::wait);
        VERIFY(p.action(p.realDue,id)==Kind::real && cursor<2*id);
        priorEnd=p.realDue;
        p.result(Kind::real,Draw::ok,priorEnd);
        ++real;cursor=2*id;
    }
#ifdef QWFG_CLOCK_BASELINE
    constexpr bool baseline=true;
#else
    constexpr bool baseline=false;
#endif
    std::cout<<(baseline?"1.0.1":"current")<<" simulated 48 Hz cap=60 display=144 lead_us=3000..6000"
             <<" real="<<real<<" jobs="<<jobs<<" mid="<<mid<<" skip_clock="<<clockSkips<<std::endl;
    VERIFY(real==120 && jobs==mid && mid==(baseline?0:119) && clockSkips==(baseline?119:0));
}
