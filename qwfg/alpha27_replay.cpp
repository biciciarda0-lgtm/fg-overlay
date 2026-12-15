#include <string>
// SPDX-License-Identifier: MIT
// Virtual timing: optional work only. No GPU throughput claims.
#include "pacing.h"
#include <iostream>
#include <stdexcept>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)
struct Result{unsigned real=0,mid=0,late=0,probes=0;Us firstRecovery=0;};
Result replay(bool next,int regime){
    Plan p(72,144,true,true,false,false,false,false,true,next);
    Result r;
    constexpr Us start=1000000,span=21000;
    Us spike=0;bool restored=false;
    for(Id id=1;id<=1200;++id){
        Us stamp=start+Us(id)*span, now=stamp-4000;
        auto a=p.take({id,stamp,now},now,true);
        CHECK(a!=Admission::stale);
        if(a==Admission::generate){
            CHECK(p.midDue<p.cutoff&&p.cutoff<p.realDue);
            const Us budget=p.cutoff-now;
            const bool bad=id>=100&&(regime==0?id==100:regime==1?id<300:true);
            const Us duration=bad?12000:3000;
            if(bad&&!spike)spike=now;
            if(p.recoveryProbe)++r.probes;
            bool delivered=duration<budget;
            if(delivered){
                CHECK(p.action(std::max(p.midDue,now+duration),id)==Kind::mid);
                p.result(Kind::mid,Draw::ok,std::max(p.midDue,now+duration)+500);
                ++r.mid;
                if(spike&&!bad&&!restored){r.firstRecovery=now-spike;restored=true;}
            }else{
                CHECK(p.action(p.cutoff,0)==Kind::real);++r.late;
            }
            p.sample(duration,now+duration,budget,delivered,now+duration);
        }
        const Us when=std::max(stamp,p.realDue);
        CHECK(p.action(when,0)==Kind::real);
        p.result(Kind::real,Draw::ok,when+500);
        p.samplePresent(500,when+500);++r.real;
    }
    return r;
}
int main(){
    for(int i=0;i<3;++i){
        const auto a=replay(false,i),b=replay(true,i);
        CHECK(a.real==1200&&b.real==1200);
        if(i==0)CHECK(b.mid>=a.mid&&b.firstRecovery<=a.firstRecovery);
        if(i==2)CHECK(b.late<=a.late+8); // bounded under sustained overload
        std::cout<<"regime="<<i<<" baseline mids="<<a.mid<<" a27 mids="<<b.mid
                 <<" baseline late="<<a.late<<" a27 late="<<b.late
                 <<" baseline recovery_us="<<a.firstRecovery<<" a27 recovery_us="<<b.firstRecovery
                 <<" probes="<<b.probes<<"\n";
    }
    Recovery27 r; r.observe(2500,9000,1000000,true,false);
    r.observe(15000,9000,1020000,false,false);
    r.real(true);r.real(true);
    CHECK(!r.probeEstimate(1059999,9000,600,21000,21000,1020000));
    CHECK(!r.probeEstimate(1060000,9000,4000,21000,21000,1020000));
    CHECK(!r.probeEstimate(1060000,9000,600,21000,10000,1020000));
    CHECK(r.probeEstimate(1060000,9000,600,21000,21000,1020000)==3150);
    r.consume(1060000);
    CHECK(!r.probeEstimate(1200000,9000,600,21000,21000,1020000));
    r.aborted();
    CHECK(!r.probeEstimate(1090000,9000,600,21000,21000,1020000));
    r.observe(15000,9000,1100000,false,true);r.real(true);r.real(true);
    CHECK(!r.cheap&&!r.goodAt);
    CHECK(!r.probeEstimate(1179999,9000,600,21000,21000,1100000));
    CHECK(r.probeEstimate(1180000,9000,600,21000,21000,1100000)==6000);
}
