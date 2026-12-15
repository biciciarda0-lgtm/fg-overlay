// SPDX-License-Identifier: MIT
// Virtual host intervals only. No D3D, Vulkan, sleep or private trace input.
#include "phase_trace.h"
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)

Plan alpha23(){return Plan(autoCap(144),144,true,true,false,false,false,false,true);}

// Compare every original phase column, including deadlines, outcomes,
// request costs and waits, under the same dispatch and presenter events.
std::string replay(unsigned fps,bool stalls,bool detail){
    auto p=alpha23();
    Source source(autoCap(144),true);
    PhaseTrace trace(detail);
    Publication pub;
    WorkerSample draining;
    Us now=0,stamp=1000000;
    unsigned reals=0,mids=0,late=0;
    for(unsigned i=0;i<96;++i){
        stamp+=period(fps);
        if(stalls&&i==65)stamp+=300000;
        const Us arrival=stamp-4000;
        CHECK(source.accept(stamp,arrival)==Source::Take::frame);
        const auto id=source.serial;
        now=std::max(now,arrival+300);
        if(draining.id){
            // The real has already submitted. The late worker finishes
            // before this next admission, and still charges its full cost.
            const auto& w=draining;
            CHECK(w.finished>=now-period(fps)&&w.finished+20<=now);
            CHECK(!pub.finish(w.id,false)&&!pub.ready&&!pub.rejected);
            trace.completed(w,w.finished+20);
            p.sample(w.duration,w.finished+20,w.budget,false,w.finished);
            CHECK(p.cost==w.duration);
            draining={};
        }
        auto decision=p.take({id,stamp,arrival},now,true);
        CHECK(decision!=Admission::stale);
        if(stalls&&i==65)CHECK(source.jumped&&p.skip==Skip::sequence);
        if(stalls&&i==80){
            CHECK(decision==Admission::generate);
            p.deferForCredit(now);
            decision=Admission::pressure;
        }
        auto* d=trace.begin(p,now,decision);
        CHECK(bool(d)==(detail&&decision==Admission::generate));
        if(p.creditMissing){
            CHECK(p.action(now,0)==Kind::wait);
            trace.waited(p,now,now+600,true);
            now+=600;p.grant();
        }
        if(decision==Admission::generate){
            pub.arm(id);
            const Us cost=stalls&&i==10?16000:2950;
            const Us end=now+cost,budget=p.cutoff-now;
            const bool timely=end<p.cutoff;
            if(!timely){
                CHECK(p.action(p.cutoff,0)==Kind::real);
                trace.drop("cutoff");pub.cancel();++late;
            }
            if(d){
                d->dispatch=100;d->inputKey=25;d->inputContext=1;d->inputCopies=1;
                d->inputCopy=10;d->inputFlush=45;d->inputRelease=21;
                d->vulkan(cost-500,0.065,(cost-700)/1000.,0.92);
                d->outputKey=17;d->resultHost=timely?90:20;
                if(timely){d->outputCopy=12;d->outputFlush=34;}
                d->outputRelease=6;d->finishLag=7;
            }
            if(timely){
                CHECK(pub.finish(id,true));
                trace.completed({id,cost,budget,end,true,true},end+20);
                p.sample(cost,end+20,budget,true,end);
                now=std::max(p.midDue,end+20);
                CHECK(p.action(now,pub.ready)==Kind::mid&&now<p.cutoff);
                trace.draw(true,Draw::ok,now,now+500,false);
                now+=500;p.result(Kind::mid,Draw::ok,now);p.samplePresent(500,now);++mids;
            }else draining={id,cost,budget,end,true,false};
        }
        now=std::max(now,p.realDue);
        CHECK(now>=stamp&&p.action(now,pub.ready)==Kind::real);
        const Us draw=stalls&&i==40?8000:500;
        trace.draw(false,Draw::ok,now,now+draw,p.afterMid);
        now+=draw;p.result(Kind::real,Draw::ok,now);p.samplePresent(draw,now);++reals;
        if(draining.id)CHECK(now<draining.finished);
    }
    CHECK(!draining.id&&reals==96&&late==unsigned(stalls)&&(stalls?mids<95:mids==95));
    std::ostringstream output;trace.csv(output,99);
    std::istringstream data(output.str());
    std::string line,original;
    size_t n=0;
    while(std::getline(data,line)){
        if(detail){
            CHECK(std::count(line.begin(),line.end(),',')==70);
            auto cut=line.size();
            for(int j=0;j<18;++j)cut=line.rfind(',',cut-1);
            auto suffix=line.substr(cut);
            if(!n)CHECK(suffix.starts_with(",dispatch_us,input_key_us,"));
            if(n==2)CHECK(suffix==",100,25,1,1,10,45,21,2450,65,2250,920,17,90,12,34,6,7,13");
            if(stalls&&n==11)CHECK(suffix.ends_with(",15500,65,15300,920,17,20,-1,-1,6,7,13"));
            if(n==1||(stalls&&n==81))CHECK(suffix==",-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1");
            line.resize(cut);
        }
        original+=line+'\n';++n;
    }
    CHECK(n==97);
    return original;
}

