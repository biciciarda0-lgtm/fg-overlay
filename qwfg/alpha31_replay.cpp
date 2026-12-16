// SPDX-License-Identifier: MIT
// Virtual microseconds. Counts model scheduling, not physical scanout.
#include "pacing.h"
#include <iostream>
#include <stdexcept>
using namespace qw;
namespace {
void check(bool ok){if(!ok)throw std::runtime_error("Alpha 3.1 scheduling invariant");}
struct Stats {unsigned accepted=0,real=0,mid=0,skipped=0,late=0;};
Stats replay(int scenario,bool revised){
    Source src(72,true,true);
    Plan p(72,144,true,true,false,false,false,false,true,true,true,true);
    src.paced31=p.paced31=revised;
    Stats s;
    constexpr Us start=1000000;
    Us available=start,worker=start,previous=0;
    Us duration=0,budget=0;
    RequestCost stages{};
    bool published=false;
    for(Us t=start,i=0;t<start+120000000;++i){
        const unsigned rates[]={30,60,unsigned(68+i*7%15),unsigned(40+i*17%81),72,144};
        const Us stamp=t;
        t+=period(rates[scenario]);
        if(src.accept(stamp,stamp)!=Source::Take::frame)continue;
        check(!previous||stamp-previous>=src.interval*2/3);
        previous=stamp;
        ++s.accepted;
        check(s.accepted<=2+(stamp-start)/src.interval);
        Us now=std::max(stamp,available);
        if(duration&&worker<=now){
            p.sample(duration,now,budget,published,worker,false,stages);
            duration=0;
        }
        const auto a=p.take({src.serial,stamp,stamp},now,worker<=now);
        check(a!=Admission::stale);
        if(a==Admission::budget)++s.skipped;
        if(a==Admission::generate){
            const Us cost=scenario==4&&i%41<2?11500:(i%17<2?5100:2200);
            const Us gpu=cost==11500?9500:300;
            worker=now+cost;
            const Us window=p.cutoff-now;
            const bool ready=worker<p.cutoff;
            const Us draw=std::min(p.cutoff,std::max(worker,p.midDue));
            if(p.action(draw,ready?src.serial:0)==Kind::mid){
                check(draw<p.cutoff&&draw<p.realDue);
                p.samplePresent(400,draw+400);
                p.result(Kind::mid,Draw::ok,draw+400);
                ++s.mid;
                now=draw+400;
            }else{++s.late;now=draw;}
            // A late worker still owns its resources until completion.
            duration=cost;budget=window;published=ready;
            stages=RequestCost::split(cost,100,cost-200,gpu);
        }
        now=std::max(now,p.realDue);
        check(p.action(now,0)==Kind::real);
        available=now+400;
        p.samplePresent(400,available);
        p.result(Kind::real,Draw::ok,available);
        ++s.real;
    }
    check(s.real==s.accepted&&s.mid<s.real);
    return s;
}
}
int main(){
    for(int i=0;i<6;++i){
        auto a=replay(i,false),b=replay(i,true);
        if(i==0)check(a.real==b.real&&a.mid==b.mid&&a.late==b.late);
        check(b.real>=a.real&&b.mid>=a.mid&&b.late<=a.late);
        unsigned version=30;
        for(auto v:{a,b})std::cout<<"policy="<<version++<<" scenario="<<i<<" real="<<v.real<<" mid="<<v.mid
            <<" budget="<<v.skipped<<" late="<<v.late<<'\n';
    }
}
