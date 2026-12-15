// SPDX-License-Identifier: MIT
// Synthetic 144 Hz / ~48 Hz workload inspired by session summaries.
// No hardware claims; worker durations are generated, not recovered logs.
#include <pacing.h>
#include <iostream>
#include <stdexcept>
#include <string>
using namespace qw;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(std::to_string(__LINE__)+" " #x); } while(0)
struct Stats { unsigned real=0,fg=0,budget=0,requested=0; Us windows=0,age=0; };
Stats run(bool stable){
    Plan p(72,144,true,true,stable);
    Stats s;
    Us source=1000000,prevEnd=0;
    for(unsigned i=0;i<600;++i){
        // 3-refresh cadence. Variable cadence is covered by phase_replay.
        if(i)source+=period(144)*3;
        Us lead=4100+i*53%650;
        Frame f{Id(i)+1,source,source-lead};
        Us now=f.arrival+200+i*17%180;
        CHECK(now>=prevEnd);
        auto a=p.take(f,now,true);
        CHECK(a!=Admission::stale);
        Us real=p.realDue;
        if(p.skip==Skip::budget)++s.budget;
        if(a==Admission::generate){
            Us window=p.cutoff-now;
            ++s.requested;s.windows+=window;
            // Modest host costs plus repeatable fence/worker excursions.
            Us work=i%29==11?7800:i%19==8?6450:2650+i*173%1500;
            p.sample(work,now+work,window);
            auto mid=std::max(p.midDue,now+work);
            if(p.action(mid,f.id)==Kind::mid){
                ++s.fg;now=mid+250;
                p.result(Kind::mid,Draw::ok,now);
            } else now=mid;
        }
        if(stable)CHECK(p.realDue==real);
        now=std::max(now,p.realDue);
        CHECK(p.action(now,0)==Kind::real);
        if(stable)CHECK(p.realDue-f.source<=12000);
        s.age+=now-source;
        ++s.real;
        prevEnd=now+250;
        p.result(Kind::real,Draw::ok,prevEnd);
        p.samplePresent(250,prevEnd);
    }
    return s;
}
void print(const char* label,Stats s){
    std::cout<<label<<" real="<<s.real<<" fg="<<s.fg<<" budget_skip="<<s.budget
             <<" requested="<<s.requested<<" mean_window_us="<<s.windows/s.requested
             <<" mean_real_age_us="<<s.age/s.real<<'\n';
}
int main(){
    auto legacy=run(false),stable=run(true);
    print("legacy",legacy);print("stable",stable);
    CHECK(stable.real==600&&legacy.real==600);
#ifndef PINNED_ALPHA1
    CHECK(stable.fg>=legacy.fg*9/10);
    CHECK(stable.budget<100);
    CHECK(stable.windows/stable.requested>=8000);
#endif
}
