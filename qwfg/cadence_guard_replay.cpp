// SPDX-License-Identifier: MIT
#include "pacing.h"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include "phase_trace.h"
using namespace qw;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(std::to_string(__LINE__)+" " #x); } while(0)
struct Input { Us source,arrival,admit; Id id; Us service=0; };
struct Stats {
    unsigned accepted=0,real=0,fg=0,replaced=0,clamps=0,budget=0,late=0,balanced=0,spikeProbes=0;
    Us end=0,age=0;
    std::vector<Us> gaps;
    unsigned shortGaps()const{return std::count_if(gaps.begin(),gaps.end(),[](Us x){return x<8000;});}
    Us p95(){std::sort(gaps.begin(),gaps.end());return gaps.empty()?0:gaps[(gaps.size()*95+99)/100-1];}
    void submit(Us now){
        if(end){CHECK(now>end);gaps.push_back(now-end);}
        end=now;
    }
    void print(const std::string& label){
        std::sort(gaps.begin(),gaps.end());
        std::cout<<label<<" accepted="<<accepted<<" real="<<real<<" fg="<<fg
            <<" replaced="<<replaced<<" clamps="<<clamps<<" budget="<<budget
            <<" late="<<late<<" spike_probes="<<spikeProbes<<" balanced="<<balanced<<" short_gaps="<<shortGaps()<<" age_mean_us="<<age/std::max(1u,real)
            <<" gap95_us="<<(gaps.empty()?0:gaps[(gaps.size()*95+99)/100-1])<<'\n';
    }
};
// Events, not a sequential simulation that implicitly finishes the real
// before admitting the next source. Model independent worker completion,
// deadline/arrival race and finite host drawing; no physical scanout claims.
Stats replay(const std::vector<Input>& inputs,bool guarded,bool spikes=false,
             Us draw=500,unsigned hz=144,bool balanced=false,bool stutter=false,int pattern=0,bool a24=false,bool a25=false){
    Plan p(autoCap(hz),hz,true,true,false,true,guarded,balanced,stutter,a24,a25);
    Stats s;
    Us now=0,workerEnd=0,workerCost=0,workerBudget=0;
    Id workerId=0,ready=0,lastToken=0;
    auto advance=[&](Us next){
        while(now<next){
            if(workerEnd&&workerEnd<=now){
                const bool published=p.mid&&p.pending.id==workerId&&workerEnd<p.cutoff;
                p.sample(workerCost,now,workerBudget,published,workerEnd);
                if(published)ready=workerId;
                workerEnd=0;
            }
            const bool priorMid=p.mid;
            auto action=p.action(now,ready);
            if(priorMid&&!p.mid)++s.late;
            if(action==Kind::expired){++s.late;++s.replaced;continue;}
            if(action==Kind::mid||action==Kind::real){
                auto f=p.pending;bool mid=action==Kind::mid;
                CHECK(mid||now>=f.source);
                const Id token=f.id*2-(mid?1:0);
                CHECK(token>lastToken);lastToken=token;
                s.submit(now);
                if(mid)++s.fg;else{++s.real;s.age+=now-f.source;}
                now+=draw;p.result(action,Draw::ok,now);p.samplePresent(draw,now);
                continue;
            }
            Us wake=next;
            if(workerEnd>now)wake=std::min(wake,workerEnd);
            if(p.pending.id){
                Us due=p.mid?(ready==p.pending.id?p.midDue:p.cutoff):p.realDue;
                if(due>now)wake=std::min(wake,due);
                if(p.expiry>now)wake=std::min(wake,p.expiry);
            }
            CHECK(wake>now);now=wake;
        }
    };
    for(auto f:inputs){
        advance(f.admit);
        if(now<f.admit)now=f.admit;
        if(p.pending.id)++s.replaced;
        auto result=p.take({f.id,f.source,f.arrival,true},now,!workerEnd);
        CHECK(result!=Admission::stale);
        ++s.accepted;
        s.clamps+=p.guardAdvance>0;
        s.balanced+=p.balancedShift!=0;
        s.budget+=p.skip==Skip::budget;
        if(result==Admission::generate){
            CHECK(!workerEnd&&p.midDue<p.cutoff&&p.cutoff<=p.realDue);
            s.spikeProbes+=std::string(p.decision.reason)=="spike_probe";
            workerId=f.id;
            workerCost=spikes&&f.id%50==20?12500:1500+(f.id*71)%600;
            // Host-side service spikes; unchanged input cadence and deadlines.
            if(pattern==1&&f.id%12==6)workerCost=12000;
            if(pattern==2&&f.id>=20&&f.id<320)workerCost=35000;
            if(pattern==3&&f.id%37==19)workerCost=26000;
            if(pattern==4&&f.id%10==6)workerCost=11500;
            if(pattern==5&&f.id%13==6)workerCost=11000;
            if(pattern==6&&f.id%17==7)workerCost=14000;
            if(pattern==7&&f.id%18==6)workerCost=10000;
            if(pattern==7&&f.id%18==7)workerCost=10000;
            if(pattern==8&&f.id>=6&&f.id<320)workerCost=12000;
            if(f.service>0)workerCost=f.service;
            workerBudget=p.cutoff-now;
            workerEnd=now+workerCost;
        }
    }
    advance(now+100000);
    CHECK(!p.pending.id&&s.real+s.replaced==s.accepted&&s.fg<s.accepted);
    return s;
}
std::vector<Input> inputs(const std::vector<Us>& spans,int n=600){
    std::vector<Input> out;Us source=1000000;
    for(int i=0;i<n;++i){
        source+=spans[i%spans.size()];
        Us arrival=source-4000+(i*79)%350;
        out.push_back({source,arrival,arrival+80+(i*11)%150,Id(i+1)});
    }
    return out;
}
void pair(const char* name,const std::vector<Input>& data,bool improve=false,bool spikes=false,
          Us draw=500,unsigned hz=144){
    auto old=replay(data,false,spikes,draw,hz),patch=replay(data,true,spikes,draw,hz);
    old.print(std::string("a2/")+name);patch.print(std::string("a21/")+name);
    if(improve){CHECK(old.replaced>100&&patch.replaced<old.replaced/10);
        CHECK(patch.real>old.real&&patch.fg>old.fg&&patch.clamps>100);}
    else if(data.size()==600){CHECK(patch.real>=old.real&&patch.fg>=old.fg);}
    if(std::string(name)=="144hz_48_spikes"){
        CHECK(patch.real==old.real&&patch.fg==old.fg&&patch.budget==old.budget&&patch.late==old.late);
    }
    if(std::string(name)=="144hz_30_quantized_spikes"){
        CHECK(patch.replaced<=2&&patch.fg>=580);
    }
}
void balancedCompare(const char* name,const std::vector<Input>& data,bool spikes=false,Us draw=500,unsigned hz=144){
    auto a2=replay(data,false,spikes,draw,hz),a21=replay(data,true,spikes,draw,hz),a22=replay(data,false,spikes,draw,hz,true);
    a2.print(std::string("a2/")+name);a21.print(std::string("a21/")+name);a22.print(std::string("a22/")+name);
    const std::string workload=name;
    if(workload.find("uniform")!=std::string::npos||workload=="48_jitter"){
        CHECK(!a22.clamps&&!a22.balanced&&a22.real==a2.real&&a22.fg==a2.fg);
        CHECK(a22.gaps==a2.gaps&&a22.budget==a2.budget&&a22.late==a2.late);
    }else{
        CHECK(a22.real+2>=a21.real&&a22.fg+2>=a21.fg&&a22.replaced<=3);
        CHECK(a22.balanced>100&&a22.shortGaps()*5<a21.shortGaps());
        CHECK(a22.p95()<a21.p95());
    }
}
void stutterCompare(const char* name,const std::vector<Input>& data,int pattern,Us draw=500){
    auto old=replay(data,false,false,draw,144,true,false,pattern);
    auto patch=replay(data,false,false,draw,144,true,true,pattern);
    old.print(std::string("a22/")+name);patch.print(std::string("a23/")+name);
    CHECK(patch.real==old.real&&patch.replaced==old.replaced);
    const std::string workload=name;
    if(workload=="clean48"||workload=="slow_draw"||workload=="sustained"||workload=="mixed30"||workload=="large_spikes")
        CHECK(patch.fg==old.fg&&patch.gaps==old.gaps&&!patch.spikeProbes);
    else if(workload=="cluster13"||workload=="cluster17"||workload=="repeat_spikes")
        CHECK(patch.fg>old.fg&&patch.budget<old.budget&&patch.spikeProbes>0);
    else if(workload=="persistent_after_cheap")
        CHECK(patch.spikeProbes<=1&&patch.late<old.late+3);
    else CHECK(patch.fg>=old.fg);
}
int main(int argc,char** argv){
    // Local-only replay of normalized capture/admission records: no raw
    // user trace is shipped. A separate model of cost, not observed FPS.
    if(argc==2){
        std::ifstream in(argv[1]);std::vector<Input> data;Input f;
        std::string line;
        while(std::getline(in,line)){
            std::istringstream row(line);f={};
            if(row>>f.source>>f.arrival>>f.admit>>f.id){
                row>>f.service;data.push_back(f);
            }
        }
        CHECK(data.size()>10);
        pair("recorded-cadence",data);
        auto patch=replay(data,false,false,500,144,true);
        patch.print("a22/recorded-cadence");
        auto stutter=replay(data,false,false,500,144,true,true,0);
        stutter.print("a23/recorded-cadence"); replay(data,false,false,500,144,true,true,0,true).print("a24/recorded-cadence");replay(data,false,false,500,144,true,true,0,true,true).print("a25/recorded-cadence");return 0;
    }
    pair("144hz_30_quantized",inputs({41667,41667,20833,41667,20833}),true);
    pair("144hz_48_uniform",inputs({20833}));
    pair("144hz_30_uniform",inputs({33333}));
    pair("144hz_48_spikes",inputs({20833}),false,true);
    pair("144hz_30_quantized_spikes",inputs({41667,41667,20833,41667,20833}),false,true);
    pair("120hz_30_uniform",inputs({33333}),false,false,500,120);
    pair("60hz_30_uniform",inputs({33333}),false,false,500,60);
    pair("165hz_55_uniform",inputs({18182}),false,false,500,165);
    auto transition=inputs({20833});
    Us delta=0;
    for(unsigned i=1;i<transition.size();++i){
        if(i>=200&&i<400)delta+=(i%2?41667:20833)-20833;
        transition[i].source+=delta;transition[i].arrival+=delta;transition[i].admit+=delta;
    }
    pair("48_to_irregular_to_48",transition);
    pair("irregular_with_slow_draw",inputs({41667,41667,20833,41667,20833}),false,false,4400);
    balancedCompare("mixed30",inputs({41667,41667,20833,41667,20833}));
    balancedCompare("mixed30_spikes",inputs({41667,41667,20833,41667,20833}),true);
    balancedCompare("mixed30_slow_draw",inputs({41667,41667,20833,41667,20833}),false,4400);
    balancedCompare("uniform48",inputs({20833}),true);
    balancedCompare("uniform30",inputs({33333}));
    balancedCompare("uniform30_60hz",inputs({33333}),false,500,60);
    balancedCompare("uniform30_120hz",inputs({33333}),false,500,120);
    balancedCompare("uniform55_165hz",inputs({18182}),false,500,165);
    balancedCompare("48_jitter",inputs({20833,20833,20833,13889,27778,20833,20833,20833,20833,20833,41667,20833,20833}),true);
    balancedCompare("transition",transition);
    stutterCompare("clean48",inputs({20833}),0);
    stutterCompare("cluster12",inputs({20833}),1);
    stutterCompare("sustained",inputs({20833}),2);
    stutterCompare("large_spikes",inputs({20833}),3);
    stutterCompare("tighter",inputs({41667,41667,20833,41667,20833}),4);
    stutterCompare("slow_draw",inputs({20833}),1,4400);
    stutterCompare("mixed30",inputs({41667,41667,20833,41667,20833}),1);
    stutterCompare("cluster13",inputs({20833}),5);
    stutterCompare("cluster17",inputs({20833}),6);
    stutterCompare("repeat_spikes",inputs({20833}),7);
    stutterCompare("persistent_after_cheap",inputs({20833}),8);
    unsigned scenario=0;
    for(auto spans : {std::vector<Us>{20833}, {41667,41667,20833,41667,20833}, {20833,20833,20833,13889,27778,20833,20833,20833,20833,20833,41667,20833,20833}, {13889,13889,27778,13889,13889,27778}}){
        auto data=inputs(spans);
        auto old=replay(data,false,false,500,144,true,true,0,false);
        auto patch=replay(data,false,false,500,144,true,true,0,true);
        old.print("a23/new"); patch.print("a24/new");
        if(scenario<2)CHECK(old.real==patch.real&&old.fg==patch.fg&&old.gaps==patch.gaps);
        else CHECK(patch.real>old.real&&patch.fg>old.fg&&patch.replaced<old.replaced&&patch.p95()<old.p95());
        ++scenario;
    }
    // Coherent slightly early WGC frames are real-only, never rewritten.
    // Cold, out-of-bound, backwards and discontinuous stamps stay rejected.
    Source oldClock(72,true),newClock(72,true,true);
    Plan safePlan(72,144,true,true,false,true,false,true,true,true,true);
    unsigned oldAccepted=0,newAccepted=0,newReal=0,extraReal=0;
    for(unsigned i=0;i<120;++i){
        Us raw=1000000+i*33333;
        Us lead=i>=10&&i%12>=5&&i%12<=8?8500:4500;
        Us now=raw-lead;
        oldAccepted+=oldClock.accept(raw,now)==Source::Take::frame;
        auto take=newClock.accept(raw,now);
        CHECK(take==Source::Take::frame);
        ++newAccepted;
        if(newClock.earlyClock){
            ++extraReal;CHECK(!newClock.trusted);
            Frame f{newClock.serial,raw,now,newClock.trusted,{},true};
            auto a=safePlan.take(f,now,true);
            CHECK(a!=Admission::generate&&a!=Admission::stale);
            CHECK(safePlan.action(raw-1,0)==Kind::wait);
            CHECK(safePlan.action(raw,0)==Kind::real);
            safePlan.result(Kind::real,Draw::ok,raw);
            ++newReal;
        }else{
            // Exercise the real-only clock transition independently of worker service.
            Frame f{newClock.serial,raw,now,false};
            CHECK(safePlan.take(f,now,true)!=Admission::stale);
            CHECK(safePlan.action(raw,0)==Kind::real);
            safePlan.result(Kind::real,Draw::ok,raw);++newReal;
        }
    }
    CHECK(oldAccepted<newAccepted&&newAccepted==120&&newReal==120&&extraReal==newAccepted-oldAccepted);
    std::cout<<"clock_replay a24_accepted="<<oldAccepted<<" a25_accepted="<<newAccepted<<" extra_real_only="<<extraReal<<'\n';
    const Us stamp=1000000+120*33333;
    CHECK(newClock.accept(stamp,stamp-12000)==Source::Take::invalid);
    CHECK(newClock.reason==Source::Reject::future);
    CHECK(newClock.accept(stamp,stamp-8500)==Source::Take::invalid);
    CHECK(newClock.accept(stamp,stamp-4500)==Source::Take::frame);
    newClock.gap();
    CHECK(newClock.accept(stamp+33333,stamp+33333-8500)==Source::Take::invalid);
    Source cold(72,true,true);
    CHECK(cold.accept(stamp,stamp-8500)==Source::Take::invalid);
    Plan noRecovery(72,144,true,true,false,true,false,true,true,true);
    CHECK(noRecovery.take({1,stamp,stamp-8500,false,{},true},stamp-8500,true)==Admission::stale);
    Plan flagCheck(72,144,true,true,false,true,false,true,true,true,true);
    CHECK(flagCheck.take({1,stamp,stamp-8500,true,{},true},stamp-8500,true)==Admission::stale);
    CHECK(flagCheck.take({1,stamp,stamp-12000,false,{},true},stamp-12000,true)==Admission::stale);
    MildRecovery mild;
    for(Us t=100000;t<=140000;t+=20000)mild.observe(4000,9000,t,true);
    mild.observe(9600,9000,160000,false);
    CHECK(mild.peak==4000);
    for(int i=0;i<3;++i)mild.real(true);
    CHECK(!mild.qualifies(230000,9000,800,20833,20833));
    CHECK(mild.qualifies(240000,9000,800,20833,20833));
    CHECK(!mild.qualifies(240000,5000,800,20833,20833));
    CHECK(!mild.qualifies(240000,9000,3500,20833,20833));
    CHECK(!mild.qualifies(240000,9000,800,20833,30000));
    mild.consume(240000);mild.observe(9600,9000,250000,false);
    CHECK(!mild.peak&&!mild.qualifies(400000,9000,800,20833,20833));
    auto moderate=inputs({20833});
    for(auto& f:moderate) f.service=f.id%17==7?9700:5800;
    auto b24=replay(moderate,false,false,500,144,true,true,0,true);
    auto b25=replay(moderate,false,false,500,144,true,true,0,true,true);
    b24.print("a24/mild_misses");b25.print("a25/mild_misses");
    CHECK(b25.real==b24.real&&b25.fg>b24.fg&&b25.budget<b24.budget);
    for(auto& f:moderate) f.service=f.id>10?10500:4000;
    b24=replay(moderate,false,false,500,144,true,true,0,true);
    b25=replay(moderate,false,false,500,144,true,true,0,true,true);
    b24.print("a24/sustained_misses");b25.print("a25/sustained_misses");
    CHECK(b25.real==b24.real&&b25.fg==b24.fg&&b25.late<=b24.late+1);
    SpikeRecovery spike;
    for(Us t=100000;t<=160000;t+=20000)spike.observe(2000,9000,t,true);
    spike.observe(12000,9000,180000,false);
    CHECK(spike.peak==2000&&!spike.fitOutlier);
    spike.real(true);
    CHECK(!spike.qualifies(220000,9000,500,20833,20833));
    spike.real(true);
    CHECK(spike.qualifies(220000,9000,500,20833,20833));
    CHECK(!spike.qualifies(220000,3000,500,20833,20833));
    CHECK(!spike.qualifies(220000,9000,4400,20833,20833));
    CHECK(!spike.qualifies(220000,9000,500,20833,16500));
    CHECK(!spike.qualifies(360000,9000,500,20833,20833));
    spike.consume(220000);
    CHECK(!spike.peak&&spike.probeAt==220000);
    for(Us t=400000;t<=460000;t+=20000)spike.observe(2000,9000,t,true);
    spike.observe(8000,14000,480000,true);
    CHECK(spike.fitOutlier);
    spike.real(true);
    CHECK(!spike.qualifies(494999,9000,500,20833,20833));
    CHECK(spike.qualifies(495000,9000,500,20833,20833));
    spike.real(false);
    CHECK(!spike.peak);
    for(Us t=600000;t<=660000;t+=20000)spike.observe(2000,9000,t,true);
    spike.observe(80000,9000,680000,false);
    CHECK(!spike.peak);
    Plan stutter(72,144,true,true,false,false,false,false,true);
    CHECK(stutter.a23&&stutter.a22&&!stutter.a21);
    stutter.spikeRecovery=spike;stutter.reset();
    CHECK(!stutter.spikeRecovery.probeAt&&!stutter.spikeRecovery.count);
    Frame annotated{1,1000000,996000,true,{62500,63200,61000,250,500,50,1,true,false}};
    CHECK(stutter.take(annotated,996300,true)==Admission::seed);
    PhaseTrace trace;trace.begin(stutter,996300,Admission::seed);
    std::ostringstream csv;trace.csv(csv,1);
    std::istringstream lines(csv.str());std::string hdr,data;
    std::getline(lines,hdr);std::getline(lines,data);
    CHECK(std::count(hdr.begin(),hdr.end(),',')==std::count(data.begin(),data.end(),','));
    CHECK(data.ends_with(",62500,63200,61000,250,500,50,1,1,0"));
    CHECK(stutter.action(1000000,0)==Kind::real);
    stutter.result(Kind::real,Draw::ok,1000500);
    stutter.spikeRecovery.peak=2000;
    CHECK(stutter.take({3,1020833,1016833,true},1017133,true)==Admission::cadence);
    CHECK(stutter.skip==Skip::sequence&&!stutter.mid&&!stutter.spikeRecovery.peak);
    stutter.result(Kind::real,Draw::ok,1021333);
    stutter.spikeRecovery.peak=2000;stutter.creditMissing=true;
    CHECK(stutter.take({4,1041666,1037666,true},1037966,true)==Admission::pressure);
    CHECK(stutter.skip==Skip::credit&&!stutter.mid&&!stutter.spikeRecovery.peak);
    stutter.grant();
    stutter.result(Kind::real,Draw::ok,1042166);
    stutter.spikeRecovery.peak=2000;
    CHECK(stutter.take({5,1062499,1058499,false},1058799,true)==Admission::cadence);
    CHECK(stutter.skip==Skip::clock&&!stutter.mid&&!stutter.spikeRecovery.peak);
    // Guard state is bounded and reset on a sequence hole, untrusted clock,
    // focus reset or an interval beyond the interpolation policy.
    CadenceGuard g;
    CHECK(!g.observe({1,1000000,996000},12500,6944));
    CHECK(g.observe({2,1020833,1016833},12500,6944)==20833);
    CHECK(g.observe({3,1062500,1058500},12500,6944)==20833);
    CHECK(!g.observe({5,1104167,1100167},12500,6944));
    CHECK(!g.observe({6,1125000,1121000,false},12500,6944));
    Plan p(72,144,true,true,false,true,true);
    p.cadenceGuard=g;p.guardFloor=123;p.reset();
    CHECK(!p.guardFloor&&!p.cadenceGuard.count&&!p.cadenceGuard.previous.id);
    MixedCadence mixed;
    auto seq=inputs({41667,41667,20833,41667,20833},12);
    Us bound=0;
    for(auto f:seq)bound=mixed.observe({f.id,f.source,f.arrival,true},12500,6944,13888);
    CHECK(bound>0&&mixed.count==8);
    auto end=seq.back();
    CHECK(!mixed.observe({end.id+1,end.source+250000,end.arrival+250000,true},12500,6944,13888));
    CHECK(!mixed.count&&!mixed.lastValid);
    Plan balanced(72,144,true,true,false,true,false,true);
    balanced.mixedCadence=mixed;balanced.guardFloor=123;balanced.balancedShift=500;balanced.reset();
    CHECK(!balanced.guardFloor&&!balanced.balancedShift&&!balanced.mixedCadence.previous.id);

}
