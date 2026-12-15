// SPDX-License-Identifier: MIT
#pragma once
#include <array>

namespace qw::edge {
// Live surfaces are at least 64x64. Integer widths are also passed to HLSL.
// Half-open top/bottom own the corners. No pixel is shaded twice.
struct Band {
    int w,h,x,y;
    constexpr Band(int width,int height):w(width),h(height),x(w/24),y(h/24){}
    template<class Rect> constexpr std::array<Rect,4> strips()const{
        return {{{0,0,w,y},{0,h-y,w,h},{0,y,x,h-y},{w-x,y,w,h-y}}};
    }
};
}
