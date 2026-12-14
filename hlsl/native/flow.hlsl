// Original LarpFG prototype, Shader Model 5.0. Motion in full-size pixels.
// Census descriptors combine eight neighbor comparisons and quantized luma.
Texture2D<float4> A : register(t0);
Texture2D<float4> B : register(t1);
Texture2D<uint> CoarseA : register(t2);
Texture2D<uint> CoarseB : register(t3);
Texture2D<uint> FineA : register(t4);
Texture2D<uint> FineB : register(t5);
Texture2D<float4> Motion : register(t6);
Texture2D<float4> Confidence : register(t7);
Texture2D<uint> SceneFlag : register(t8);
Texture2D<float4> GlobalHint : register(t9);
RWTexture2D<uint> CA : register(u0);
RWTexture2D<uint> CB : register(u1);
RWTexture2D<float4> Flow : register(u2);
RWTexture2D<float4> Image : register(u3);
RWTexture2D<float4> ConfidenceOut : register(u4);
RWTexture2D<uint> SceneOut : register(u5);
RWTexture2D<float4> GlobalOut : register(u6);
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
// One 10x10 shared luma tile per 8x8 descriptor group (1-pixel halo).
// All 64 lanes participate, even at partial image edges, before any early return.
groupshared float TileA[100];
groupshared float TileB[100];
uint census_shared(uint2 local,bool first) {
    uint base=(local.y+1)*10+local.x+1;
    float c=first?TileA[base]:TileB[base];
    uint code=0,bit=0;
    [unroll] for(int y=-1;y<=1;++y) {
        [unroll] for(int x=-1;x<=1;++x) {
            if(x!=0 || y!=0) {
                uint neighbor=uint(int(base)+y*10+x);
                float v=first?TileA[neighbor]:TileB[neighbor];
                code|=(v>c?1u:0u)<<bit; ++bit;
            }
        }
    }
    return code|(uint(round(saturate(c)*255.0))<<8);
}
[numthreads(8,8,1)]
void Census(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID,uint lane:SV_GroupIndex) {
    int2 origin=int2(group.xy)*8-1;
    for(uint k=lane;k<100;k+=64) {
        int2 p=origin+int2(k%10,k/10);
        if(level.w==0) TileA[k]=luminance(p,true);
        TileB[k]=luminance(p,false);
    }
    GroupMemoryBarrierWithGroupSync();
    if(any(id.xy>=level.xy)) return;
    if(level.w==0) CA[id.xy]=census_shared(local.xy,true);
    CB[id.xy]=census_shared(local.xy,false);
}
uint descriptor(int2 p,bool fine,bool first) {
    int divisor=fine?4:8;
    int2 sz=(int2(dims.xy)+divisor-1)/divisor;
    p=clamp(p,int2(0,0),sz-1);
    if(fine) return first?FineA.Load(int3(p,0)):FineB.Load(int3(p,0));
    return first?CoarseA.Load(int3(p,0)):CoarseB.Load(int3(p,0));
}
// The source cross is invariant during a tile's search. Load it once per
// level and direction, then compare only destination descriptors per candidate.
struct Patch { uint4 v; uint last; };
Patch patch_at(int2 p,bool fine,bool first) {
    Patch a;
    a.v=uint4(descriptor(p,fine,first),descriptor(p+int2(-1,0),fine,first),
        descriptor(p+int2(1,0),fine,first),descriptor(p+int2(0,-1),fine,first));
    a.last=descriptor(p+int2(0,1),fine,first);
    return a;
}
float descriptor_cost(uint a,uint b) {
    return float(countbits((a^b)&255u))+0.025*abs(float(a>>8)-float(b>>8));
}
float cost(Patch source,int2 p,int2 delta,bool fine,bool forward) {
    int divisor=fine?4:8;
    int2 sz=(int2(dims.xy)+divisor-1)/divisor;
    if(any(p+delta<0)||any(p+delta>=sz)) return 1e6;
    Patch target=patch_at(p+delta,fine,!forward);
    // Match the old component order and distance penalty to preserve behavior.
    float sum=0;
    sum+=descriptor_cost(source.v.x,target.v.x);
    sum+=descriptor_cost(source.v.y,target.v.y);
    sum+=descriptor_cost(source.v.z,target.v.z);
    sum+=descriptor_cost(source.v.w,target.v.w);
    sum+=descriptor_cost(source.last,target.last);
    return sum+0.035*float(abs(delta.x)+abs(delta.y));
}
// GPU-only coarse camera predictor at the existing 1/4 descriptor resolution.
// Search +/-16 fine cells (64 full pixels) using 36 distributed samples.
// One 256-lane group; local moving objects still compete with this hint below.
groupshared float GlobalScore[256];
groupshared uint GlobalIndex[256];
float global_cost(int2 d) {
    int2 sz=(int2(dims.xy)+3)/4;
    float sum=0;uint count=0;
    [loop] for(int y=0;y<6;++y) [loop] for(int x=0;x<6;++x) {
        int2 p=min(int2((2*x+1)*sz.x/12,(2*y+1)*sz.y/12),sz-1);
        int2 q=p+d;
        if(any(q<0)||any(q>=sz)) continue;
        sum+=descriptor_cost(FineA.Load(int3(p,0)),FineB.Load(int3(q,0)));
        ++count;
    }
    if(count<18) return 1e6;
    // Normalize for overlap. Slightly prefer larger overlap and smaller motion.
    return sum/float(count)+0.025*float(36-count)+0.0125*float(abs(d.x)+abs(d.y));
}
int2 global_delta(uint k) {
    return int2(int(k%33)-16,int(k/33)-16);
}
bool prefer_global(float a,uint ai,float b,uint bi) {
    if(a!=b) return a<b;
    int2 da=global_delta(ai),db=global_delta(bi);
    int la=abs(da.x)+abs(da.y),lb=abs(db.x)+abs(db.y);
    return la!=lb?la<lb:ai<bi;
}
[numthreads(16,16,1)]
void GlobalPredict(uint lane:SV_GroupIndex) {
    float best=1e6;uint index=544u; // zero displacement
    [loop] for(uint k=lane;k<1089u;k+=256u) {
        float cost=global_cost(global_delta(k));
        if(prefer_global(cost,k,best,index)){best=cost;index=k;}
    }
    GlobalScore[lane]=best;GlobalIndex[lane]=index;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for(uint stride=128;stride>0;stride>>=1) {
        if(lane<stride&&prefer_global(GlobalScore[lane+stride],GlobalIndex[lane+stride],GlobalScore[lane],GlobalIndex[lane])){
            GlobalScore[lane]=GlobalScore[lane+stride];GlobalIndex[lane]=GlobalIndex[lane+stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane==0) {
        int2 d=global_delta(GlobalIndex[0]);
        float score=GlobalScore[0],zero=global_cost(int2(0,0));
        float trust=(1.0-smoothstep(1.4,4.0,score))*smoothstep(0.4,2.5,zero-score);
        GlobalOut[uint2(0,0)]=float4(float2(d),trust,score);
    }
}
float subpixel_offset(float minus,float center,float plus) {
    float denom=minus+plus-2.0*center;
    // Refine only a proper local minimum, not an edge/invalid candidate.
    if(minus>=1e5||plus>=1e5||minus<center||plus<center||denom<0.1) return 0.0;
    return clamp(0.5*(minus-plus)/denom,-0.5,0.5);
}
float3 match_tile(int2 center,bool forward) {
    int2 q=center/8;
    Patch coarse=patch_at(q,false,forward);
    int2 best=int2(0,0);
    float score=cost(coarse,q,best,false,forward);
    int2 fq=center/4;
    Patch fine=patch_at(fq,true,forward);
    if(score<0.10 && cost(fine,fq,int2(0,0),true,forward)<0.10) return float3(0,0,1);
    [loop] for(int y=-2;y<=2;++y) [loop] for(int x=-2;x<=2;++x) {
        if(x==0&&y==0) continue; // already evaluated
        int2 d=int2(x,y)*2;
        float s=cost(coarse,q,d,false,forward);
        if(s<score){score=s;best=d;}
    }
    int2 origin=best;
    [loop] for(int y=-1;y<=1;++y) [loop] for(int x=-1;x<=1;++x) {
        if(x==0&&y==0) continue;
        int2 d=origin+int2(x,y);
        float s=cost(coarse,q,d,false,forward);
        if(s<score){score=s;best=d;}
    }
    origin=best*2; best=origin;
    score=cost(fine,fq,best,true,forward);
    float zero=cost(fine,fq,int2(0,0),true,forward);
    if(zero<score){score=zero;best=int2(0,0);}
    [loop] for(int y=-1;y<=1;++y) [loop] for(int x=-1;x<=1;++x) {
        int2 d=origin+int2(x,y);
        if((x==0&&y==0)||all(d==0)) continue;
        float s=cost(fine,fq,d,true,forward);
        if(s<score){score=s;best=d;}
    }
    // Compare the coherent camera prediction against the local fine cost.
    // A global hint can recover a displacement missed by the sparse coarse search.
    float4 hint=GlobalHint.Load(int3(0,0,0));
    if(hint.z>=0.3) {
        int2 d=int2(hint.xy)*(forward?1:-1);
        float s=cost(fine,fq,d,true,forward);
        if(s<score||(hint.z>0.8&&s<=score+0.10)){score=s;best=d;}
        // A small local neighborhood accommodates independently moving objects.
        [unroll] for(int k=0;k<4;++k) {
            int2 offset=k==0?int2(-1,0):k==1?int2(1,0):k==2?int2(0,-1):int2(0,1);
            int2 candidate=d+offset;
            float v=cost(fine,fq,candidate,true,forward);
            if(v<score){score=v;best=candidate;}
        }
    }
    // The best cross-patch cost measures residual disagreement. Moving matches
    // with tiny improvement over zero displacement get reduced confidence.
    float trust=1.0-smoothstep(10.0,28.0,score);
    if(any(best!=0)) trust*=lerp(0.45,1.0,saturate((zero-score)/3.0));
    float2 refined=float2(best);
    // Quadratic interpolation of the fine-cost minimum (up to +/-2 full pixels).
    // Preserve exact matches and zero-motion UI; reject poorly constrained minima.
    if(any(best!=0)&&trust>=0.55&&score>1.0) {
        float l=cost(fine,fq,best+int2(-1,0),true,forward);
        float r=cost(fine,fq,best+int2(1,0),true,forward);
        float u=cost(fine,fq,best+int2(0,-1),true,forward);
        float d=cost(fine,fq,best+int2(0,1),true,forward);
        refined+=float2(subpixel_offset(l,score,r),subpixel_offset(u,score,d));
    }
    return float3(refined*4.0,trust);
}
[numthreads(8,8,1)]
void Match(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    int2 p=min(int2(id.xy)*16+8,int2(dims.xy)-1);
    float3 forward=match_tile(p,true);
    float3 backward=match_tile(p,false);
    Flow[id.xy]=float4(forward.xy,backward.xy);
    ConfidenceOut[id.xy]=float4(forward.z,backward.z,0,0);
}
void compare_exchange(inout float4 a,inout float4 b) {
    float4 lo=min(a,b),hi=max(a,b);a=lo;b=hi;
}
[numthreads(8,8,1)]
void Median(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    float4 v[9];
    float2 trust=Confidence.Load(int3(id.xy,0)).xy;
    [unroll] for(int y=0;y<3;++y) [unroll] for(int x=0;x<3;++x) {
        int2 p=clamp(int2(id.xy)+int2(x-1,y-1),int2(0,0),int2(dims.zw)-1);
        v[y*3+x]=Motion.Load(int3(p,0));
    }
    float4 center=v[4];
    uint2 support=0;
    // An isolated but low-cost match on repeated texture is not sufficient
    // evidence of a motion boundary; require nearby vector agreement.
    [unroll] for(int k=0;k<9;++k) if(k!=4) {
        support.x+=all(abs(v[k].xy-center.xy)<=4.0)?1u:0u;
        support.y+=all(abs(v[k].zw-center.zw)<=4.0)?1u:0u;
    }
    // Median-of-nine selection network: 19 pair comparisons instead of 36.
    compare_exchange(v[1],v[2]);compare_exchange(v[4],v[5]);compare_exchange(v[7],v[8]);
    compare_exchange(v[0],v[1]);compare_exchange(v[3],v[4]);compare_exchange(v[6],v[7]);
    compare_exchange(v[1],v[2]);compare_exchange(v[4],v[5]);compare_exchange(v[7],v[8]);
    compare_exchange(v[0],v[3]);compare_exchange(v[5],v[8]);compare_exchange(v[4],v[7]);
    compare_exchange(v[3],v[6]);compare_exchange(v[1],v[4]);compare_exchange(v[2],v[5]);
    compare_exchange(v[4],v[7]);compare_exchange(v[4],v[2]);compare_exchange(v[6],v[4]);compare_exchange(v[4],v[2]);
    float4 filtered=v[4];
    // Preserve a reliable center at a motion boundary instead of dragging it
    // toward a different foreground/background vector. Large changes to less
    // reliable centers reduce trust; the warp can then use the clean side.
    float df=length(center.xy-filtered.xy),db=length(center.zw-filtered.zw);
    if(trust.x>0.8&&df>6.0&&support.x>=2) filtered.xy=center.xy;
    else trust.x*=1.0-0.60*smoothstep(4.0,20.0,df);
    if(trust.y>0.8&&db>6.0&&support.y>=2) filtered.zw=center.zw;
    else trust.y*=1.0-0.60*smoothstep(4.0,20.0,db);
    Flow[id.xy]=filtered;
    ConfidenceOut[id.xy]=float4(trust,0,0);
}
// An image-wide reliability gate over 64 evenly spaced motion tiles.
// This is deliberately conservative: a cut, large illumination jump, or
// unresolved motion across most of the scene should not invent warped pixels.
groupshared uint BadTile[64];
[numthreads(8,8,1)]
void SceneGate(uint3 id:SV_DispatchThreadID,uint lane:SV_GroupIndex) {
    int2 p=min(int2((id.xy*2+1)*dims.zw/16),int2(dims.zw)-1);
    float2 trust=Confidence.Load(int3(p,0)).xy;
    int2 q=min(p*16+8,int2(dims.xy)-1)/8;
    uint a=descriptor(q,false,true),b=descriptor(q,false,false);
    uint ca=a&255u,cb=b&255u;
    bool flat=(ca==0u||ca==255u)&&(cb==0u||cb==255u);
    bool jump=flat&&abs(int(a>>8)-int(b>>8))>40;
    // Consistency at transported positions helps distinguish coherent camera
    // motion from widespread unrelated texture matches.
    float4 m=Motion.Load(int3(p,0));
    float2 uv=(float2(p)+0.5)/float2(dims.zw);
    float2 back=Motion.SampleLevel(LinearClamp,uv+m.xy/16.0/float2(dims.zw),0).zw;
    float2 ahead=Motion.SampleLevel(LinearClamp,uv+m.zw/16.0/float2(dims.zw),0).xy;
    bool inconsistent=length(m.xy+back)>4.0+0.20*length(m.xy)&&
                      length(m.zw+ahead)>4.0+0.20*length(m.zw);
    bool changed=countbits((a^b)&255u)>=4;
    BadTile[lane]=(max(trust.x,trust.y)<0.30||jump||(changed&&inconsistent))?1u:0u;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for(uint stride=32;stride>0;stride>>=1) {
        if(lane<stride) BadTile[lane]+=BadTile[lane+stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane==0) SceneOut[uint2(0,0)]=BadTile[0]>=48?1u:0u;
}
float2 confidence_at(float2 p) {
    float2 uv=((p+0.5)/16.0)/float2(dims.zw);
    return Confidence.SampleLevel(LinearClamp,uv,0).xy;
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
    [branch] if(SceneFlag.Load(int3(0,0,0))!=0) {
        Image[id.xy]=float4(color_at(p,false),1);return;
    }
    float4 m=motion_at(p);
    // Exactly zero motion is a common case in UI, menus, and static scenery.
    // It reduces the existing warp formula to two color samples.
    [branch] if(all(m==0.0)) {
        float3 a=color_at(p,true),b=color_at(p,false);
        float diff=length(a-b);
        float2 trust=confidence_at(p);
        Image[id.xy]=float4(saturate(diff<0.015||diff>0.55||max(trust.x,trust.y)<0.35?b:lerp(a,b,0.5)),1);
        return;
    }
    float2 pa=p-0.5*m.xy,pb=p-0.5*m.zw;
    float2 f=motion_at(pa).xy,b=motion_at(pb).zw;
    pa=p-0.5*f;pb=p-0.5*b;
    float2 back=motion_at(pa+f).zw;
    float2 ahead=motion_at(pb+b).xy;
    float3 a=color_at(pa,true),c=color_at(pb,false);
    float fl=length(f),bl=length(b);
    bool validA=all(pa>=0)&&all(pa<float2(dims.xy))&&length(f+back)<=4.0+0.20*fl&&confidence_at(pa).x>=0.35;
    bool consistentB=all(pb>=0)&&all(pb<float2(dims.xy))&&length(b+ahead)<=4.0+0.20*bl;
    float trustB=confidence_at(pb).y;
    bool validB=consistentB&&trustB>=0.35;
    // If the newly added confidence test rejects an otherwise consistent
    // current-frame sample, do not replace it with a potentially unrelated
    // previous-frame sample. Prefer the unwarped current frame.
    if(consistentB&&!validB){Image[id.xy]=float4(color_at(p,false),1);return;}
    // Only fetch unwarped colors when the old fallback actually needs them.
    [branch] if((!validA&&!validB)||length(a-c)>0.55) {
        Image[id.xy]=float4(saturate(color_at(p,false)),1);
        return;
    }
    float3 outColor=validA&&validB?lerp(a,c,0.5):validA?a:c;
    [branch] if(fl+bl<3.0) {
        float3 originalA=color_at(p,true),originalB=color_at(p,false);
        if(length(originalA-originalB)<0.015) outColor=originalB;
    }
    Image[id.xy]=float4(saturate(outColor),1);
}
