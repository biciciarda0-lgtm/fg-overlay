// SPDX-License-Identifier: MIT
#include "diagnostics.h"
#include <cassert>
#include <iostream>
using namespace qw;
int main(){
    GapHistogram h;
    assert(h.percentile(95)==-1);
    h.add(-1);
    assert(h.count==0);
    for(int i=0;i<95;++i)h.add(16667);
    for(int i=0;i<4;++i)h.add(33001);
    h.add(180001);
    assert(h.count==100&&h.worst==180001&&h.over100==1);
    assert(h.percentile(95)==18000&&h.percentile(99)==34000);
    assert(h.percentile(100)==180001&&h.percentile(0)==-1);
    GapHistogram b;
    b.add(0);b.add(2000);b.add(2001);b.add(100000);b.add(100001);
    assert(b.bins[0]==2&&b.bins[1]==1&&b.bins[49]==1&&b.bins[50]==1);
    assert(b.over100==1&&b.percentile(80)==100000);
    // A non-assert check also works in Release/NDEBUG.
    if(h.count!=100||h.percentile(95)!=18000||h.percentile(99)!=34000||
       h.worst!=180001||h.over100!=1||h.percentile(100)!=180001||
       b.bins[0]!=2||b.bins[1]!=1||b.bins[49]!=1||b.bins[50]!=1)return 1;
    std::cout<<"Host gap histogram and overflow passed\n";
}
