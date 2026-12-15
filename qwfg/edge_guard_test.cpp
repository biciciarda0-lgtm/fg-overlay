// SPDX-License-Identifier: MIT
#include "edge_guard.h"
#include <algorithm>
#include <cstdio>

namespace {
using qw::edge::Band;
struct Rect {int left,top,right,bottom;};
struct RGB {float r,g,b;};

// Scalar reference for EdgePS. SV_Position at (x+.5,y+.5)
// truncates to (x,y). Load returns normalized channels without filtering or
// sRGB conversion. max(abs(delta)) ignores alpha and is invariant to R/B
// permutation. The shader uses these same binary-exact thresholds and
// smoothstep polynomial. Test weights before UNORM quantization, since
// fused operations and rounding can differ. Zero weight means discard.
constexpr float gap(RGB a,RGB b){
    auto diff=[](float x,float y){return x>y?x-y:y-x;};
    return std::max({diff(a.r,b.r),diff(a.g,b.g),diff(a.b,b.b)});
}
constexpr float ramp(float lo,float hi,float v){
    float t=std::clamp((v-lo)/(hi-lo),0.f,1.f);
    return t*t*(3-2*t);
}
constexpr float weight(Band s,int x,int y,RGB a,RGB b,RGB m){
    float dx=float(std::min(x,s.w-1-x))/s.x;
    float dy=float(std::min(y,s.h-1-y))/s.y;
    float taper=std::clamp(1.f-std::min(dx,dy),0.f,1.f);
    return 0.25f*taper*ramp(0.125f,0.375f,gap(a,b))*
           ramp(0.09375f,0.25f,std::min(gap(m,a),gap(m,b)));
}
constexpr RGB a{0,0,0}, b{1,1,1}, mid{0.5f,0.5f,0.5f};
constexpr Band s(192,96);
constexpr float red(RGB first,RGB second,RGB generated){
    float k=weight(s,0,0,first,second,generated);
    return generated.r+k*(second.r-generated.r);
}
static_assert(red(a,b,mid)==0.625f && red(b,a,mid)==0.375f); // always toward B
static_assert(weight(s,0,0,a,a,b)==0); // static despite a bad generated pixel
static_assert(weight(s,0,0,a,{0.125f,0,0},b)==0);
static_assert(weight(s,0,0,a,b,a)==0 && weight(s,0,0,a,b,b)==0);
static_assert(weight(s,0,0,a,b,{0,0,0.09375f})==0);
static_assert(weight(s,0,0,a,b,{1,0.90625f,1})==0);
static_assert(weight(s,0,0,a,{0,0.25f,0},b)==0.125f); // change ramp midpoint
static_assert(weight(s,0,0,a,b,{0.171875f,0,0})==0.125f); // distance ramp midpoint
static_assert(weight(s,0,0,a,b,mid)==0.25f); // no extra gain at a corner
static_assert(weight(s,4,48,a,b,mid)==0.125f && weight(s,96,2,a,b,mid)==0.125f);
static_assert(weight(s,7,48,a,b,mid)==0.03125f && weight(s,8,48,a,b,mid)==0);
static_assert(weight(s,96,48,a,b,mid)==0);

bool coverage(Band band){
    auto strips=band.strips<Rect>();
    for(int y=0;y<band.h;++y)for(int x=0;x<band.w;++x){
        int hits=0;
        for(auto r:strips)
            hits+=(x>=r.left&&x<r.right&&y>=r.top&&y<r.bottom);
        float k=weight(band,x,y,a,b,mid);
        if(hits!=int(k>0)||k>0.25f||k!=weight(band,band.w-1-x,band.h-1-y,a,b,mid)
           ||weight(band,x,y,b,b,a)!=0)return false;
    }
    return true;
}
}
int main(){
    for(auto band:{Band(64,64),Band(193,99),Band(81,241),Band(1920,1080)}){
        if(!coverage(band)){
            std::fprintf(stderr,"Edge strip coverage failed at %dx%d\n",band.w,band.h);
            return 1;
        }
    }
}
