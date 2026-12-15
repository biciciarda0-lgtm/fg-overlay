// SPDX-License-Identifier: MIT
// Build with -DPINNED_1037 and the unmodified 1037 include directory
// to run exactly the same virtual input against the published Plan.
#include <pacing.h>
#ifndef PINNED_1037
#include "phase_trace.h"
#endif
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)
constexpr Us start=1000000;

Us percentile(std::vector<Us> v,unsigned pct){
    CHECK(!v.empty());
    std::sort(v.begin(),v.end());
    return v[(pct*v.size()+99)/100-1];
}
struct Stats {
    unsigned real=0,fg=0,orphan=0;
    std::vector<Us> transitions,gaps,ages;
    Us last=0,realAt=0,source=0;
    bool hadMid=false;
    void submit(Us t){
        CHECK(t>last);
        if(last)gaps.push_back(t-last);
        last=t;
    }
    void finish(Frame f,bool sent,Us t){
        submit(t);
        if(real&&sent!=hadMid)
            transitions.push_back(std::abs((t-realAt)-(f.source-source)));
        ages.push_back(t-f.source);
        ++real;hadMid=sent;source=f.source;realAt=t;
    }
    void print(const char* label)const{
        std::cout<<label<<" real="<<real<<" fg="<<fg<<" orphan="<<orphan<<" transitions="<<transitions.size()
            <<" transition_error_p95_us="<<percentile(transitions,95)
            <<" gap_p95_us="<<percentile(gaps,95)<<" gap_p99_us="<<percentile(gaps,99)
            <<" age_p95_us="<<percentile(ages,95)<<" age_mean_us=";
        Us sum=0;for(auto a:ages)sum+=a;
        std::cout<<sum/Us(real)<<'\n';
    }
};

// A latest-only mailbox. Next arrival preempts unfinished work. All
// timestamps are integer us. No driver, actual game data or GPU involved.
Stats replay(bool stable,unsigned hz,unsigned rate,bool quantized=false){
    unsigned cap=autoCap(hz);
#ifdef PINNED_1037
    CHECK(!stable);
    Plan p(cap,hz,true,true);
#else
    Plan p(cap,hz,true,true,stable);
#endif
    Stats r;
    Us source=start,available=0;
    auto span=[&](int i){
        if(quantized)return period(144)*(2+(i*7%5)%3);
        return period(rate?rate:i<120?48:i<240?72:36);
    };
    auto lead=[](int i){return 3500+(i*83%401);};
    for(int i=0;i<360;++i){
        Id id=Id(i)+1;
        if(i)source+=span(i);
        Frame f{id,source,source-lead(i)};
        Us now=f.arrival+300+(i*97%191);
        Us next=source+span(i+1)-lead(i+1);
        CHECK(available<=now);
        // Repeated worker pressure plus isolated credit, rejection,
        // missing completion and deadline failures. Identical in A/B.
        auto a=p.take(f,now,i%9!=2&&i%9!=3);
        CHECK(a!=Admission::stale);
        Us due=p.realDue;
        bool sent=false;
        if(a==Admission::generate){
            if(i%31==7){
                p.deferForCredit(now);
                CHECK(p.action(now,0)==Kind::wait);
                now+=500;p.grant();
            }else if(i%37==8){
                now+=450;
                CHECK(p.action(now,0,id)!=Kind::mid);
            }else if(i%41==9){
                now=p.cutoff;
                CHECK(p.action(now,id)!=Kind::mid);
            }else{
                Us work=i%5==0?1:1800+i*61%450;
                p.sample(work,now+work,p.cutoff-now);
                now=std::max(p.midDue,now+work);
                if(p.action(now,id)==Kind::mid){
                    r.submit(now);++r.fg;sent=true;
                    now+=150;p.result(Kind::mid,Draw::ok,now);
                    p.samplePresent(150,now);
                    CHECK(p.action(now,id)!=Kind::mid);
                }
            }
        }
        if(stable)CHECK(p.realDue==due);
        now=std::max(now,p.realDue);
        if(now>=next){r.orphan+=sent;continue;}
        CHECK(now>=source&&now<p.expiry);
        CHECK(p.action(now,id)==Kind::real);
        r.finish(f,sent,now);
        available=now+150;
        p.result(Kind::real,Draw::ok,available);
        p.samplePresent(150,available);
        CHECK(p.action(available,id)==Kind::wait);
    }
    return r;
}

