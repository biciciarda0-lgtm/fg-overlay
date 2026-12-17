// SPDX-License-Identifier: MIT
#include "pacing.h"
#include "gpu_sync.h"
#include "sync_engine.h"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace qw;

static void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

int main() {
    BoundedFlightRing<1> ring;
    unsigned slot=0;
    check(ring.tryAcquire(4,1,100,slot),"acquire");
    check(!ring.retire(slot,4,2,FenceRetirementState::waitedOk),"wrong epoch");
    check(!ring.retire(slot,4,1,FenceRetirementState::timedOut),"timeout");
    check(!ring.retire(slot,4,1,FenceRetirementState::waitedOk)&&ring.quarantined&&ring.timeoutCount==1&&!ring.canAcquire(),"timeout quarantine");
    BackendRecovery r;
    check(!r.retire(true,100) && !r.retire(false,200),"isolated miss");
    check(!r.retire(true,300) && r.retire(true,400),"two misses");
    for (int i=0;i<30;++i) r.retire(false,500+i);
    check(!r.probe(0,5000399) && !r.probe(1,5000400),"cooldown and pair lock");
    check(r.probe(0,5000400) && !r.fallback,"QW probe");
    for (unsigned fps : {30,60,90,100,120,144}) {
        for (unsigned factor : {2,3,4}) {
            Plan p(autoCap(144),144,true,true,false,false,false,false,true,true,true,true);
            p.priority40=p.stability41=p.alpha50=true;
            p.requestedMultiplier=MultiplierMode(factor-2);
            p.maxGeneratedPerInterval=factor-1;
            unsigned generated=0,peak=0;
            for (Id id=1;id<=60;++id) {
                Us t=1000000+Us(id)*period(fps);
                Frame f{id,t,t+100,true,{},id};
                p.take(f,t+100,true);
                unsigned count=0;
                Us time=t+100;
                while(p.mid) {
                    check(p.pairMatches(id-1,id)&&!p.pairMatches(id,id+1),"stale pair");
                    check(++count<factor,"excess phases");
                    check(std::abs(p.activePhase-float(count)/(p.schedule50.count+1))<1e-5,"phase");
                    time=std::max(time+650,p.midDue);
                    if(p.action(time,id)!=Kind::mid) break;
                    p.result(Kind::mid,Draw::ok,time+=200);
                    ++generated;
                    peak=std::max(peak,count);
                }
                time=std::max(time,p.realDue);
                check(p.action(time,0)==Kind::real,"real priority");
                p.result(Kind::real,Draw::ok,time+200);
                check(!p.pairMatches(id-1,id),"retired pair");
            }
            std::cout<<fps<<" x"<<factor<<" generated="<<generated<<" peak="<<peak<<std::endl;
            check(fps==144 ? !generated : generated>0,"display capacity");
            if(fps==30) check(peak==factor-1,"30 FPS multiplier");
            check((60+generated)*fps<=144*60,"display limit");
            p.reset();
            check(!p.mid&&!p.schedule50.hasActiveSlot(),"focus reset");
        }
    }
}
