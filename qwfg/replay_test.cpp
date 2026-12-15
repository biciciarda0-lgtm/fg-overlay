// SPDX-License-Identifier: MIT
// Build this same trace against the actual release header or the working tree.
#include <pacing.h>
#include <iostream>
#include <stdexcept>
using namespace qw;
void replay(unsigned cap,unsigned duplicates){
    Source s(cap);
    Plan p(cap,144,true);
    unsigned reals=0,mids=0,rejected=0;
    Id token=0;
    auto check=[](bool ok){if(!ok)throw std::runtime_error("Capture replay failure");};
    for(unsigned i=0;i<120;++i){
        Us t=1000000+i*p.step;
        check(s.accept(t,t)==Source::Take::frame);
        auto id=s.serial;
        auto admission=p.take({id,t,t},t,true);
        if(admission==Admission::generate){
            check(p.action(p.midDue,id)==Kind::mid && 2*id-1>token);
            p.result(Kind::mid,Draw::ok,p.midDue);
            token=2*id-1;++mids;
        }
        check(p.action(p.realDue,id)==Kind::real && 2*id>token);
        p.result(Kind::real,Draw::ok,p.realDue);
        token=2*id;++reals;
        for(unsigned d=0;d<duplicates;++d){
            check(s.accept(t,t+p.step-500+d*100)==Source::Take::invalid);
            ++rejected;
        }
    }
#ifdef QWFG_BASELINE
    constexpr bool old=true;
#else
    constexpr bool old=false;
#endif
    std::cout<<(old?"1.0.0":"current")<<" simulated cap="<<cap<<" hz=144 duplicates="<<duplicates
             <<" real="<<reals<<" mid="<<mids<<" rejects="<<rejected<<" serial="<<s.serial<<std::endl;
    check(reals==120 && rejected==120*duplicates && mids==(old&&duplicates?0:119));
    check(s.serial==120+(old?rejected:0));
}
int main(){
    for(auto cap:{30u,60u,72u})for(auto n:{0u,1u,3u})replay(cap,n);
}
