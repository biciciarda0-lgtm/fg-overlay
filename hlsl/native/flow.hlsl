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
Texture2D<float4> PriorMotion : register(t10);
Texture2D<float4> PriorConfidence : register(t11);
Texture2D<uint> PriorScene : register(t12);
Texture2D<float4> DetailMotion : register(t13);
Texture2D<uint> HudHistory : register(t14);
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
    uint4 level; // Census: w,h,divisor,cache; other passes: x=history flags,y=debug,w=tier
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
// GPU-only global camera predictor. A sparse full-resolution RGB search
// prevents 1/4 descriptor-grid aliasing for non-multiple-of-four motion.
// 36 cached source samples; 1089 coarse candidates, then at most 196
// pixel-precision candidates in four independently selected neighborhoods.
// Four independent 64-lane workgroups run the same search partitions.
// A tiny GPU-only resolve pass reduces the four candidates with identical tie rules.
groupshared float GlobalScore[64];
groupshared uint GlobalIndex[64];
groupshared float3 GlobalColors[36];
groupshared int2 GlobalPoints[36];
float rgb_error(float3 a,float3 b) {
    return dot(abs(a-b),float3(0.33333333,0.33333333,0.33333333));
}
float global_cost_px(int2 d) {
    int2 sz=int2(dims.xy);
    float sum=0;uint count=0;
    // Global prediction is fixed-size, independent of frame resolution.
    // Keep all 36 samples even in Performance: sparse sampling aliased
    // non-multiple-of-four translation in the initial v0.1.8 candidate.
    [loop] for(uint k=0;k<36;++k) {
        int2 q=GlobalPoints[k]+d;
        if(any(q<0)||any(q>=sz)) continue;
        sum+=rgb_error(GlobalColors[k],B.Load(int3(q,0)).rgb);
        ++count;
    }
    if(count<18u) return 1e6;
    return sum/float(count)+0.001*float(36u-count)+0.00015*float(abs(d.x)+abs(d.y));
}
int2 coarse_delta(uint k) {return (int2(int(k%33),int(k/33))-16)*4;}
int2 pixel_delta(uint k) {return int2(int(k%129),int(k/129))-64;}
uint pixel_index(int2 d) {return uint((d.y+64)*129+d.x+64);}
bool prefer_global(float a,uint ai,float b,uint bi) {
    if(a!=b) return a<b;
    int2 da=pixel_delta(ai),db=pixel_delta(bi);
    int la=abs(da.x)+abs(da.y),lb=abs(db.x)+abs(db.y);
    return la!=lb?la<lb:ai<bi;
}
[numthreads(64,1,1)]
void GlobalPredict(uint3 group:SV_GroupID,uint lane:SV_GroupIndex) {
    if(lane<36) {
        int x=int(lane%6),y=int(lane/6);
        int2 p=int2((2*x+1)*int(dims.x)/12,(2*y+1)*int(dims.y)/12);
        p=clamp(p+int2((x+2*y)%4-1,(2*x+y)%4-1),int2(0,0),int2(dims.xy)-1);
        GlobalPoints[lane]=p;GlobalColors[lane]=A.Load(int3(p,0)).rgb;
    }
    GroupMemoryBarrierWithGroupSync();
    float best=1e6;uint index=pixel_index(int2(0,0));
    // Keep the 0.1.8.1 partition and candidate order exactly. Each group
    // handles one former 64-lane partition; total destination loads unchanged.
    [loop] for(uint k=group.x*64u+lane;k<1089u;k+=256u) {
        int2 d=coarse_delta(k);float score=global_cost_px(d);uint id=pixel_index(d);
        if(prefer_global(score,id,best,index)){best=score;index=id;}
    }
    GlobalScore[lane]=best;GlobalIndex[lane]=index;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for(uint stride=32;stride>0;stride>>=1) {
        if(lane<stride) {
            if(prefer_global(GlobalScore[lane+stride],GlobalIndex[lane+stride],GlobalScore[lane],GlobalIndex[lane])){
                GlobalScore[lane]=GlobalScore[lane+stride];GlobalIndex[lane]=GlobalIndex[lane+stride];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    int2 candidate=pixel_delta(GlobalIndex[0])+int2(int(lane%7)-3,int(lane/7)-3);
    bool inside=lane<49&&all(abs(candidate)<=64);
    GroupMemoryBarrierWithGroupSync();
    GlobalScore[lane]=inside?global_cost_px(candidate):1e6;
    GlobalIndex[lane]=inside?pixel_index(candidate):pixel_index(int2(0,0));
    GroupMemoryBarrierWithGroupSync();
    [unroll] for(uint stride=32;stride>0;stride>>=1) {
        if(lane<stride) {
            if(prefer_global(GlobalScore[lane+stride],GlobalIndex[lane+stride],GlobalScore[lane],GlobalIndex[lane])){
                GlobalScore[lane]=GlobalScore[lane+stride];GlobalIndex[lane]=GlobalIndex[lane+stride];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane==0) {
        float zero=group.x==0?global_cost_px(int2(0,0)):0;
        GlobalOut[uint2(group.x,0)]=float4(float2(pixel_delta(GlobalIndex[0]))/4.0,zero,GlobalScore[0]);
    }
}
[numthreads(1,1,1)]
void GlobalResolve(uint3 id:SV_DispatchThreadID) {
    float4 best=GlobalHint.Load(int3(0,0,0));
    float zero=best.z;
    [unroll] for(uint k=1;k<4;++k) {
        float4 candidate=GlobalHint.Load(int3(k,0,0));
        if(prefer_global(candidate.w,pixel_index(int2(round(candidate.xy*4.0))),
                         best.w,pixel_index(int2(round(best.xy*4.0))))) best=candidate;
    }
    float trust=(1.0-smoothstep(0.06,0.20,best.w))*smoothstep(0.025,0.13,zero-best.w);
    GlobalOut[uint2(0,0)]=float4(best.xy,trust,best.w);
}
// Five full-resolution samples check that a trusted camera shift also
// explains this local tile. An exact independent/static region wins over it.
float local_rgb_cost(int2 center,int2 delta,bool forward) {
    int2 sz=int2(dims.xy);
    if(any(center+delta<0)||any(center+delta>=sz))return 1e6;
    float sum=0;uint count=0;
    [unroll] for(uint k=0;k<5;++k) {
        int2 offset=k==0?int2(0,0):k==1?int2(-5,0):k==2?int2(5,0):k==3?int2(0,-5):int2(0,5);
        int2 p=center+offset,q=p+delta;
        if(all(p>=0)&&all(p<sz)&&all(q>=0)&&all(q<sz)){
            float3 a=forward?A.Load(int3(p,0)).rgb:B.Load(int3(p,0)).rgb;
            float3 b=forward?B.Load(int3(q,0)).rgb:A.Load(int3(q,0)).rgb;
            sum+=rgb_error(a,b);++count;
        }
    }
    return count>=3?sum/float(count):1e6;
}
// A stationary global scene permits a tightly bounded, independent-motion
// search only for tiles whose endpoint cross actually changed. Source taps
// are cached in registers; each candidate costs five destination loads.
struct LocalRGBPatch {float3 c,l,r,u,d;};
float3 full_rgb(int2 p,bool first) {
    return first?A.Load(int3(p,0)).rgb:B.Load(int3(p,0)).rgb;
}
LocalRGBPatch local_rgb_patch(int2 p,bool first) {
    LocalRGBPatch a;
    a.c=full_rgb(p,first);
    a.l=full_rgb(p+int2(-5,0),first);
    a.r=full_rgb(p+int2(5,0),first);
    a.u=full_rgb(p+int2(0,-5),first);
    a.d=full_rgb(p+int2(0,5),first);
    return a;
}
float cached_rgb_cost(LocalRGBPatch a,int2 p,bool first,float limit) {
    // Nonnegative residuals. Leave slack for float reassociation and keep
    // the full score for ties and every potential winner in both directions.
    float centerError=rgb_error(a.c,full_rgb(p,first));
    [branch] if(centerError>5.0*limit+0.00001)return limit;
    return (centerError+
            rgb_error(a.l,full_rgb(p+int2(-5,0),first))+
            rgb_error(a.r,full_rgb(p+int2(5,0),first))+
            rgb_error(a.u,full_rgb(p+int2(0,-5),first))+
            rgb_error(a.d,full_rgb(p+int2(0,5),first)))*0.2;
}
float diagonal_cost(int2 p,int2 d,bool forward) {
    float sum=0;
    [unroll] for(int y=-3;y<=3;y+=6) [unroll] for(int x=-3;x<=3;x+=6) {
        int2 q=p+int2(x,y);
        sum+=rgb_error(full_rgb(q,forward),full_rgb(q+d,!forward));
    }
    return sum*0.25;
}
bool stationary_hint(float4 hint) {
    return all(hint.xy==0.0)&&hint.w<=0.075;
}
// Only an exact/near-exact cross AND a separate diagonal check may set
// the verified flag. Failure is a normal fall-through to Census.
float4 independent_match(int2 center,bool forward) {
    int radius=level.w==0u?8:6;
    int margin=radius+5;
    if(any(center<margin)||any(center>=int2(dims.xy)-margin))return 0.0;
    LocalRGBPatch source=local_rgb_patch(center,forward);
    float still=cached_rgb_cost(source,center,!forward,1e6);
    if(still<=0.006) {
        if(diagonal_cost(center,int2(0,0),forward)<=0.012)return float4(0,0,1,1);
        return 0.0;
    }
    // Do not run a second search for faint/noisy changes.
    if(still<0.045)return 0.0;
    float best=still;int2 delta=int2(0,0);
    // Expanding square rings cover +/-8 pixels in steps of two, at most
    // 80 candidates. Stop at a verified near-exact candidate.
    [loop] for(int ring=2;ring<=radius;ring+=2) {
        [loop] for(int y=-ring;y<=ring;y+=2) [loop] for(int x=-ring;x<=ring;x+=2) {
            if(max(abs(x),abs(y))!=ring)continue;
            int2 d=int2(x,y);
            float v=cached_rgb_cost(source,center+d,!forward,best);
            if(v<best){best=v;delta=d;}
        }
        if(best<=0.006&&diagonal_cost(center,delta,forward)<=0.012)break;
    }
    // At most eight odd-pixel proposals around the best even displacement.
    int2 origin=delta;
    if(best>0.006) {
        [unroll] for(int y=-1;y<=1;++y) [unroll] for(int x=-1;x<=1;++x) {
            if(x==0&&y==0)continue;
            int2 d=origin+int2(x,y);
            if(any(abs(d)>radius))continue;
            float v=cached_rgb_cost(source,center+d,!forward,best);
            if(v<best){best=v;delta=d;}
        }
    }
    if(any(delta!=0)&&best<=0.012&&still-best>=0.035&&diagonal_cost(center,delta,forward)<=0.018)
        return float4(float2(delta),1,1);
    return 0.0;
}
float subpixel_offset(float minus,float center,float plus) {
    float denom=minus+plus-2.0*center;
    // Refine only a proper local minimum, not an edge/invalid candidate.
    if(minus>=1e5||plus>=1e5||minus<center||plus<center||denom<0.1) return 0.0;
    return clamp(0.5*(minus-plus)/denom,-0.5,0.5);
}
float4 match_tile(int2 center,bool forward) {
    int2 q=center/8;
    Patch coarse=patch_at(q,false,forward);
    int2 best=int2(0,0);
    float score=cost(coarse,q,best,false,forward);
    int2 fq=center/4;
    Patch fine=patch_at(fq,true,forward);
    float4 hint=GlobalHint.Load(int3(0,0,0));
    bool stationary=stationary_hint(hint);
    if(score<0.10 && cost(fine,fq,int2(0,0),true,forward)<0.10)
        return float4(0,0,1,stationary?1.0:0.0);
    if(stationary) {
        float4 local=independent_match(center,forward);
        if(local.w>0.5)return local;
    }
    // A locally verified, high-confidence camera translation can bypass
    // the costly block search. Low confidence/independent motion keeps it.
    if(hint.z>=0.70) {
        int2 pixel=int2(round(hint.xy*4.0))*(forward?1:-1);
        if(any(pixel!=0)) {
            float camera=local_rgb_cost(center,pixel,forward);
            if(camera<=0.018) {
                float still=local_rgb_cost(center,int2(0,0),forward);
                if(still>camera+0.025) return float4(float2(pixel),hint.z,0);
                if(still<=0.008) return float4(0,0,1,0);
            }
        }
    }
    int search=level.w>=2u?1:2;
    [loop] for(int y=-search;y<=search;++y) [loop] for(int x=-search;x<=search;++x) {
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
    float zero=all(origin==0)?score:cost(fine,fq,int2(0,0),true,forward);
    if(zero<score){score=zero;best=int2(0,0);}
    [loop] for(int y=-1;y<=1;++y) [loop] for(int x=-1;x<=1;++x) {
        int2 d=origin+int2(x,y);
        if((x==0&&y==0)||all(d==0)) continue;
        float s=cost(fine,fq,d,true,forward);
        if(s<score){score=s;best=d;}
    }
    // Compare the coherent camera prediction against the local fine cost.
    // A global hint can recover a displacement missed by the sparse coarse search.
    if(hint.z>=0.3) {
        int2 d=int2(round(hint.xy))*(forward?1:-1);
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
    if(level.w<2u&&any(best!=0)&&trust>=0.55&&score>1.0) {
        float l=cost(fine,fq,best+int2(-1,0),true,forward);
        float r=cost(fine,fq,best+int2(1,0),true,forward);
        float u=cost(fine,fq,best+int2(0,-1),true,forward);
        float d=cost(fine,fq,best+int2(0,1),true,forward);
        refined+=float2(subpixel_offset(l,score,r),subpixel_offset(u,score,d));
    }
    return float4(refined*4.0,trust,0);
}
[numthreads(8,8,1)]
void Match(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    int2 p=min(int2(id.xy)*16+8,int2(dims.xy)-1);
    float4 forward=match_tile(p,true);
    float4 backward=match_tile(p,false);
    Flow[id.xy]=float4(forward.xy,backward.xy);
    ConfidenceOut[id.xy]=float4(forward.z,backward.z,forward.w,backward.w);
}
void compare_exchange(inout float4 a,inout float4 b) {
    float4 lo=min(a,b),hi=max(a,b);a=lo;b=hi;
}
[numthreads(8,8,1)]
void Median(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.zw)) return;
    float4 v[9];
    float4 evidence=Confidence.Load(int3(id.xy,0));
    float2 trust=evidence.xy;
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
    if(evidence.z>0.5||(trust.x>0.8&&df>6.0&&support.x>=2)) filtered.xy=center.xy;
    else trust.x*=1.0-0.60*smoothstep(4.0,20.0,df);
    if(evidence.w>0.5||(trust.y>0.8&&db>6.0&&support.y>=2)) filtered.zw=center.zw;
    else trust.y*=1.0-0.60*smoothstep(4.0,20.0,db);
    Flow[id.xy]=filtered;
    ConfidenceOut[id.xy]=float4(trust,evidence.zw);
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
// Resolve ambiguous foreground/background boundaries using discrete motion
// hypotheses, rather than the bilinear average of two unrelated vectors.
// Only a strong symmetric color match with two independent context taps
// may replace the legacy warp. No additional full-frame textures or passes.
bool inside_image(float2 p) {
    return all(p>=0.0)&&all(p<=float2(dims.xy)-1.0);
}
// 0.2.0: a sparse 8x8 refinement grid. Motion is only proposed on a
// discontinuity or when the base flow is unreliable. Keep all 16x16 base
// vectors unchanged; expensive work is shared by the pixels in each subtile.
// Flags: 1=previous pair flow, 2=previous HUD, 4=detail enabled, 8=current HUD.
float detail_cost(float2 p,float2 d,float limit) {
    float2 a=p-d*0.5,b=p+d*0.5;
    if(!inside_image(a-2.0)||!inside_image(a+2.0)||
       !inside_image(b-2.0)||!inside_image(b+2.0)) return 1e6;
    float v=rgb_error(color_at(a,true),color_at(b,false));
    [branch] if(v>5.0*limit+0.00001)return limit;
    v+=rgb_error(color_at(a+float2(2,0),true),color_at(b+float2(2,0),false));
    v+=rgb_error(color_at(a+float2(-2,0),true),color_at(b+float2(-2,0),false));
    v+=rgb_error(color_at(a+float2(0,2),true),color_at(b+float2(0,2),false));
    v+=rgb_error(color_at(a+float2(0,-2),true),color_at(b+float2(0,-2),false));
    return v*0.2;
}
void detail_try(float2 p,float2 d,float trust,inout float best,inout float2 bestMotion,inout float evidence) {
    if(trust<0.55||dot(d,d)<4.0)return;
    // A repeated winning displacement cannot strictly improve its own score.
    if(best==0.0||all(d==bestMotion))return;
    float score=detail_cost(p,d,best);
    // Prefer current hypotheses over a tied historical one, and keep the
    // output strictly invalid until a moving match beats the zero-motion score.
    if(score<best){best=score;bestMotion=d;evidence=trust;}
}
[numthreads(8,8,1)]
void Detail(uint3 id:SV_DispatchThreadID) {
    uint2 detailSize=(dims.xy+7)/8;
    if(any(id.xy>=detailSize))return;
    Flow[id.xy]=0.0;
    if(SceneFlag.Load(int3(0,0,0))!=0)return;
    float2 p=min(float2(id.xy)*8.0+3.5,float2(dims.xy)-1.0);
    int2 base=int2(floor((p+0.5)/16.0-0.5)),hi=int2(dims.zw)-1;
    float4 m=motion_at(p);
    float2 conf=confidence_at(p);
    float4 cells[4];
    float divergence=0;
    [unroll] for(int k=0;k<4;++k) {
        int2 q=clamp(base+int2(k%2,k/2),int2(0,0),hi);
        cells[k]=Motion.Load(int3(q,0));
        float4 diff=abs(cells[k]-m);divergence=max(divergence,max(max(diff.x,diff.y),max(diff.z,diff.w)));
    }
    bool history=false;
    [branch] if((level.x&1u)!=0u)history=PriorScene.Load(int3(0,0,0))==0;
    // Skip coherent, confident camera/background tiles. Historical candidates
    // are only useful in the same difficult areas and must match CURRENT pixels.
    if(divergence<2.0&&min(conf.x,conf.y)>=0.65)return;
    float still=detail_cost(p,0.0,1e6);
    if(still<0.035||still>=1e5)return;
    float best=min(0.060,still-0.025),evidence=0;float2 winner=0.0;
    [unroll] for(int k=0;k<4;++k) {
        int2 q=clamp(base+int2(k%2,k/2),int2(0,0),hi);
        float2 trust=Confidence.Load(int3(q,0)).xy;
        detail_try(p,cells[k].xy,trust.x,best,winner,evidence);
        if(any(abs(cells[k].xy+cells[k].zw)>0.5)||trust.y>trust.x+0.1)
            detail_try(p,-cells[k].zw,trust.y,best,winner,evidence);
    }
    [branch] if(history) {
        // Previous pair ends at A; its backward displacement is defined in
        // that frame. Reproject to the estimated A position, then invert it.
        float2 a=p-m.xy*0.5;
        int2 q=clamp(int2(floor((a+0.5)/16.0)),int2(0,0),hi);
        float4 prior=PriorMotion.Load(int3(q,0));
        float2 trust=PriorConfidence.Load(int3(q,0)).xy;
        detail_try(p,-prior.zw,trust.y,best,winner,evidence);
    }
    if(evidence==0.0)return;
    // Bounded quarter-pixel local refinement, Quality only. No more than
    // four additional candidates; choose strictly lower photometric error.
    [branch] if(level.w==0u&&best>0.001) {
        float2 origin=winner;float priorEvidence=evidence;
        [unroll] for(int k=0;k<4;++k) {
            float2 offset=k==0?float2(-0.25,0):k==1?float2(0.25,0):k==2?float2(0,-0.25):float2(0,0.25);
            detail_try(p,origin+offset,priorEvidence,best,winner,evidence);
        }
    }
    Flow[id.xy]=float4(winner,evidence,best);
}
// Four 4-bit ages in one R32_UINT texel. One lane owns all four pixels;
// no UAV atomics, no full-resolution CPU memory, no stale mask after cuts.
[numthreads(8,8,1)]
void HudAge(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=(dims.xy+1)/2))return;
    uint packed=0;
    if(SceneFlag.Load(int3(0,0,0))==0) {
        uint old=0;
        if((level.x&2u)!=0u)old=HudHistory.Load(int3(id.xy,0));
        [unroll] for(uint k=0;k<4;++k) {
            uint2 p=id.xy*2+uint2(k%2,k/2);
            if(all(p<dims.xy)) {
                float3 delta=abs(A.Load(int3(p,0)).rgb-B.Load(int3(p,0)).rgb);
                uint age=max(delta.r,max(delta.g,delta.b))<=0.004?min(15u,((old>>(4*k))&15u)+1u):0u;
                packed|=age<<(4*k);
            }
        }
    }
    SceneOut[id.xy]=packed;
}
void try_boundary_motion(float2 p,float2 d,float trust,inout float best,inout float3 result) {
    if(trust<0.55||dot(d,d)<4.0) return;
    float2 pa=p-d*0.5,pb=p+d*0.5;
    // Skip edge-clamped hypotheses; matching clamped borders is not evidence.
    if(!inside_image(pa-1.0)||!inside_image(pa+1.0)||
       !inside_image(pb-1.0)||!inside_image(pb+1.0)) return;
    float3 a=color_at(pa,true),b=color_at(pb,false);
    float center=rgb_error(a,b);
    if(center>0.018||center>=best) return;
    float firstError=rgb_error(color_at(pa+float2(1,-1),true),color_at(pb+float2(1,-1),false));
    [branch] if(firstError>0.07001)return; // mean context cannot pass 0.035
    float context=(firstError+
                   rgb_error(color_at(pa+float2(-1,1),true),color_at(pb+float2(-1,1),false)))*0.5;
    if(context>0.035) return;
    float score=center+0.5*context+0.004*(1.0-trust);
    if(score<best){best=score;result=(a+b)*0.5;}
}
bool boundary_resolve(float2 p,float4 m,float3 a,float3 b,float baselineError,out float3 result) {
    result=b;
    // Preserve static pixels and avoid extra work when the ordinary warp
    // already agrees. Only Quality/Balanced enable this optional quality path.
    if(level.w>=2u||baselineError<0.075||rgb_error(a,b)<0.012) return false;
    float2 cell=(p+0.5)/16.0-0.5;
    int2 base=int2(floor(cell));
    int2 hi=int2(dims.zw)-1;
    float4 h0=Motion.Load(int3(clamp(base,int2(0,0),hi),0));
    float4 h1=Motion.Load(int3(clamp(base+int2(1,0),int2(0,0),hi),0));
    float4 h2=Motion.Load(int3(clamp(base+int2(0,1),int2(0,0),hi),0));
    float4 h3=Motion.Load(int3(clamp(base+int2(1,1),int2(0,0),hi),0));
    // Coherent camera motion does not need the additional search.
    float4 spread=max(max(abs(h0-m),abs(h1-m)),max(abs(h2-m),abs(h3-m)));
    bool discontinuous=max(max(spread.x,spread.y),max(spread.z,spread.w))>=2.0;
    float best=min(0.028,baselineError*0.35);
    float initial=best;
    [branch] if(discontinuous) { [unroll] for(int k=0;k<4;++k) {
        int2 q=clamp(base+int2(k%2,k/2),int2(0,0),hi);
        float4 h=k==0?h0:k==1?h1:k==2?h2:h3;
        float2 trust=Confidence.Load(int3(q,0)).xy;
        try_boundary_motion(p,h.xy,trust.x,best,result);
        // A non-reciprocal backward vector may describe the other surface.
        if(any(abs(h.xy+h.zw)>0.5)||trust.y>trust.x+0.1)
            try_boundary_motion(p,-h.zw,trust.y,best,result);
    }}
    // Existing accepted predictions win ties; refine only an unresolved pixel.
    [branch] if(best==initial&&(level.x&4u)!=0u) {
        float4 detail=DetailMotion.Load(int3(int2(p)/8,0));
        try_boundary_motion(p,detail.xy,detail.z,best,result);
    }
    return best<initial;
}
[numthreads(8,8,1)]
void Warp(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=dims.xy)) return;
    float2 p=float2(id.xy);
    [branch] if(SceneFlag.Load(int3(0,0,0))!=0) {
        Image[id.xy]=float4(color_at(p,false),1);return;
    }
    float4 m=motion_at(p);
    [branch] if(level.y!=0u) {
        float2 trust=confidence_at(p);
        float3 visual=float3(saturate(0.5+m.x/64.0),saturate(0.5+m.y/64.0),saturate(min(trust.x,trust.y)));
        Image[id.xy]=float4(lerp(color_at(p,false),visual,0.60),1);return;
    }
    // Exactly zero motion is a common case in UI, menus, and static scenery.
    // It reduces the existing warp formula to two color samples.
    [branch] if(all(m==0.0)) {
        float3 a=color_at(p,true),b=color_at(p,false);
        // A revalidated prior can explain motion even on a flat zero grid.
        [branch] if(level.w<2u&&(level.x&4u)!=0u&&rgb_error(a,b)>=0.075) {
            float4 detail=DetailMotion.Load(int3(id.xy/8,0));
            float best=min(0.028,rgb_error(a,b)*0.35),initial=best;
            float3 result=b;
            try_boundary_motion(p,detail.xy,detail.z,best,result);
            if(best<initial){Image[id.xy]=float4(saturate(result),1);return;}
        }
        float diff=length(a-b);
        float2 trust=confidence_at(p);
        Image[id.xy]=float4(saturate(diff<0.015||diff>0.55||max(trust.x,trust.y)<0.35?b:lerp(a,b,0.5)),1);
        return;
    }
    // A thin static HUD glyph may be smaller than a 16-pixel motion tile.
    // Preserve pixels that are unchanged in both endpoints AND lie on a
    // sharp edge. This is a conservative screen-space heuristic, not HUD
    // detection; only nonzero-flow pixels enter this path.
    float3 originalA=A.Load(int3(id.xy,0)).rgb,originalB=B.Load(int3(id.xy,0)).rgb;
    float3 stationary=abs(originalA-originalB);
    [branch] if(max(stationary.r,max(stationary.g,stationary.b))<=0.004) {
        [branch] if((level.x&8u)!=0u) {
            uint packed=HudHistory.Load(int3(id.xy/2,0));
            uint shift=4*((id.y%2)*2+id.x%2);
            if(((packed>>shift)&15u)>=7u){Image[id.xy]=float4(originalB,1);return;}
        }
        int2 q=clamp(int2(id.xy)+int2(1,1),int2(0,0),int2(dims.xy)-1);
        float3 edge=abs(originalB-B.Load(int3(q,0)).rgb);
        if(max(edge.r,max(edge.g,edge.b))<=0.12) {
            q=clamp(int2(id.xy)-int2(1,1),int2(0,0),int2(dims.xy)-1);
            edge=max(edge,abs(originalB-B.Load(int3(q,0)).rgb));
        }
        [branch] if(max(edge.r,max(edge.g,edge.b))>0.12) {
            Image[id.xy]=float4(originalB,1);return;
        }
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
    // The original fallback remains intact when no strongly validated
    // discrete vector explains both endpoints.
    float3 recovered;
    [branch] if(level.w<2u&&rgb_error(a,c)>=0.075) {
        if(boundary_resolve(p,m,originalA,originalB,rgb_error(a,c),recovered)) {
            Image[id.xy]=float4(saturate(recovered),1);return;
        }
    }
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
        if(length(originalA-originalB)<0.015) outColor=originalB;
    }
    Image[id.xy]=float4(saturate(outColor),1);
}
