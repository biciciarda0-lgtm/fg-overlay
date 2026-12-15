// SPDX-License-Identifier: MIT
// Compare the same single-spike, otherwise cheap virtual workload against
// the pinned 1.0.3.5 scheduler. No real GPU, sleeps or display.
#include <pacing.h>
#include <iostream>
#include <stdexcept>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(#x);}while(0)
int main(){
    constexpr Us start=1000000;
    Plan p(72,144,true,true);
    CHECK(p.take({1,start,start},start,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,start);
    p.sample(30000,start);
    unsigned real=1,mid=0;Us first=0;
    for(Id i=2;i<=90;++i){
        Us t=start+Us(i-1)*p.step;
        auto admission=p.take({i,t,t},t,true);
        if(admission==Admission::generate){
            if(!first)first=t-start;
            p.sample(1800,t+1800);
            CHECK(p.action(p.midDue,i)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);
            ++mid;
        }else CHECK(admission==Admission::budget);
        CHECK(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);++real;
    }
#ifdef QWFG_PROBE_BASELINE
    constexpr Us wait=1000000;
#else
    constexpr Us wait=250000;
#endif
    CHECK(real==90&&first>=wait&&first<wait+p.step);
    std::cout<<"simulated first recovery_us="<<first<<" real="<<real<<" mid="<<mid<<"\n";
}
