// SPDX-License-Identifier: MIT
#pragma once
#include "pacing.h"
#include <array>
namespace qw {
struct ProfileMeter {
    Us start=0,last=0;
    unsigned frames=0,count=0,cursor=0;
    std::array<unsigned,4> rates{};
    void reset(){*this={};}
    unsigned observe(Us stamp,unsigned hz){
        if(stamp<=last)return recommendation(hz);
        if(!start){start=last=stamp;return 0;}
        if(stamp-last>250000){reset();start=last=stamp;return 0;}
        last=stamp;++frames;
        if(stamp-start>=1000000){
            rates[cursor]=unsigned(Us(frames)*1000000/(stamp-start));
            cursor=(cursor+1)%rates.size();count=std::min<unsigned>(count+1,rates.size());
            frames=0;start=stamp;
        }
        return recommendation(hz);
    }
    unsigned recommendation(unsigned hz)const{
        if(count<rates.size())return 0;
        const auto low=*std::min_element(rates.begin(),rates.end());
        // Source rate is a capture estimate; reserve headroom before recommending.
        for(unsigned fps:{60u,45u,30u})
            if(doubleRate(fps,hz)&&low>=fps+(fps==30?0:fps/10))return fps;
        return 0;
    }
};
}
