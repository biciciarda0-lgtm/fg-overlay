// Original LarpFG prototype, Shader Model 5.0. Motion in full-size pixels.
// Census descriptors combine eight neighbor comparisons and quantized luma.
Texture2D<float4> A : register(t0);
Texture2D<float4> B : register(t1);
Texture2D<uint> CoarseA : register(t2);
Texture2D<uint> CoarseB : register(t3);
Texture2D<uint> FineA : register(t4);
Texture2D<uint> FineB : register(t5);
Texture2D<float4> Motion : register(t6);
RWTexture2D<uint> CA : register(u0);
RWTexture2D<uint> CB : register(u1);
RWTexture2D<float4> Flow : register(u2);
RWTexture2D<float4> Image : register(u3);
SamplerState LinearClamp : register(s0);
cbuffer Params : register(b0) {
    uint4 dims; // output w,h; motion grid w,h
    uint4 level; // census w,h, divisor, reserved
};
float luminance(int2 p,bool first) {
    p=clamp(p,int2(0,0),int2(level.xy)-1);
    float2 uv=(float2(p)+0.5)/float2(level.xy);
    float3 c=first?A.SampleLevel(LinearClamp,uv,0).rgb:B.SampleLevel(LinearClamp,uv,0).rgb;
    return dot(c,float3(0.2126,0.7152,0.0722));
}
uint census(int2 p,bool first) {
    float c=luminance(p,first);
    uint code=0,bit=0;
    [unroll] for(int y=-1;y<=1;++y) {
        [unroll] for(int x=-1;x<=1;++x) {
            if(x!=0 || y!=0) {code|=(luminance(p+int2(x,y),first)>c?1u:0u)<<bit; ++bit;}
        }
    }
    return code|(uint(round(saturate(c)*255.0))<<8);
}
[numthreads(8,8,1)]
void Census(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=level.xy)) return;
    if(level.w==0) CA[id.xy]=census(int2(id.xy),true);
    CB[id.xy]=census(int2(id.xy),false);
}
uint descriptor(int2 p,bool fine,bool first) {
    int divisor=fine?4:8;
    int2 sz=(int2(dims.xy)+divisor-1)/divisor;
    p=clamp(p,int2(0,0),sz-1);
    if(fine) return first?FineA.Load(int3(p,0)):FineB.Load(int3(p,0));
    return first?CoarseA.Load(int3(p,0)):CoarseB.Load(int3(p,0));
}
float cost(int2 p,int2 delta,bool fine,bool forward) {
    int divisor=fine?4:8;
    int2 sz=(int2(dims.xy)+divisor-1)/divisor;
    if(any(p+delta<0)||any(p+delta>=sz)) return 1e6;
    float sum=0;
    // A cross-shaped five-sample patch. Census Hamming + weak luma tie-break.
    [unroll] for(int k=0;k<5;++k) {
        int2 offset=k==0?int2(0,0):k==1?int2(-1,0):k==2?int2(1,0):k==3?int2(0,-1):int2(0,1);
        uint a=descriptor(p+offset,fine,forward);
        uint b=descriptor(p+offset+delta,fine,!forward);
        sum+=float(countbits((a^b)&255u))+0.025*abs(float(a>>8)-float(b>>8));
    }
    return sum+0.035*float(abs(delta.x)+abs(delta.y));
}
int2 match_tile(int2 center,bool forward) {
    int2 q=center/8;
    int2 best=int2(0,0);
    float score=cost(q,best,false,forward);
    // Exact/near-exact local agreement: avoid costly search on static tiles.
    if(score<0.10 && cost(center/4,int2(0,0),true,forward)<0.10) return int2(0,0);
    [loop] for(int y=-2;y<=2;++y) [loop] for(int x=-2;x<=2;++x) {
        int2 d=int2(x,y)*2;
        float s=cost(q,d,false,forward);
        if(s<score){score=s;best=d;}
    }
    int2 origin=best;
    [loop] for(int y=-1;y<=1;++y) [loop] for(int x=-1;x<=1;++x) {
        int2 d=origin+int2(x,y);
        float s=cost(q,d,false,forward);
        if(s<score){score=s;best=d;}
    }
    q=center/4; origin=best*2; best=origin;
    score=cost(q,best,true,forward);
    // Include zero explicitly to avoid inventing motion on repeated texture.
    float zero=cost(q,int2(0,0),true,forward);
    if(zero<score){score=zero;best=int2(0,0);}
    [loop] for(int y=-1;y<=1;++y) [loop] for(int x=-1;x<=1;++x) {
        int2 d=origin+int2(x,y);
        float s=cost(q,d,true,forward);
        if(s<score){score=s;best=d;}
    }
    return best*4;
}
[numthreads(8,8,1)]
void Match(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    int2 p=min(int2(id.xy)*16+8,int2(dims.xy)-1);
    int2 forward=match_tile(p,true);
    int2 backward=match_tile(p,false);
    Flow[id.xy]=float4(float2(forward),float2(backward));
}
[numthreads(8,8,1)]
void Median(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    float4 values[9];
    [unroll] for(int y=0;y<3;++y) [unroll] for(int x=0;x<3;++x) {
        int2 p=clamp(int2(id.xy)+int2(x-1,y-1),int2(0,0),int2(dims.zw)-1);
        values[y*3+x]=Motion.Load(int3(p,0));
    }
    // Componentwise median via fixed sorting network-like bubble passes.
    [unroll] for(int i=0;i<8;++i) [unroll] for(int j=0;j<8-i;++j) {
        float4 a=values[j],b=values[j+1]; values[j]=min(a,b); values[j+1]=max(a,b);
    }
    Flow[id.xy]=values[4];
}
float4 motion_at(float2 p) {
    float2 uv=((p+0.5)/16.0)/float2(dims.zw);
    return Motion.SampleLevel(LinearClamp,uv,0);
}
float3 color_at(float2 p,bool first) {
    float2 uv=(p+0.5)/float2(dims.xy);
    return first?A.SampleLevel(LinearClamp,uv,0).rgb:B.SampleLevel(LinearClamp,uv,0).rgb;
}
[numthreads(8,8,1)]
void Warp(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.xy)) return;
    float2 p=float2(id.xy);
    float4 m=motion_at(p);
    float2 pa=p-0.5*m.xy,pb=p-0.5*m.zw;
    float2 f=motion_at(pa).xy,b=motion_at(pb).zw;
    pa=p-0.5*f;pb=p-0.5*b;
    float2 back=motion_at(pa+f).zw;
    float2 ahead=motion_at(pb+b).xy;
    float3 a=color_at(pa,true),c=color_at(pb,false);
    float3 originalA=color_at(p,true),originalB=color_at(p,false);
    bool validA=all(pa>=0)&&all(pa<float2(dims.xy))&&length(f+back)<=4.0+0.20*length(f);
    bool validB=all(pb>=0)&&all(pb<float2(dims.xy))&&length(b+ahead)<=4.0+0.20*length(b);
    float3 outColor=validA&&validB?lerp(a,c,0.5):validA?a:validB?c:originalB;
    // Only unchanged low-motion pixels are clamped; not semantic HUD detection.
    if(length(f)+length(b)<3.0 && length(originalA-originalB)<0.015) outColor=originalB;
    // Conservative fallback for high-disagreement matches / cuts.
    if(length(a-c)>0.55) outColor=originalB;
    Image[id.xy]=float4(saturate(outColor),1);
}