void lateCompletion(){
    auto p=alpha23();
    Publication pub;
    PhaseTrace trace(true);
    constexpr Us t=1000000;
    CHECK(p.take({1,t,t},t,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,t+500);
    auto begin=[&](Id id,Us at){
        auto a=p.take({id,at,at},at,true);
        CHECK(a!=Admission::stale);
        return trace.begin(p,at,a);
    };
    auto* old=begin(2,t+20000);
    CHECK(old);pub.arm(2);
    const Us budget=p.cutoff-t-20000;
    CHECK(p.take({2,t+20000,t+20000},t+20001,false)==Admission::stale);
    CHECK(!begin(3,t+40000)&&p.skip==Skip::replace);
    pub.cancel();trace.focus();p.reset();
    CHECK(!begin(4,t+60000));
    CHECK(!pub.finish(2,true)&&!pub.ready);
    old->vulkan(48000,0.1,47.8,0); // missing query, completed fence
    old->finishLag=30;
    trace.completed({2,48400,budget,t+68400,true,false},t+69000);
    p.sample(48400,t+69000,budget,false,t+68400);
    CHECK(old->collectLag==570&&old->gpu==-1&&old->fenceWait==47800);
    CHECK(trace.rows[0].job.id==2&&!trace.rows[1].job.id&&!trace.rows[2].job.id);
    CHECK(p.action(t+69000,2)==Kind::real);
    p.result(Kind::real,Draw::ok,t+69500);
    CHECK(!begin(5,t+80000)&&p.skip==Skip::budget);
    trace.focus();p.reset();
    CHECK(!begin(6,t+100000));
    p.result(Kind::real,Draw::ok,t+100500);
    auto* aborted=begin(7,t+120000);
    CHECK(aborted&&aborted!=old);
    pub.arm(7);pub.cancel();p.stop();trace.finish("stop");
    CHECK(!pub.finish(7,false)&&p.action(t+131000,7)==Kind::wait);
    aborted->inputKey=10000;aborted->inputCopies=0;aborted->finishLag=12;
    trace.completed({7,10100,9000,t+130100,false,false}); // collected after join
    CHECK(aborted->collectLag==-1&&aborted->vkHost==-1&&aborted->outputFlush==-1);
    std::ostringstream out;trace.csv(out,1);
    CHECK(out.str().find("drained,48400,")!=std::string::npos);
    CHECK(out.str().find("censored,10100,9000,-1100")!=std::string::npos);
}

void delayedPickup(){
    auto p=alpha23();
    PhaseTrace trace(true);
    Publication pub;
    constexpr Us t=1000000;
    CHECK(p.take({1,t,t},t,true)==Admission::seed);
    p.result(Kind::real,Draw::ok,t+500);
    const Us start=t+20000;
    auto a=p.take({2,start,start},start,true);
    auto* d=trace.begin(p,start,a);
    CHECK(d);pub.arm(2);
    // A ready ID collected exactly at cutoff must still lose to the real.
    CHECK(pub.finish(2,true));
    d->finishLag=1500;
    d->vulkan(1800,0.05,1.6,9000);
    trace.completed({2,3000,p.cutoff-start,start+3000,true,true},p.cutoff);
    CHECK(d->gpu==-1&&d->collectLag==4500);
    CHECK(p.action(p.cutoff,pub.ready)==Kind::real&&!p.mid);
}

void bounded(){
    auto p=alpha23();
    PhaseTrace trace(true);
    WorkerPhases* first=nullptr;
    for(Id id=1;id<=PhaseTrace::limit+2;++id){
        p.pending.id=id;
        auto* d=trace.begin(p,0,Admission::generate);
        CHECK(bool(d)==(id<=PhaseTrace::limit));
        if(id==1)first=d;
    }
    CHECK(trace.omitted==2&&trace.tracks(1)&&!trace.tracks(PhaseTrace::limit+1));
    first->inputFlush=123;
    trace.completed({PhaseTrace::limit+1,1,2,3,true,false});
    CHECK(first->inputFlush==123&&!trace.rows.back().job.id);
}
int main(){
    for(unsigned fps:{30u,48u,60u})for(bool stalls:{false,true})
        CHECK(replay(fps,stalls,false)==replay(fps,stalls,true));
    lateCompletion();delayedPickup();bounded();
    std::cout<<"144 Hz, 30/48/60 FPS, phase parity, stalls, replacement, reset, stop and bounds passed\n";
}
