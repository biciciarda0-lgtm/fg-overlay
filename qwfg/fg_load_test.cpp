// SPDX-License-Identifier: MIT
#include "fg_load.h"
#include <stdexcept>
#include <limits>
void demand(bool good){if(!good)throw std::runtime_error("adaptive FG policy");}
int main(){
    qwfg::LoadControl c;
    // CPU/output/capture-only misses do not cause a downshift.
    for(int i=0;i<200;++i)demand(!c.observe(.8,1,9,6,false));
    // GPU fence-dominated misses, even with fast kernels.
    demand(!c.observe(.8,7,9,6,false));
    for(int i=0;i<10;++i)demand(!c.observe(.8,2,3,6,true));
    demand(c.observe(.8,8,9,6,false)&&c.half);
    // Continued fence pressure never promotes half back to balanced.
    for(int i=0;i<200;++i)demand(!c.observe(.3,4,5,6,true));
    for(int i=0;i<89;++i)demand(!c.observe(.5,1,2,6,true));
    demand(!c.observe(.5,1,2,6,false));
    for(int i=0;i<89;++i)demand(!c.observe(.5,1,2,6,true));
    demand(c.observe(.5,1,2,6,true)&&!c.half);
    demand(!c.observe(3,5,6,6,false));
    for(int i=0;i<16;++i)demand(!c.observe(.8,1,2,6,true));
    demand(!c.observe(3,5,6,6,false));
    demand(!c.observe(std::numeric_limits<double>::quiet_NaN(),5,6,6,false));
    demand(c.observe(3,5,6,6,false)&&c.half);
    qwfg::LoadControl sustained;
    for(int i=0;i<5;++i)demand(!sustained.observe(.9,5,7,9,true));
    // Request fraction is ~78%; fence fraction is ~56%.
    demand(sustained.observe(.9,5,7,9,true)&&sustained.half);

    qwfg::LoadControl dynamic;
    int64_t time=1000000;
    auto observe=[&](double gpu,double fence,double request,bool delivered){
        time+=16667;
        return dynamic.observeDynamic(gpu,fence,request,10,delivered,time);
    };
    // Superseded before cutoff, CPU-only misses, missing timestamps.
    for(int i=0;i<20;++i){
        demand(!observe(4,7,8,false));
        demand(!observe(1,2,11,false));
        demand(!observe(0,11,12,false));
    }
    demand(!observe(4,7,11,false));
    time+=2000000; // old pressure must expire
    demand(!observe(4,7,11,false));
    demand(observe(2,8,10,false)&&dynamic.half);
    for(int i=0;i<89;++i)demand(!observe(1,2,3,true));
    demand(!observe(4,7,8,false)&&dynamic.cool==89);
    demand(!observe(0,11,12,false)&&dynamic.cool==89);
    demand(!observe(1,2,5,true)&&dynamic.cool==85);
    for(int i=0;i<4;++i)demand(!observe(1,2,3,true));
    demand(observe(1,2,3,true)&&!dynamic.half);
    for(int i=0;i<11;++i)demand(!observe(3.5,5,6.5,true));
    demand(observe(3.5,5,6.5,true)&&dynamic.half);
}
