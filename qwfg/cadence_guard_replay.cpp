// SPDX-License-Identifier: MIT
#include "pacing.h"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <fstream>
using namespace qw;
#define CHECK(x) do { if(!(x)) throw std::runtime_error(std::to_string(__LINE__)+" " #x); } while(0)
struct Input { Us source,arrival,admit; Id id; };
struct Stats {
    unsigned accepted=0,real=0,fg=0,replaced=0,clamps=0,budget=0,late=0,balanced=0;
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
            <<" late="<<late<<" balanced="<<balanced<<" short_gaps="<<shortGaps()<<" age_mean_us="<<age/std::max(1u,real)
            <<" gap95_us="<<(gaps.empty()?0:gaps[(gaps.size()*95+99)/100-1])<<'\n';
    }
};
// Events, not a sequential simulation that implicitly finishes the real
// before admitting the next source. Model independent worker completion,
// deadline/arrival race and finite host drawing; no physical scanout claims.
Stats replay(const std::vector<Input>& inputs,bool guarded,bool spikes=false,
             Us draw=500,unsigned hz=144,bool balanced=false){
    Plan p(autoCap(hz),hz,true,true,false,true,guarded,balanced);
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
            workerId=f.id;
            workerCost=spikes&&f.id%50==20?12500:1500+(f.id*71)%600;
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
int main(int argc,char** argv){
    // Local-only replay of normalized capture/admission records: no raw
    // user trace is shipped. A separate model of cost, not observed FPS.
    if(argc==2){
        std::ifstream in(argv[1]);std::vector<Input> data;Input f;
        while(in>>f.source>>f.arrival>>f.admit>>f.id)data.push_back(f);
        CHECK(data.size()>10);
        pair("recorded-cadence",data);
        auto patch=replay(data,false,false,500,144,true);
        patch.print("a22/recorded-cadence");return 0;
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
