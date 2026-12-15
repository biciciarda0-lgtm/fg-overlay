// SPDX-License-Identifier: MIT
#include "fg_load.h"
#include <stdexcept>
#include <limits>
void demand(bool good){if(!good)throw std::runtime_error("adaptive FG policy");}
int main(){
    qwfg::LoadControl c;
    for(int i=0;i<200;++i)demand(!c.observe(.8,9,6,false)); // queue/CPU only
    for(int i=0;i<2;++i)demand(!c.observe(3,5,6,false));
    demand(c.observe(3,5,6,false)&&c.half);
    for(int i=0;i<89;++i)demand(!c.observe(.5,1,6,true));
    demand(!c.observe(.5,1,6,false));
    for(int i=0;i<89;++i)demand(!c.observe(.5,1,6,true));
    demand(c.observe(.5,1,6,true)&&!c.half);
    for(int i=0;i<2;++i)demand(!c.observe(3,5,6,false));
    demand(!c.observe(std::numeric_limits<double>::quiet_NaN(),5,6,false));
    demand(!c.observe(3,5,6,false));
}
