// SPDX-License-Identifier: MIT
// The same source builds against the unmodified A1.1 and 1037 headers.
#include <pacing.h>
#ifndef BASELINE
#include "phase_trace.h"
#endif
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)
enum class Load {clean,spikes,sustained,shift,present,stall,repeat};
struct Stats {
    unsigned real=0,replaced=0,fg=0,budget=0,jobs=0,late=0,early=0;
    Us sum=0,peak=0,retry=0,previous=0;
    std::vector<Us> gaps;
    void submit(Us now){
        if(previous){CHECK(previous<now);gaps.push_back(now-previous);}
        previous=now;
    }
    void print(const std::string& tag){
        CHECK(real&&gaps.size()+1==real+fg);
        std::sort(gaps.begin(),gaps.end());
        auto pct=[&](int q){return gaps[(gaps.size()*q+99)/100-1];};
        std::cout<<tag<<" real="<<real<<" replaced="<<replaced<<" fg="<<fg<<" budget="<<budget<<" jobs="<<jobs
                 <<" late="<<late<<" early="<<early<<" retry_us="<<retry
                 <<" age_mean_us="<<sum/real<<" age_max_us="<<peak
                 <<" gap95_us="<<pct(95)<<" gap99_us="<<pct(99)<<'\n';
    }
};
Stats simulate(bool fast,unsigned hz,unsigned rate,Load load){
    unsigned cap=autoCap(hz);
#ifdef BASELINE
    CHECK(!fast);
    Plan p(cap,hz,true,true);
#else
    Plan p(cap,hz,true,true,false,fast);
#endif
    Source input(cap,true);
    Stats s;
    Us source=1000000,finish=0,cost=0,window=0,end=0,firstMiss=0;
    unsigned accepted=0;
    auto drain=[&](Us now){
        if(finish&&now>=finish){
#ifdef BASELINE
            p.sample(cost,now,window);
#else
            p.sample(cost,now,window,cost<window,finish);
#endif
            finish=0;
        }
    };
    for(unsigned i=0;i<600;++i){
        unsigned fps=load==Load::shift?(i<200?48:i<400?72:36):rate;
        source+=period(fps);
        if(load==Load::stall&&i%101==80)source+=300000;
        Us arrival=source-4000;
        Us now=arrival+200+(i*71)%180;
        if(input.accept(source,arrival)!=Source::Take::frame)continue;
        now=std::max(now,end);
        drain(now);
        ++accepted;
        Frame f{input.serial,source,arrival};
        auto a=p.take(f,now,!finish);
        CHECK(a!=Admission::stale&&!p.stopped);
        s.budget+=p.skip==Skip::budget;
        if(a==Admission::generate){
            CHECK(!finish);
#ifndef BASELINE
            if(std::string(p.decision.reason)=="early_probe"){
                ++s.early;
                CHECK(fast&&p.decision.slack>0&&p.decision.age>=40000&&p.decision.age<100000);
            }
#endif
            ++s.jobs;
            if(firstMiss&&!s.retry)s.retry=now-firstMiss;
            cost=2550+i*137%950;
            if((load==Load::spikes||load==Load::shift||load==Load::present)&&i%50==20)cost=12500;
            if(load==Load::sustained||(load==Load::repeat&&i>=20&&i<300))cost=35000;
            if(load==Load::repeat&&i==20)cost=12500;
            if(load==Load::stall&&i%57==38)cost=42000;
            window=p.cutoff-now;finish=now+cost;
            if(cost>=window){
                if(!firstMiss)firstMiss=finish;
                ++s.late;now=p.cutoff;
                CHECK(p.action(now,0)==Kind::real);
            }else{
                now=std::max(finish,p.midDue);
                drain(now);
                CHECK(p.action(now,f.id)==Kind::mid);
                ++s.fg;s.submit(now);
                now+=200;p.result(Kind::mid,Draw::ok,now);p.samplePresent(200,now);
                CHECK(p.action(now,f.id)!=Kind::mid);
            }
        }
        now=std::max(now,p.realDue);
        // In the rate switch the faster next frame may preempt the real.
        if(load==Load::shift&&i+1<600){
            Us next=arrival+period(i+1<200?48:i+1<400?72:36)+200+(i+1)*71%180;
            if(now>=next){++s.replaced;continue;}
        }
        CHECK(now>=source&&now<p.expiry&&p.action(now,0)==Kind::real);
        CHECK(p.pending.id==f.id);
        s.submit(now);s.sum+=now-source;s.peak=std::max(s.peak,now-source);++s.real;
        Us draw=load==Load::present?4400:200;
        end=now+draw;
        p.result(Kind::real,Draw::ok,end);p.samplePresent(draw,end);
        CHECK(!p.pending.id&&p.action(end,0)==Kind::wait);
    }
    CHECK(s.real+s.replaced==accepted&&s.jobs==s.fg+s.late&&s.peak<maxAge(p.step));
    return s;
}
#ifndef BASELINE
void policy(){
    // Do not turn missing samples, stale history, cancellations or a
    // congested presenter into evidence of cheap worker service.
    BudgetRecovery b;
    for(unsigned i=0;i<6;++i)b.observe(3300,9000,10000+i*10000,true,false,true);
    b.observe(12000,9000,80000,true,true,false);
    CHECK(b.peak==3300);
    CHECK(!b.qualifies(125000,9000,9000,200,20833,20833));
    b.goodReals=2;
    CHECK(b.qualifies(125000,9000,9000,200,20833,20833));
    CHECK(!b.qualifies(119999,9000,9000,200,20833,20833));
    CHECK(!b.qualifies(180000,9000,9000,200,20833,20833));
    CHECK(!b.qualifies(125000,9000,9000,4000,20833,20833));
    CHECK(!b.qualifies(125000,5000,9000,200,20833,20833));
    CHECK(!b.qualifies(125000,9000,9000,200,20833,17000));
    b.observe(1800,9000,140000,true,false,false);
    CHECK(!b.count&&!b.peak);
    Plan p(72,144,true,true,false,true);
    p.recovery.goodReals=2;p.reset();CHECK(!p.recovery.goodReals);
    CHECK(p.take({1,1000000,996000},996300,true)==Admission::seed);
    PhaseTrace trace;trace.begin(p,996300,Admission::seed);
    trace.completed({1,3700,8800,1000000,true,false});
    std::ostringstream out;trace.csv(out,123);
    CHECK(out.str().find("drained,3700,8800,5100")!=std::string::npos);
}
#endif
int main(){
    const Load cases[]={Load::clean,Load::spikes,Load::spikes,Load::shift,Load::sustained,Load::present,Load::stall,Load::repeat};
    const char* labels[]={"clean48","spikes47","spikes48","shift","sustained","present","stall","repeat"};
    for(int i=0;i<8;++i){
        unsigned fps=i==1?47:48;
        auto a=simulate(false,144,fps,cases[i]);a.print(std::string("legacy/")+labels[i]);
#ifndef BASELINE
        auto b=simulate(true,144,fps,cases[i]);b.print(std::string("a2/")+labels[i]);
        CHECK(a.real==b.real&&b.real+b.replaced==600&&b.peak<=a.peak);
        if(i==0)CHECK(a.fg==599&&a.fg==b.fg);
        if(i==1||i==2)CHECK(b.fg>a.fg&&b.retry<a.retry&&b.budget<a.budget&&b.late==a.late);
        if(i==4||i==5||i==6)CHECK(!b.early&&b.fg==a.fg);
        if(i==4)CHECK(b.jobs==a.jobs&&b.jobs<20);
        if(i==7)CHECK(b.early==1&&b.late<15&&b.fg>200);
#endif
    }
#ifndef BASELINE
    policy();
    for(auto hz:{60u,120u,144u,165u})for(auto fps:{47u,48u,60u,72u}){
        auto a=simulate(false,hz,fps,Load::spikes);
        auto b=simulate(true,hz,fps,Load::spikes);
        CHECK(b.real==a.real&&b.fg>=a.fg&&b.real>200);
    }
#endif
}
