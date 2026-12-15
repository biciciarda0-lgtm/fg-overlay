// SPDX-License-Identifier: MIT
#include "diagnostics.h"
#include <iostream>
#include <stdexcept>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(#x);}while(0)
int main(){
    Source old(72,true),recovered(72,true,true);
    Plan plan(72,144,true,true,false,false,false,false,true,true), oldPlan(72,144,true,true,false,false,false,false,true);
    unsigned oldCount=0,newCount=0,extra=0,generated=0,oldGenerated=0;
    for(unsigned i=0;i<120;++i){
        const Us raw=1000000+i*33333,lead=i>=10&&i%12>=5&&i%12<=8?8500:4500,arrival=raw-lead;
        if(old.accept(raw,arrival)==Source::Take::frame){
            ++oldCount;
            auto oldAdmission=oldPlan.take({old.serial,raw,arrival,old.trusted},arrival,true);
            CHECK(oldAdmission!=Admission::stale);
            if(oldAdmission==Admission::generate){
                CHECK(oldPlan.action(oldPlan.midDue,old.serial)==Kind::mid);
                oldPlan.result(Kind::mid,Draw::ok,oldPlan.midDue);
                ++oldGenerated;
            }
            CHECK(oldPlan.action(oldPlan.realDue,old.serial)==Kind::real);
            oldPlan.result(Kind::real,Draw::ok,oldPlan.realDue);
        }
        CHECK(recovered.accept(raw,arrival)==Source::Take::frame);
        ++newCount;
        Frame f{recovered.serial,raw,arrival,recovered.trusted,{},recovered.earlyClock};
        bool wasTrusted=plan.last.trusted;
        auto admission=plan.take(f,arrival,true);
        CHECK(admission!=Admission::stale);
        CHECK(plan.pending.source==raw&&plan.pending.arrival==arrival);
        if(f.earlyClock){++extra;CHECK(!f.trusted);CHECK(admission!=Admission::generate);}
        if(!wasTrusted)CHECK(admission!=Admission::generate);
        if(admission==Admission::generate){
            CHECK(f.trusted&&wasTrusted);
            auto mid=plan.midDue;
            CHECK(plan.action(mid,f.id)==Kind::mid);
            plan.result(Kind::mid,Draw::ok,mid);
            ++generated;
        }
        CHECK(plan.realDue>=raw);
        CHECK(plan.action(plan.realDue,f.id)==Kind::real);
        plan.result(Kind::real,Draw::ok,plan.realDue);
    }
    CHECK(newCount==120&&newCount-oldCount==extra&&extra>0&&generated>0);
    const Us stamp=1000000+120*33333;
    CHECK(recovered.accept(stamp,stamp-12000)==Source::Take::invalid);
    CHECK(recovered.reason==Source::Reject::future);
    CHECK(recovered.accept(stamp,stamp-8500)==Source::Take::invalid);
    CHECK(recovered.accept(stamp,stamp-4500)==Source::Take::frame);
    CHECK(recovered.accept(stamp,stamp-4500)==Source::Take::invalid);
    CHECK(recovered.reason==Source::Reject::duplicate);
    recovered.gap();
    CHECK(recovered.accept(stamp+33333,stamp+33333-8500)==Source::Take::invalid);
    Source cold(72,true,true);
    CHECK(cold.accept(stamp,stamp-8500)==Source::Take::invalid);
    Plan legacy(72,144,true,true,false,false,false,false,true);
    CHECK(legacy.take({1,stamp,stamp-8500,false,{},true},stamp-8500,true)==Admission::stale);
    plan.reset();
    CHECK(plan.take({1,stamp,stamp-8500,true,{},true},stamp-8500,true)==Admission::stale);
    CHECK(plan.take({1,stamp,stamp-12000,false,{},true},stamp-12000,true)==Admission::stale);
    CHECK(plan.take({1,stamp,stamp-8500,false,{},true},stamp-9000,true)==Admission::stale);
    // Clock-valid traffic must receive identical source IDs, admissions,
    // midpoint and real deadlines under the reference and QW policy.
    Source srcA(72,true),srcB(72,true,true);
    Plan ref(72,144,true,true,false,false,false,false,true),
         qw(72,144,true,true,false,false,false,false,true,true);
    for(unsigned i=0;i<160;++i){
        Us raw=5000000+i*33333,now=raw-4000-Us(i%4)*250;
        CHECK(srcA.accept(raw,now)==srcB.accept(raw,now));
        CHECK(srcA.serial==srcB.serial&&srcA.trusted==srcB.trusted&&!srcB.earlyClock);
        CHECK(ref.take({srcA.serial,raw,now,srcA.trusted},now,true)==
                 qw.take({srcB.serial,raw,now,srcB.trusted},now,true));
        CHECK(ref.midDue==qw.midDue&&ref.realDue==qw.realDue&&ref.cutoff==qw.cutoff);
        if(ref.mid){
            ref.result(Kind::mid,Draw::ok,ref.midDue);
            qw.result(Kind::mid,Draw::ok,qw.midDue);
        }
        ref.result(Kind::real,Draw::ok,ref.realDue);
        qw.result(Kind::real,Draw::ok,qw.realDue);
    }
    PresentGaps gaps;
    CHECK(!gaps.total()&&!gaps.percentileUpper(95));
    for(unsigned i=0;i<95;++i)gaps.add(7000);
    for(unsigned i=0;i<4;++i)gaps.add(34000);
    gaps.add(251000);
    CHECK(gaps.total()==100&&gaps.percentileUpper(95)==7000&&gaps.percentileUpper(99)==34000&&
          gaps.percentileUpper(100)==251000&&gaps.worst==251000&&gaps.over100()==1);
    std::cout<<"baseline accepted="<<oldCount<<", QW accepted="<<newCount<<", early real-only="<<extra
             <<", baseline generated="<<oldGenerated<<", QW generated="<<generated<<" (synthetic, not hardware FPS)\n";
}