#ifndef PINNED_1037
Plan pair(){
    Plan p(72,144,true,true,true);
    CHECK(p.take({1,start,start},start,true)==Admission::seed);
    CHECK(p.action(p.realDue,0)==Kind::real);
    p.result(Kind::real,Draw::ok,p.realDue);
    Us t=start+period(48);
    CHECK(p.take({2,t,t},t,true)==Admission::generate);
    return p;
}
void faults(){
    auto base=pair();
    Us t=base.pending.source,due=base.realDue;
    for(int i=0;i<8;++i){
        Plan p=base;
        switch(i){
        case 0:p.deferForCredit(t);p.grant();break;
        case 1:CHECK(p.action(t,0,2)==Kind::wait);break;
        case 2:CHECK(p.action(p.cutoff,2)==Kind::wait);break;
        case 3:p.result(Kind::mid,Draw::late,p.midDue);break;
        case 4:p.result(Kind::mid,Draw::credit,p.midDue);
            CHECK(p.action(p.cutoff,2)==Kind::wait);p.grant();break;
        case 5:p.result(Kind::mid,Draw::drawing,p.midDue);
            CHECK(p.sleep(p.midDue,2)>=150);
            CHECK(p.action(p.cutoff,2)==Kind::wait);break;
        case 6:CHECK(p.action(t,0)==Kind::wait);
            CHECK(p.action(p.midDue,2)==Kind::mid);
            p.result(Kind::mid,Draw::ok,p.midDue);break;
        case 7:CHECK(p.action(p.midDue,1)==Kind::wait);
            CHECK(p.action(p.cutoff,0)==Kind::wait);break;
        }
        CHECK(p.realDue==due&&!p.mid);
        CHECK(p.action(due-1,2)==Kind::wait&&p.action(due,2)==Kind::real);
        p.result(Kind::real,Draw::ok,due);
        CHECK(p.action(due+1,2)==Kind::wait);
    }
    Plan p=base;
    p.deferForCredit(t);
    CHECK(p.action(due,0)==Kind::wait&&p.sleep(due)>0);
    CHECK(p.action(p.expiry,0)==Kind::expired&&!p.pending.id);
    p.grant();
    Us u=t+300000;
    CHECK(p.take({4,u,u},u,true)==Admission::cadence&&p.realDue==u);
    p.result(Kind::real,Draw::ok,u);
    CHECK(p.take({5,u+maxLead(p.step)+1,u},u,true)==Admission::stale);
    CHECK(p.take({5,u,u},u,true)==Admission::stale);
    CHECK(p.take({5,u+1,u+1},u+100000,true)==Admission::stale);
    // A real delayed by the driver can only affect subsequent tickets.
    p=base;p.dropMid(t);
    CHECK(p.action(due,0)==Kind::real);
    p.result(Kind::real,Draw::drawing,due);
    CHECK(p.action(due+999,0)==Kind::wait&&p.realDue==due);
    CHECK(p.action(due+1000,0)==Kind::real);
    p.result(Kind::real,Draw::ok,due+9000);
    CHECK(p.take({3,t+20000,t+20000},t+20000,true)==Admission::pressure);
    CHECK(p.phase.offset==0&&p.realDue>=due+9000+minPresentGap(144));
    CHECK(p.action(p.realDue,0)==Kind::real);
    p.result(Kind::real,Draw::ok,p.realDue);
    CHECK(p.take({4,t+40000,t+40000,false},t+40000,true)==Admission::cadence);
    CHECK(p.skip==Skip::clock&&p.phase.offset==0);
    p=base;
    Publication pub;pub.arm(2);
    CHECK(p.take({3,t+20000,t+20000},t+20000,true)==Admission::pressure);
    pub.cancel();CHECK(!pub.finish(2,true));
    CHECK(!p.mid&&p.action(t+20000,2)==Kind::real);
    p.reset(); // focus loss; minimize/stop clears tickets too
    CHECK(!p.pending.id&&!p.phase.offset&&p.action(u,2)==Kind::wait);
    CHECK(!inFocusEpoch({4,u-1,u},u));
    CHECK(p.take({5,u,u},u,true)==Admission::seed);
    p.stop();CHECK(p.action(u+20000,5)==Kind::wait&&!p.pending.id);
    CHECK(p.take({6,u+20000,u+20000},u+20000,true)==Admission::stale);
    for(bool x2:{false,true}){
        Plan off(72,x2?60:144,x2,true,true);
        CHECK(!off.stable);
        CHECK(off.take({1,t,t},t,true)==Admission::seed&&off.realDue==t);
    }
}
void overload(){
    auto p=pair();
    Us t=p.pending.source;
    p.dropMid(t);
    p.result(Kind::real,Draw::ok,p.realDue);
    p.sample(35000,t+36000,6000);
    p.sample(35000,t+72000,6000);
    CHECK(p.probeDelay==500000);
    for(Id i=3;i<=45;++i){
        Us now=t+72000+Us(i-2)*period(72);
        auto a=p.take({i,now,now},now,true);
        if(i<38)CHECK(a!=Admission::generate);
        if(i==18)CHECK(p.realDue==now);
        if(i==45)CHECK(a==Admission::generate&&p.realDue-now==p.step*3/4);
        CHECK(p.realDue>=now&&p.realDue-now<=12000);
        if(p.mid)p.result(Kind::mid,Draw::ok,p.midDue);
        CHECK(p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);
    }
}
// Exercise the production Source cap even above half-refresh. Count
// losses only after acceptance. Missing FG must never lose a real here.
void filtered(unsigned hz,unsigned rate){
    unsigned cap=autoCap(hz);
    Source source(cap,true);
    Plan p(cap,hz,true,true,true);
    unsigned accepted=0,real=0;
    Us end=0;
    for(int i=0;i<500;++i){
        Us t=start+i*period(rate);
        Us now=t-(i%7)*300;
        if(source.accept(t,now)!=Source::Take::frame)continue;
        ++accepted;
        CHECK(end<=now);
        CHECK(p.take({source.serial,t,now},now,true)!=Admission::stale);
        if(p.mid){
            Us at=std::max(now+1200,p.midDue);
            if(p.action(at,source.serial)==Kind::mid)p.result(Kind::mid,Draw::ok,at);
        }
        CHECK(p.action(p.realDue,0)==Kind::real&&p.realDue-t<=12000);
        end=p.realDue+100;
        p.result(Kind::real,Draw::ok,end);++real;
    }
    CHECK(real==accepted&&real>150);
}
void sustained(){
    Plan p(72,144,true,true,true);
    Us busy=0,window=0;
    unsigned jobs=0,reals=0,fast=0;
    for(int i=0;i<360;++i){
        Us t=start+i*period(72);
        if(busy&&busy<=t){p.sample(35000,busy,window);busy=0;}
        auto a=p.take({Id(i+1),t,t},t,!busy);
        if(a==Admission::generate){
            CHECK(!busy);
            ++jobs;busy=t+35000;window=p.cutoff-t;
            CHECK(p.action(p.cutoff,0)==Kind::wait);
        }
        fast+=p.realDue==t;
        CHECK(p.realDue-t<=12000&&p.action(p.realDue,0)==Kind::real);
        p.result(Kind::real,Draw::ok,p.realDue);++reals;
    }
    CHECK(reals==360&&jobs>=3&&jobs<12&&fast>100);
    std::cout<<"overload real="<<reals<<" jobs="<<jobs<<" zero_hold="<<fast<<'\n';
}
void telemetry(){
    PhaseTrace trace;
    auto p=pair();
    trace.begin(p,p.pending.source,Admission::generate);
    trace.draw(true,Draw::ok,p.midDue,p.midDue+10,false);
    p.result(Kind::mid,Draw::ok,p.midDue+10);
    trace.waited(p,p.midDue+10,p.realDue+20,false);
    trace.waited(p,p.realDue+20,p.realDue+30,true);
    CHECK(trace.rows.back().held>0&&trace.rows.back().creditWait==10);
    trace.draw(false,Draw::ok,p.realDue+35,p.realDue+50,true);
    CHECK(trace.previousFG);
    trace.begin(p,p.pending.source,Admission::generate);
    trace.focus();CHECK(!trace.previousFG);
    std::ostringstream out;trace.csv(out,123);
    CHECK(out.str().find(",ok,ok,")!=std::string::npos);
    CHECK(out.str().find(",35,")!=std::string::npos);
    CHECK(out.str().find(",focus,")!=std::string::npos);
    for(size_t i=0;i<PhaseTrace::limit;++i)trace.begin(p,p.pending.source,Admission::generate);
    CHECK(trace.rows.size()==PhaseTrace::limit&&trace.omitted==2);
}
#endif
int main(){
    auto legacy=replay(false,144,48);
    legacy.print("legacy48");
    replay(false,144,0).print("legacySwitch");
    replay(false,144,0,true).print("legacyQuantized");
#ifndef PINNED_1037
    faults();overload();telemetry();
    for(auto hz:{60u,120u,144u,165u}){
        for(auto rate:{48u,60u,72u,0u}){
            // Higher-than-cap input belongs to Source. Plan receives
            // only accepted tickets; separately exercise refresh fallback.
            if(rate>autoCap(hz)||(rate==0&&hz<144))continue;
            auto before=replay(false,hz,rate),after=replay(true,hz,rate);
            CHECK(after.real==360&&after.real>=before.real&&!after.orphan);
            CHECK(after.fg>=before.fg&&after.fg>100);
            CHECK(percentile(after.ages,100)<=12000);
            CHECK(percentile(after.transitions,95)<percentile(before.transitions,95));
            CHECK(percentile(after.gaps,1)>=minPresentGap(hz));
            if(hz==144&&(rate==48||!rate))after.print(rate?"stable48":"stableSwitch");
        }
    }
    for(unsigned hz:{60u,120u,144u,165u})
        for(unsigned rate:{48u,60u,72u})filtered(hz,rate);
    sustained();
    auto q=replay(true,144,0,true);
    q.print("stableQuantized");
    auto old=replay(false,144,0,true);
    CHECK(q.real==360&&!q.orphan&&q.fg*old.real>=old.fg*q.real);
    CHECK(percentile(q.gaps,95)<percentile(old.gaps,95));
    CHECK(percentile(q.transitions,95)<500);
#endif
}
