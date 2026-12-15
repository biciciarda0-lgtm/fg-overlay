// SPDX-License-Identifier: MIT
// Portable deterministic scheduler tests; no claims about game throughput.
#include "pacing.h"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)
struct Input { Us source,arrival,admit; Id id; Us service=0; };
struct Stats {
    unsigned accepted=0,real=0,fg=0,replaced=0,clamps=0,budget=0,late=0,balanced=0,spikeProbes=0,loadProbes=0;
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
            <<" late="<<late<<" load_probes="<<loadProbes<<" spike_probes="<<spikeProbes<<" balanced="<<balanced<<" short_gaps="<<shortGaps()<<" age_mean_us="<<age/std::max(1u,real)
            <<" gap95_us="<<(gaps.empty()?0:gaps[(gaps.size()*95+99)/100-1])<<'\n';
    }
};
// Events, not a sequential simulation that implicitly finishes the real
// before admitting the next source. Model independent worker completion,
// deadline/arrival race and finite host drawing; no physical scanout claims.
Stats replay(const std::vector<Input>& inputs,bool guarded,
             Us draw=500,unsigned hz=144,bool balanced=false,bool stutter=false,int pattern=0,bool load=false){
    Plan p(autoCap(hz),hz,true,true,false,true,guarded,balanced,stutter,load);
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
                if(mid)CHECK(now<p.cutoff&&ready==f.id);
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
            s.loadProbes+=std::string(p.decision.reason)=="load_probe";
            workerId=f.id;
            workerCost=1500+(f.id*71)%600;
            if(pattern==1&&f.id%37==19)workerCost=53000;
            if(pattern==2&&f.id>=20&&f.id<320)workerCost=35000;
            if(pattern==3&&f.id%12==6)workerCost=12000;
            if(pattern==4&&f.id%18==6)workerCost=90000;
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

void helperGuards(){
    LoadRecovery h;
    for(Us t=100000;t<=180000;t+=20000)h.observe(2000,9000,t,true);
    h.observe(80000,9000,260000,false);
    const Us eligible=335000;
    auto candidate=[&](Us t=335000,Us window=9000,Us present=500,Us span=20833,Us host=20833){
        return h.candidate(t,window,present,span,host);
    };
    CHECK(!candidate());
    for(int n=0;n<3;++n)h.real(true);
    CHECK(!candidate(eligible-1));
    CHECK(candidate()==2650);
    CHECK(!candidate(eligible,4000));
    CHECK(!candidate(eligible,9000,4000));
    CHECK(!candidate(eligible,9000,0));
    CHECK(!candidate(eligible,9000,500,20833,13000));
    CHECK(!candidate(1500000));
    h.consume(eligible);
    for(int n=0;n<3;++n)h.real(true);
    CHECK(!candidate(eligible+LoadRecovery::minProbeGap-1));
    h.observe(17000,9000,eligible+10000,false); // failed probe
    for(int n=0;n<3;++n)h.real(true);
    CHECK(h.consecutiveBad==2&&!candidate(eligible+300000));
    h.clear();
    CHECK(h.count==0&&h.probeAt==eligible&&!candidate(eligible+400000));
    // A successful recovery can establish new evidence, but a slow real
    // or missing credit means the next special attempt needs fresh reals.
    for(Us t=800000;t<=880000;t+=20000)h.observe(2200,9000,t,true);
    h.observe(45000,9000,900000,false);
    for(int n=0;n<3;++n)h.real(true);
    CHECK(candidate(975000)==2850);
    h.disrupt();CHECK(!candidate(975000));
    h.real(true);h.real(true);CHECK(!candidate(975000));
    h.real(true);CHECK(candidate(975000)==2850);
    // Clock/sequence holes discard the underlying cost history.
    h.clear();CHECK(!candidate(975000));h.observe(9000,9000,1000000,false);
    for(int n=0;n<3;++n)h.real(true);
    CHECK(!candidate(1075000));
    // No cheap evidence from canceled results, regardless of duration.
    for(Us t=1100000;t<=1180000;t+=20000)h.observe(1800,9000,t,false);
    CHECK(!h.candidate(1300000,9000,500,20833,20833));
}

void compare(const char* label,int pattern,Us draw=500){
    auto frames=inputs({20833});
    auto old=replay(frames,false,draw,144,true,true,pattern,false);
    auto next=replay(frames,false,draw,144,true,false,pattern,true);
    old.print(std::string("a23/")+label);next.print(std::string("a31/")+label);
    CHECK(old.real==next.real&&old.replaced==next.replaced);
    CHECK(next.fg<=next.accepted&&next.real<=next.accepted);
    if(pattern==0||pattern==3||draw>=4000){
        CHECK(next.fg==old.fg&&next.budget==old.budget&&next.loadProbes==0);
    }else if(pattern==2){
        // Continuous overload must not become a tight retry loop.
        CHECK(next.loadProbes<=1&&next.late<=old.late+2);
    }else if(pattern==1||pattern==4){
        CHECK(next.loadProbes>0&&next.fg>old.fg&&next.budget<old.budget);
    }
}

void planGuards(){
    Plan p(72,144,true,true,false,false,false,false,false,true);
    CHECK(p.a31&&p.a23&&p.a22&&!p.a21);
    Plan noRefresh(72,60,true,true,false,false,false,false,false,true);
    CHECK(!noRefresh.a31&&!noRefresh.enabled);
    Us t=2000000;
    p.last={10,t-20833,t-20833,true};
    for(Us u=t-200000;u<=t-120000;u+=20000)p.sample(2000,u,9000,true,u);
    p.sample(60000,t-100000,9000,false,t-100000);
    for(int n=0;n<3;++n)p.loadRecovery.real(true);
    p.samplePresent(500,t-1000);
    auto q=p; // valid scenario duplicated into isolated guards
    CHECK(p.take({11,t,t,true},t,true)==Admission::generate);
    CHECK(std::string(p.decision.reason)=="load_probe"&&p.recoveryProbe);
    CHECK(p.cost==60000&&p.overBudget); // never erase the observed spike
    CHECK(p.mid&&p.cutoff>=t+5000);
    // No worker, no outstanding credit, non-adjacent source and stale input.
    auto r=q;
    CHECK(r.take({11,t,t,true},t,false)==Admission::pressure&&r.skip==Skip::worker&&!r.mid);
    r=q;r.creditMissing=true;
    CHECK(r.take({11,t,t,true},t,true)==Admission::pressure&&r.skip==Skip::credit&&!r.mid);
    r=q;CHECK(r.take({12,t,t,true},t,true)==Admission::cadence&&r.skip==Skip::sequence&&!r.mid);
    r=q;CHECK(r.take({11,t-60000,t-60000,true},t,true)==Admission::stale&&!r.mid);
    r=q;r.samplePresent(6000,t-1);
    CHECK(r.take({11,t,t,true},t,true)!=Admission::generate&&!r.mid);
    r=q;r.reset();CHECK(!r.loadRecovery.count&&!r.loadRecovery.probeAt&&!r.cost);
}
int main(){
    helperGuards();planGuards();
    compare("clean",0);compare("isolated_53ms",1);compare("continuous_overload",2);
    compare("mixed_spikes",3);compare("isolated_90ms",4);
    compare("slow_present",1,6000);
}
