// SPDX-License-Identifier: MIT
// Match identical virtual timestamps and host delays to both handoff orders.
#ifdef QWFG_CLOSE_FIRST
#include <pacing.h>
constexpr bool old=true;
#else
#include "diagnostics.h"
constexpr bool old=false;
#endif
#include <iostream>
#include <stdexcept>
#include <string_view>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(#x);}while(0)

void replay(unsigned rate,bool slowClose,bool pressure,bool slowPresent=false){
    Source source(72,true);
    Plan plan(72,144,true,true);
    unsigned real=0,fg=0,budget=0,late=0,pacing=0;
    Us prior=0,producer=0;
    for(unsigned i=0;i<120;++i){
        Us raw=1000000+Us(i)*1000000/rate;
        Us arrival=raw-4000;
        CHECK(arrival>producer);
        CHECK(source.accept(raw,arrival)==Source::Take::frame);
        auto id=source.serial;
        producer=arrival+300;
        Us offerTime=0;
        auto offer=[&]{offerTime=producer;};
        auto release=[&]{producer+=slowClose&&i%4==1?8000:100;};
#ifdef QWFG_CLOSE_FIRST
        // 1.0.3.4 captureLoop was Windows-only. Model its blocking order.
        release();offer();
#else
        finishCopy(offer,release);
#endif
        offerTime=std::max(offerTime,prior); // presentation owner can be blocked
        auto decision=plan.take({id,raw,arrival,source.trusted},offerTime,true);
        CHECK(decision!=Admission::stale);
        budget+=plan.skip==Skip::budget;pacing+=plan.skip==Skip::pacing;
        if(decision==Admission::generate){
            Us cost=pressure?17000:2400;
            Us ready=offerTime+cost;
            if(ready<plan.cutoff){
                Us due=std::max(plan.midDue,ready);
                CHECK(plan.action(due,id)==Kind::mid);
                plan.result(Kind::mid,Draw::ok,due+200);++fg;
            }else {++late;CHECK(plan.action(plan.cutoff,0)==Kind::real);}
            CHECK(ready<arrival+period(rate));
            plan.sample(cost,ready);
        }
        CHECK(plan.realDue>=raw&&plan.action(plan.realDue,0)==Kind::real);
        prior=plan.realDue+(slowPresent&&i%4==1?13300:200);
        plan.result(Kind::real,Draw::ok,prior);++real;
    }
    std::cout<<"simulated "<<(old?"1.0.3.4":"1.0.3.7")<<" source="<<rate<<" slow_close="<<slowClose
             <<" slow_present="<<slowPresent<<" pressure="<<pressure<<" real="<<real<<" fg="<<fg<<" budget="<<budget<<" pacing="<<pacing<<" late="<<late<<std::endl;
    CHECK(real==120);
    if(pressure)CHECK(fg==0&&budget>=100&&late<=4);
    else if(slowPresent)CHECK(fg==89&&pacing==30);
    else CHECK(fg==(old&&slowClose?89:119)&&fg+budget+late==119);
}

#ifndef QWFG_CLOSE_FIRST
void diagnostics(){
    Source source(60,true);
    CHECK(source.accept(1000000,1000000)==Source::Take::frame);
    CHECK(!preferCapture(source,1016667,0,1020000));
    CHECK(!preferCapture(source,1016667,1200000,1020000));
    CHECK(!preferCapture(source,1016667,1016000,1020000));
    CHECK(preferCapture(source,1016667,1018000,1020000));
    CHECK(preferCapture(source,1001000,1016667,1020000));
    CHECK(source.serial==1&&source.last==1000000&&source.bad==0);
    CHECK(source.accept(1016667,1020000)==Source::Take::frame&&source.serial==2);
    CHECK(requestedTicks(72)==130000&&requestedTicks(60)==160000&&requestedTicks(30)==330000);
    CHECK(nextHudMode(0,true)==2&&nextHudMode(1,true)==2&&nextHudMode(2,true)==0);
    CHECK(nextHudMode(0,false)==1&&nextHudMode(1,false)==2&&nextHudMode(2,false)==0);
    CHECK(requestedTicks(144)==60000&&requestedTicks(0)==500000);
    for(Us value:{0,1,9999,10000,120000,130000,166667}){
        CHECK(!changeInterval(false,value,130000));
        CHECK(changeInterval(true,value,130000)==(value<10000||value>130000));
    }
    CHECK(!changeInterval(true,-1,130000));
    Cadence bins;
    for(Us dt:{-1,0,3499,6944,13889,20833,27778,31500,99000})bins.add(dt);
    const std::array<uint64_t,7> expected{2,1,1,1,1,1,2};
    CHECK(bins.counts==expected&&difference(bins,bins).counts==Cadence{}.counts);
    PresentHistory h;
    CHECK(!h.record(0,2));
    CHECK(h.record(3,5)&&h.record(4,6));
    CHECK(h.observe(3,90,100,110)==5);
    CHECK(!h.observe(3,90,100,111));
    CHECK(!h.observe(4,90,101,112));
    CHECK(h.observe(4,91,101,112)==6);
    CHECK(!h.record(4,7)&&!h.observe(4,92,109,114));
    CHECK(h.record(5,7)&&!h.observe(5,92,115,114));
    CHECK(h.record(6,8));h.reset(); // disjoint, failed probe, hide
    CHECK(h.record(7,9)&&!h.observe(6,90,100,110));
    CHECK(!h.observe(7,89,104,110)&&!h.observe(7,91,104,110));
    CHECK(h.record(12,11)&&!h.observe(12,0,40,50));
    CHECK(h.record(13,12)&&!h.observe(13,91,0,50));
    CHECK(h.record(14,13)&&!h.observe(15,91,40,50));
    CHECK(h.record(16,14)&&h.record(144,20)&&!h.observe(16,91,40,50));
    CHECK(h.observe(144,92,41,50)==20);
    CHECK(markerPixel(31,4,4)<markerPixel(31,45,4));
    CHECK(markerPixel(32,4,4)>markerPixel(32,45,4));
    CHECK(markerPixel(2,17,4)>markerPixel(4,17,4));
    const uint8_t black[]={0,0,0,255},white[]={200,200,200,0},mid[]={100,100,100,128};
    ContentStats content;
    CHECK(std::string_view(content.category())=="unavailable");
    content.add(black,white,mid);
    CHECK(content.pixels==1&&content.mean(content.ab)==200&&content.mean(content.ag)==100&&
          content.mean(content.bg)==100&&std::string_view(content.category())=="distinct_sample");
    content={};content.add(black,white,black);
    CHECK(std::string_view(content.category())=="near_endpoint_sample");
    content={};content.add(black,black,black);
    CHECK(std::string_view(content.category())=="low_motion_sample");
}
#endif
int main(){
#ifndef QWFG_CLOSE_FIRST
    diagnostics();
#endif
    replay(48,false,false);
    replay(48,true,false);
    replay(72,false,false);
    replay(48,false,true);
    replay(48,false,false,true);
}
