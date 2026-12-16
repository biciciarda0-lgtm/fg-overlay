// SPDX-License-Identifier: MIT
// Deterministic policy and handoff tests. No game, display or GPU required.
#include "capture29.h"
#include "completion_slot.h"
#include "diagnostics.h"
#include <latch>
#include <stdexcept>
#include <string>
#include <thread>
using namespace qw;
#define CHECK(x) do{if(!(x))throw std::runtime_error(std::to_string(__LINE__)+" " #x);}while(0)

namespace {
constexpr Us start=1000000,step=period(72);
Plan pipeline(){
    return Plan(72,144,true,true,false,false,false,false,true,true,true,true);
}
Frame frame(Id id){
    const Us t=start+Us(id-1)*step;
    return {id,t,t};
}
void capture(){
    CaptureInterval c;
    CHECK(!c.observe(start,start)); // unsupported and System WGC
    const auto ceiling=c.start(72,144,0);
    CHECK(ceiling<=period(144)*10&&ceiling>=10000);
    Us t=start;
    CHECK(!c.observe(t,t));
    for(unsigned i=1;i<16;++i){
        t+=7000;
        CHECK(!c.observe(t,t));
    }
    t+=7000;
    CHECK(c.observe(t,t)==35000);
    for(unsigned i=0;i<24;++i){
        t+=14000;
        CHECK(!c.observe(t,t)); // dwell
    }
    t+=200000;
    CHECK(!c.observe(t,t)); // gap invalidates the run
    for(unsigned i=1;i<16;++i){
        t+=14000;CHECK(!c.observe(t,t));
    }
    t+=14000;
    CHECK(c.observe(t,t)==ceiling);
    c.gap();
    CHECK(!c.observe(t,t));
    CHECK(c.start(60,0,25000)==25000);
    CHECK(c.start(60,144,5000)==5000&&!c.enabled);
    CHECK(c.start(60,144,-1)==-1&&!c.enabled);
    CHECK(!changeInterval(false,200000,ceiling));
    Source src(72,true);
    CHECK(src.accept(start,start)==Source::Take::frame);
    CHECK(src.accept(start,start+1)==Source::Take::invalid);
    CHECK(!preferCapture(src,start+step,start+step*4,start+step));
    CHECK(src.last==start&&src.serial==1);
}

void buffering(){
    CaptureBuffer<Frame> fifo(true),legacy(false);
    auto offer=[](auto& queue,Id id){
        return queue.push(std::make_shared<Frame>(frame(id)),frame(id).arrival);
    };
    offer(legacy,1);
    CHECK(offer(legacy,2).lease->id==1&&legacy.count==1);
    offer(fifo,1);
    auto active=fifo.pop();
    std::weak_ptr<Frame> first=active.lease;
    offer(fifo,2);offer(fifo,3);
    CHECK(fifo.count==2&&fifo.behind(frame(3).arrival,step));
    auto displaced=offer(fifo,4);
    CHECK(displaced.lease->id==2&&fifo.count==2);
    CHECK(fifo.pop().lease->id==3&&fifo.pop().lease->id==4);
    CHECK(!fifo.pop().lease&&active.lease->id==1);
    offer(fifo,5);fifo.clear();
    CHECK(!fifo.count&&!first.expired());
    active.lease.reset();
    CHECK(first.expired());
}

Plan seeded(){
    Plan p=pipeline();
    CHECK(p.take(frame(1),start,true)==Admission::seed);
    CHECK(p.action(start,0)==Kind::real);
    p.result(Kind::real,Draw::ok,start+400);
    p.samplePresent(400,start+400);
    return p;
}
void orderedTickets(){
    auto p=seeded();
    const Us now=start+step;
    CHECK(p.take(frame(2),now,true)==Admission::generate);
    const auto cutoff=p.cutoff,due=p.realDue;
    CHECK(p.midDue<cutoff&&cutoff+p.minMidGap+400<=due);
    CHECK(p.pairMatches(1,2)&&!p.pairMatches(2,3));
    // A compressed callback arrives before completion. Even an attempted
    // direct admission must leave the entire current ticket unchanged.
    Frame next{3,now+4000,now+4000};
    CHECK(!p.acceptsCapture()&&p.take(next,next.arrival,true)==Admission::stale);
    CHECK(p.pending.id==2&&p.realDue==due&&p.cutoff==cutoff);
    CHECK(p.action(p.midDue,3)==Kind::wait);
    CHECK(p.action(p.midDue,2)==Kind::mid);
    p.result(Kind::mid,Draw::ok,p.midDue+300);
    CHECK(!p.pairMatches(1,2)&&!p.acceptsCapture());
    CHECK(p.action(due-1,2)==Kind::wait&&p.action(due,2)==Kind::real);
    p.result(Kind::real,Draw::drawing,due);
    CHECK(!p.acceptsCapture()&&p.action(p.retry-1,2)==Kind::wait);
    CHECK(p.action(p.retry,2)==Kind::real);
    p.result(Kind::real,Draw::ok,p.retry);
    CHECK(p.action(p.expiry,2)==Kind::wait&&p.acceptsCapture());
    CHECK(p.take(frame(2),p.lastRealPresent,true)==Admission::stale);
    CHECK(p.take(frame(4),frame(4).arrival,true)==Admission::cadence);
    CHECK(p.skip==Skip::sequence&&p.action(frame(4).arrival,2)==Kind::real);
    p.reset();
    CHECK(!p.pending.id&&!p.last.id&&p.action(now,2)==Kind::wait);
    CHECK(!inFocusEpoch(frame(2),now+1));
    CHECK(p.take(frame(3),frame(3).arrival,true)==Admission::seed);
    CHECK(p.action(p.expiry,2)==Kind::expired&&p.acceptsCapture());
    CHECK(p.take(frame(4),frame(4).source+p.lifetime(),true)==Admission::stale);
}
void presentation(){
    const Us now=start+step;
    auto p=seeded();
    p.creditMissing=true;
    CHECK(!p.needsLaunchCredit()&&p.take(frame(2),now,true)==Admission::generate);
    CHECK(p.action(p.midDue,2)==Kind::wait);
    p.grant();
    CHECK(p.action(p.midDue,2)==Kind::mid);
    p.result(Kind::mid,Draw::credit,p.midDue);
    CHECK(p.action(p.cutoff,2)==Kind::wait&&!p.mid);
    p.grant();
    CHECK(p.action(p.cutoff,2)==Kind::real);
    p.result(Kind::real,Draw::ok,p.cutoff);
    CHECK(p.action(p.cutoff+100,2)==Kind::wait);
    p=seeded();
    CHECK(p.take(frame(2),now,true)==Admission::generate);
    Us attempt=p.midDue;
    for(int i=0;i<2&&p.mid;++i){
        CHECK(p.action(attempt,2)==Kind::mid);
        p.result(Kind::mid,Draw::drawing,attempt);
        if(p.mid)attempt=p.retry;
    }
    CHECK(!p.mid&&!p.retry&&p.action(attempt,2)==Kind::real);
    p=seeded();
    p.samplePresent(9000,now-1);
    CHECK(p.take(frame(2),now,true)==Admission::pressure&&p.skip==Skip::presentPressure);
    CHECK(p.action(now,0)==Kind::real);
    p=seeded();
    CHECK(p.take(frame(2),now,true)==Admission::generate);
    CHECK(p.action(now+200,0,2)==Kind::real&&!p.mid);
    p.stop();CHECK(p.action(now+500,2)==Kind::wait);
}
void budgets(){
    auto cost=RequestCost::split(3200,200,2400,300);
    CHECK(cost.measured&&cost.residual==2100&&cost.host==600&&cost.total()==3200);
    auto unknown=RequestCost::split(3200,200,2400,-1);
    CHECK(!unknown.measured&&unknown.compute==0&&unknown.total()==3200);
    Budget29 b;
    Us now=start;
    for(unsigned i=0;i<6;++i){
        now+=step;b.observe(cost,6000,now,false);b.draw.add(500,now);
    }
    auto spike=RequestCost::split(14000,200,13000,400);
    now+=step;b.observe(spike,6000,now,false);b.draw.add(12000,now);
    CHECK(!b.until&&b.required(now)<6000&&b.present(now)==500);
    now+=step;b.observe(spike,6000,now,false);
    CHECK(!b.gpuOverload()&&b.until>now&&b.estimate(b.until)==0);
    Budget29 compute;
    auto heavy=RequestCost::split(8000,200,7000,6500);
    compute.observe(heavy,6000,now-step,false);
    CHECK(!compute.gpuOverload()&&!compute.until);
    compute.observe(heavy,6000,now,false);
    CHECK(compute.gpuOverload()&&compute.until==now+100000);
    now=b.until+step;b.observe(spike,6000,now,false);
    CHECK(b.until>=now+100000);
    now=b.until+step;b.observe(cost,6000,now,true);
    CHECK(!b.until&&!b.estimate(now));
    auto p=seeded();
    p.sample(12000,start+13000,6000,false);
    CHECK(p.take(frame(2),start+step,true)==Admission::budget);
    CHECK(p.action(start+step,0)==Kind::real);
    Plan old(72,144,true,true,false,false,false,false,true,true,true);
    CHECK(old.a28&&!old.a29&&old.needsLaunchCredit());
    CHECK(old.take(frame(1),start,true)==Admission::seed&&old.acceptsCapture());
}

void patchARecovery(){
    const auto slow=RequestCost::split(11000,200,10200,500);
    Budget29 b;
    Us t=start;
    b.observe(slow,7000,t,false);
    t+=step;b.observe(slow,7000,t,false);
    CHECK(b.until==t+50000);
    for(unsigned i=0;i<4;++i){
        t=b.until+11000;b.observe(slow,7000,t,false);
        CHECK(b.until==t+100000);
    }
    const auto hold=b.until;
    b.observe({},7000,t+1,false);
    b.observe(slow,0,t+2,false);
    CHECK(b.until==hold&&b.request.last==t);
    Budget29 isolated;
    isolated.observe(slow,7000,start,false);
    CHECK(isolated.estimate(start+49999)>0);
    CHECK(isolated.estimate(start+50000)==0);
}
void patchDRecovery(){
    auto p=seeded();
    const Us t=start+145000;
    p.cool=t+100000;
    Frame stalled{2,t,t};
    stalled.capture.interrupted=true;
    CHECK(p.take(stalled,t,true)==Admission::cadence);
    CHECK(!p.mid&&!p.cool&&p.action(t,0)==Kind::real);
    p.result(Kind::real,Draw::ok,t+400);
    CHECK(p.take({3,t+step,t+step},t+step,true)==Admission::generate);
    p=seeded();
    const Us now=start+step;
    CHECK(p.take(frame(2),now,true)==Admission::generate);
    const Us due=p.midDue;
    p.samplePresent(20000,due);
    CHECK(p.action(due,2)==Kind::real&&!p.mid);
}
void patchDFixedCapture(){
    for(unsigned hz:{60u,120u,144u,240u}){
        CaptureInterval c;
        const Us initial=c.start(autoCap(hz),hz,0,true);
        CHECK(initial<=period(hz)*10);
        Us t=start;
        for(Us dt:{Us(12500),Us(14700),Us(33333),Us(16667),Us(3500)}){
            for(unsigned i=0;i<100;++i){
                t+=dt;CHECK(!c.observe(t,t));CHECK(c.current==initial);
            }
            t+=145000;c.gap();CHECK(!c.observe(t,t));
        }
    }
    CaptureInterval fast;
    CHECK(fast.start(72,144,5000,true)==5000);
    CHECK(!fast.enabled);
}
void patchBSourceLimiter(){
    for(unsigned fps:{30u,60u,72u}){
        Source src(fps,true,true);
        const Us dt=period(fps);
        const Us jitter[]={0,-dt/7,dt/5,-dt/8,dt/6,0};
        for(unsigned i=0;i<fps*2;++i){
            const Us t=start+Us(i)*dt+jitter[i%6];
            CHECK(src.accept(t,t)==Source::Take::frame);
        }
    }
    Source old(72,true), modern(72,true,true);
    CHECK(old.accept(start,start)==Source::Take::frame);
    CHECK(modern.accept(start,start)==Source::Take::frame);
    CHECK(old.accept(start+period(72)-1500,start+period(72))==Source::Take::limited);
    CHECK(modern.accept(start+period(72)-1500,start+period(72))==Source::Take::frame);
    for(unsigned cap:{30u,60u,72u}){
        for(unsigned fps:{144u,240u,360u}){
            Source src(cap,true,true);
            unsigned n=0;
            Us prev=0;
            for(unsigned i=0;i<fps*2;++i){
                Us t=start+Us(i)*period(fps);
                if(src.accept(t,t)==Source::Take::frame){
                    if(prev)CHECK(t-prev>=period(cap)*2/3);
                    prev=t;++n;
                }
            }
            CHECK(n<=cap*2+1&&n>=cap*2-2);
        }
    }
}
void patchCTiming(){
    auto c=RequestCost::split(2860,200,2360,300);
    CHECK(c.measured&&c.dispatch==200&&c.compute==300&&c.residual==2060&&c.host==300&&c.total()==2860);
    c=RequestCost::split(1000,200,300,305);
    CHECK(c.measured&&c.compute==300&&c.residual==0&&c.total()==1000);
    for(Us gpu:{0,-1,600}){
        c=RequestCost::split(1000,200,300,gpu);
        CHECK(!c.measured&&!c.compute&&c.residual==300&&c.total()==1000);
    }
    c=RequestCost::split(1000,1000,300,5);
    CHECK(!c.measured&&!c.compute&&!c.residual&&c.total()==1000);
    c=RequestCost::split(1000,200,10,50);
    CHECK(!c.measured&&c.residual==10&&c.total()==1000);
    c=RequestCost::split(4000,200,3200,3000);
    CHECK(c.measured&&c.dispatch==200&&c.compute==3000&&c.residual==200&&c.host==600);
    // A successful remeasurement must never rewrite previous observations.
    Budget29 b;
    const auto healthy=RequestCost::split(2600,200,2100,300);
    const auto spike=RequestCost::split(11000,200,10200,300);
    Us t=start;
    for(unsigned i=0;i<4;++i){b.observe(healthy,7000,t,false);t+=step;}
    b.observe(spike,7000,t,false);t+=step;
    b.observe(spike,7000,t,false);
    CHECK(!b.gpuOverload()&&b.until==t+50000);
    const auto stored=b.request.values;
    t=b.until+2600;b.observe(healthy,7000,t,false);
    CHECK(!b.until&&b.request.values[4]==stored[4]&&b.request.values[5]==stored[5]);
    t+=50000;b.observe(healthy,7000,t,false);
    CHECK(b.request.values[4]==stored[4]&&b.request.values[5]==stored[5]);
    t+=step;b.observe(spike,7000,t,false);
    CHECK(b.until==t+100000);
    // finish(false) acknowledges a matching ticket but never publishes it.
    Publication pub;
    pub.arm(10);
    CHECK(pub.finish(10,false)&&pub.rejected==10&&!pub.ready);
    pub.cancel();
    CHECK(!pub.finish(10,true)&&!pub.ready);
}
void drainAndCancel(){
    using Lease=std::shared_ptr<Frame>;
    CompletionSlot<Lease> slot;
    Publication pub;
    pub.arm(2);
    Lease resource=std::make_shared<Frame>(frame(2));
    std::weak_ptr<Frame> witness=resource;
    CHECK(slot.post(std::move(resource)));
    CHECK(!slot.post(std::make_shared<Frame>(frame(3))));
    std::latch picked(1),fence(1);
    bool canceled=false,closed=false;
    std::thread consumer([&]{
        auto flight=slot.wait();
        picked.count_down();
        fence.wait();
        // The latches serialize cancel and finish, just like Worker::lock.
        canceled=flight&&!pub.finish((*flight)->id,true);
        slot.retired();
        flight.reset();
        closed=!slot.wait();
    });
    picked.wait();
    pub.cancel();
    const bool held=!witness.expired();
    const bool busy=!slot.post(std::make_shared<Frame>(frame(3)));
    slot.close();
    fence.count_down();
    consumer.join();
    CHECK(held&&busy&&closed&&canceled&&witness.expired()&&!pub.ready);
    CHECK(!slot.post(std::make_shared<Frame>(frame(4))));
    CompletionSlot<Id> shutdown;
    CHECK(shutdown.post(Id{5}));
    shutdown.close(); // stop racing a queued submission
    CHECK(shutdown.wait()==5);
    shutdown.retired();
    CHECK(!shutdown.wait());
}
}
static void recovery30(){
    Budget29 b;
    Us t=start;
    auto push=[&](Us cost,Us gpu,Us gap=16000){
        b.observe(RequestCost::split(cost,100,cost-200,gpu),6000,t+=gap,false);
    };
    push(2000,300);push(2100,300);push(8100,300);push(8500,300);
    CHECK(b.until>t&&!b.gpuOverload());
    push(2100,300,51000);
    CHECK(b.estimate(t)>=8100);
    push(2200,300);
    CHECK(b.request.estimate(t)==8100&&b.estimate(t)<5000);
    CHECK(b.estimate(t)>=b.dispatch+b.completion+b.host);
    CHECK(b.estimate(t-1)==0);
    auto canceled=b;
    canceled.observe(RequestCost::split(2000,100,1800,300),6000,t+16000,false,false);
    CHECK(!canceled.healthy&&canceled.estimate(t+16000)>=8100);
    push(2000,0);CHECK(b.estimate(t)>=8100);
    b.observe({},0,t,true);CHECK(!b.healthy&&!b.request.n&&!b.until);
    push(8000,7000);push(8200,7100);CHECK(b.gpuOverload());
    push(2000,300,101000);push(2100,300);CHECK(b.estimate(t)>=8000);
    push(2000,300,1000001);CHECK(b.healthy==1&&!b.gpuTail);
}
int main(){
    recovery30();
    capture();buffering();orderedTickets();presentation();budgets();patchARecovery();patchBSourceLimiter();patchCTiming();patchDFixedCapture();patchDRecovery();drainAndCancel();
}
