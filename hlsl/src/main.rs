#![cfg_attr(not(debug_assertions),windows_subsystem="windows")]
mod logging;
mod pacing;
mod budget;
mod profiles;
mod timing;
use pacing::{SourceLimiter,SourceClock,retry_delay,slot_action,SlotAction,real_due};
use budget::{Admission,BudgetController,Profile,Tier};
use eframe::egui;
use std::{ffi::{c_void,c_char},sync::{Arc,Mutex,atomic::{AtomicBool,Ordering}},thread,time::{Duration,Instant}};
use windows::core::Interface;
use windows_capture::{
    capture::{Context,GraphicsCaptureApiHandler},frame::Frame,graphics_capture_api::InternalCaptureControl,
    settings::{ColorFormat,CursorCaptureSettings,DirtyRegionSettings,DrawBorderSettings,MinimumUpdateIntervalSettings,SecondaryWindowSettings,Settings},
    window::Window,
};
type Ptr=*mut c_void;
type Destroy=unsafe extern "C" fn(Ptr);
struct Api{
    _lib:libloading::Library,
    active:unsafe extern "C" fn(usize,u32)->i32,
    producer_create:unsafe extern "C" fn()->Ptr,
    producer_destroy:Destroy,
    producer_push:unsafe extern "C" fn(Ptr,Ptr,Ptr,u32,u32,*mut f64)->Ptr,
    frame_release:Destroy,
    engine_create:unsafe extern "C" fn(Ptr,usize,u32,u32,*mut c_char,i32)->Ptr,
    engine_submit:unsafe extern "C" fn(Ptr,Ptr,u32)->i32,
    engine_compatible:unsafe extern "C" fn(Ptr,Ptr)->i32,
    engine_poll:unsafe extern "C" fn(Ptr)->i32,
    engine_draw_mid:unsafe extern "C" fn(Ptr,u64,*mut f64)->i32,
    engine_draw_real:unsafe extern "C" fn(Ptr,Ptr,u64,*mut f64)->i32,
    engine_clear_pair:Destroy,
    wake_create:unsafe extern "C" fn()->Ptr,
    wake_signal:Destroy,
    wake_wait:unsafe extern "C" fn(Ptr,u32),
    wake_destroy:Destroy,
    engine_advance:Destroy,engine_reset:Destroy,engine_destroy:Destroy,
    engine_metrics:unsafe extern "C" fn(Ptr,*mut f64,*mut u64,*mut u32),
}
impl Api{
    fn load()->Result<Arc<Self>,String>{
        let exe=std::env::current_exe().map_err(|e|e.to_string())?;
        let path=exe.parent().ok_or("EXE directory missing")?.join("larpfg_hlsl.dll");
        let lib=unsafe{libloading::Library::new(path)}.map_err(|e|e.to_string())?;
        unsafe{
            macro_rules! symbol{($n:literal)=>{*lib.get(concat!($n,"\0").as_bytes()).map_err(|e|e.to_string())?}}
            Ok(Arc::new(Self{
                active:symbol!("lf_active"),producer_create:symbol!("lf_producer_create"),
                producer_destroy:symbol!("lf_producer_destroy"),producer_push:symbol!("lf_producer_push"),frame_release:symbol!("lf_frame_release"),
                engine_create:symbol!("lf_engine_create"),engine_submit:symbol!("lf_engine_submit_v023"),engine_compatible:symbol!("lf_engine_compatible"),engine_poll:symbol!("lf_engine_poll"),
                engine_draw_mid:symbol!("lf_engine_draw_mid"),engine_draw_real:symbol!("lf_engine_draw_real"),
                engine_clear_pair:symbol!("lf_engine_clear_pair"),
                wake_create:symbol!("lf_wake_create"),wake_signal:symbol!("lf_wake_signal"),
                wake_wait:symbol!("lf_wake_wait"),wake_destroy:symbol!("lf_wake_destroy"),
                engine_advance:symbol!("lf_engine_advance"),engine_reset:symbol!("lf_engine_reset"),
                engine_destroy:symbol!("lf_engine_destroy"),engine_metrics:symbol!("lf_engine_metrics_v022"),_lib:lib,
            }))
        }
    }
}
struct GpuFrame{handle:usize,api:Arc<Api>,source_ticks:Option<i64>,serial:u64,arrival:Instant,size:[u32;2]}
impl GpuFrame{fn ptr(&self)->Ptr{self.handle as Ptr}}
impl Drop for GpuFrame{fn drop(&mut self){unsafe{(self.api.frame_release)(self.ptr())}}}
struct Engine{handle:Ptr,api:Arc<Api>}
impl Engine{
    fn new(frame:&GpuFrame,s:&Shared)->Result<Self,String>{
        let mut info=[0u8;512];
        let handle=unsafe{(s.api.engine_create)(frame.ptr(),s.hwnd,s.pid,(s.mode==Mode::X2) as u32,info.as_mut_ptr().cast(),info.len() as i32)};
        let len=info.iter().position(|&b|b==0).unwrap_or(info.len());
        let name=String::from_utf8_lossy(&info[..len]).to_string();
        if handle.is_null(){return Err(name);}
        logging::write(&format!("engine: {name}"));
        s.update(|st|st.adapter=name);
        Ok(Self{handle,api:s.api.clone()})
    }
    fn poll(&self)->i32{unsafe{(self.api.engine_poll)(self.handle)}}
    fn reset(&self){unsafe{(self.api.engine_reset)(self.handle)}}
    fn advance(&self){unsafe{(self.api.engine_advance)(self.handle)}}
    fn submit(&self,f:&GpuFrame,tier:Tier,debug:bool)->i32{unsafe{(self.api.engine_submit)(self.handle,f.ptr(),tier as u32|((debug as u32)<<8))}}
    fn compatible(&self,f:&GpuFrame)->bool{unsafe{(self.api.engine_compatible)(self.handle,f.ptr())!=0}}
    fn clear_pair(&self){unsafe{(self.api.engine_clear_pair)(self.handle)}}
    fn draw_mid(&self,token:u64,ms:&mut f64)->i32{unsafe{(self.api.engine_draw_mid)(self.handle,token,ms)}}
    fn draw_real(&self,f:&GpuFrame,token:u64,ms:&mut f64)->i32{unsafe{(self.api.engine_draw_real)(self.handle,f.ptr(),token,ms)}}
    fn metrics(&self)->timing::ComputeSample{
        let mut sample=timing::ComputeSample{id:0,tier:u32::MAX,ms:[-1.;7]};
        unsafe{(self.api.engine_metrics)(self.handle,sample.ms.as_mut_ptr(),&mut sample.id,&mut sample.tier)};
        sample
    }

}
impl Drop for Engine{fn drop(&mut self){unsafe{(self.api.engine_destroy)(self.handle)}}}
#[derive(Clone,Copy,Debug,Default,PartialEq,Eq)]
enum Mode {#[default] X2, RealOnly, CaptureOnly}
impl Mode {
    fn name(self)->&'static str {match self{Self::X2=>"x2",Self::RealOnly=>"real_only",Self::CaptureOnly=>"capture_only"}}
    fn code(self)->u8{match self{Self::X2=>0,Self::RealOnly=>1,Self::CaptureOnly=>2}}
    fn from_code(i:u8)->Self{match i{1=>Self::RealOnly,2=>Self::CaptureOnly,_=>Self::X2}}
}
struct Wake {handle:usize,api:Arc<Api>}
impl Wake {
    fn new(api:Arc<Api>)->Result<Self,String>{
        let handle=unsafe{(api.wake_create)()} as usize;
        if handle==0 {return Err("Scheduler wake creation failed".into());}
        Ok(Self{handle,api})
    }
    fn signal(&self){unsafe{(self.api.wake_signal)(self.handle as Ptr)}}
    fn wait(&self,d:Duration){unsafe{(self.api.wake_wait)(self.handle as Ptr,d.as_micros().clamp(1,20_000) as u32)}}
}
impl Drop for Wake{fn drop(&mut self){unsafe{(self.api.wake_destroy)(self.handle as Ptr)}}}
#[derive(Default)]
struct Slots{
    real:u64,mid:u64,submitted:u64,probes:u64,no_slot:u64,expired:u64,
    pending_reseeds:u64,superseded:u64,stale_captures:u64,
}
impl Slots{
    fn describe(&self)->String{
        format!("real_slots={} mid_slots={} mid_dispatches={} probe_dispatches={} output_slot_busy={} mid_expired_after_dispatch={} pending_reseeds={} superseded_before_dispatch={} stale_captures={}",
            self.real,self.mid,self.submitted,self.probes,self.no_slot,self.expired,
            self.pending_reseeds,self.superseded,self.stale_captures)
    }
}
struct Stats{
    slots:Slots,estimate:f64,
    stages:String,adapter:String,real_age:f64,mid_age:f64,status:String,captured:u64,accepted:u64,limited:u64,overwritten:u64,capture_drops:u64,
    mid_skips:u64,real_skips:u64,gpu_busy:u64,mid_gpu_wait:u64,present_busy:u64,real:u64,mid:u64,
    capture_cpu:f64,capture_max:f64,capture_gpu:f64,flow_gpu:f64,warp_gpu:f64,
    present_gpu:f64,present_host:f64,present_max:f64,frame_age:f64,gap_max:f64,
    real_fps:f64,mid_fps:f64,capture_fps:f64,accepted_fps:f64,active:bool,
    age_samples:timing::Samples,gap_samples:timing::Samples,age_p:[f64;3],gap_p:[f64;3],
    tier:Tier,budget_ms:f64,budget_skips:u64,deadline_skips:u64,tier_switches:u64,engine_rebuilds:u64,timing_fresh:bool,
}
impl Default for Stats{
    fn default()->Self{Self{slots:Slots::default(),estimate:-1.,stages:String::new(),adapter:String::new(),real_age:-1.,mid_age:-1.,status:"Starting WGC...".into(),captured:0,accepted:0,limited:0,overwritten:0,capture_drops:0,
        mid_skips:0,real_skips:0,gpu_busy:0,mid_gpu_wait:0,present_busy:0,real:0,mid:0,
        capture_cpu:-1.0,capture_max:0.0,capture_gpu:-1.0,flow_gpu:-1.0,warp_gpu:-1.0,
        present_gpu:-1.0,present_host:-1.0,present_max:0.0,frame_age:-1.0,gap_max:0.0,
        real_fps:0.0,mid_fps:0.0,capture_fps:0.0,accepted_fps:0.0,active:false,
        age_samples:Default::default(),gap_samples:Default::default(),age_p:[-1.;3],gap_p:[-1.;3],
        tier:Tier::Balanced,budget_ms:0.0,budget_skips:0,deadline_skips:0,tier_switches:0,engine_rebuilds:0,timing_fresh:false}}
}
struct Shared{api:Arc<Api>,hwnd:usize,pid:u32,interval:Duration,mode:Mode,profile:Profile,debug:bool,wake:Wake,stop:AtomicBool,latest:Mutex<Option<GpuFrame>>,stats:Mutex<Stats>}
impl Shared{
    fn status(&self,text:String){if let Ok(mut s)=self.stats.lock(){s.status=text;}}
    fn update(&self,f:impl FnOnce(&mut Stats)){if let Ok(mut s)=self.stats.lock(){f(&mut s);}}
    fn stopped(&self)->bool{self.stop.load(Ordering::Acquire)}
    fn request_stop(&self){self.stop.store(true,Ordering::Release);self.wake.signal();}
    fn clear(&self){if let Ok(mut l)=self.latest.lock(){*l=None;}}
}
struct Handler{s:Arc<Shared>,producer:usize,limiter:SourceLimiter,serial:u64}
impl GraphicsCaptureApiHandler for Handler{
    type Flags=Arc<Shared>;type Error=String;
    fn new(ctx:Context<Self::Flags>)->Result<Self,String>{
        let p=unsafe{(ctx.flags.api.producer_create)()} as usize;
        if p==0{return Err("GPU producer allocation failed".into());}
        let limiter=SourceLimiter::new(ctx.flags.interval);
        Ok(Self{s:ctx.flags,producer:p,limiter,serial:0})
    }
    fn on_frame_arrived(&mut self,frame:&mut Frame<'_>,_:InternalCaptureControl)->Result<(),String>{
        let now=Instant::now();
        self.s.update(|s|s.captured+=1);
        if self.s.stopped(){return Ok(());}
        if unsafe{(self.s.api.active)(self.s.hwnd,self.s.pid)}==0{self.serial+=1;self.limiter.reset();return Ok(());}
        if !self.limiter.accept(now){self.s.update(|s|s.limited+=1);return Ok(());}
        self.serial+=1;
        let size=[frame.width(),frame.height()];
        let mut ms=-1.0;
        let raw=unsafe{(self.s.api.producer_push)(self.producer as Ptr,frame.as_raw_texture().as_raw(),frame.device_context().as_raw(),size[0],size[1],&mut ms)};
        let host=now.elapsed().as_secs_f64()*1000.0;
        if raw.is_null(){self.s.update(|s|{s.capture_drops+=1;s.capture_max=s.capture_max.max(host);});return Ok(());}
        let owned=GpuFrame{source_ticks:frame.timestamp().ok().map(|t|t.Duration),serial:self.serial,handle:raw as usize,api:self.s.api.clone(),arrival:now,size};
        let overwritten=self.s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.replace(owned).is_some();
        self.s.update(|s|{s.accepted+=1;s.overwritten+=overwritten as u64;s.capture_cpu=host;s.capture_max=s.capture_max.max(host);s.capture_gpu=ms;});
        self.s.wake.signal();
        Ok(())
    }
}
impl Drop for Handler{fn drop(&mut self){unsafe{(self.s.api.producer_destroy)(self.producer as Ptr)}}}
fn sample_latest(s:&Shared)->Option<GpuFrame>{s.latest.lock().ok()?.take()}

// One pending real frame with at most one earlier midpoint, no backlog.
struct Pending{tier:Tier,frame:GpuFrame,mid:bool,due:Instant,mid_deadline:Instant,expire:Instant,mid_token:u64,real_token:u64}
fn discard_pending(s:&Shared,e:&Engine,pending:&mut Option<Pending>){
    if let Some(p)=pending.take(){
        if p.mid{e.advance();}
        s.update(|st|{st.mid_skips+=p.mid as u64;st.real_skips+=1;});
    }
}
fn note_draw(s:&Shared,rc:i32,is_mid:bool,host:f64,gpu:f64,arrival:Instant,last:&mut Option<Instant>){
    let now=Instant::now();
    let gap=last.map_or(0.0,|t|now.saturating_duration_since(t).as_secs_f64()*1000.0);
    s.update(|st|{
        st.present_host=host;st.present_max=st.present_max.max(host);
        if rc==3{st.present_busy+=1;}else if rc==4{st.mid_gpu_wait+=1;}
        if rc==1{
            if is_mid{st.mid+=1;}else{st.real+=1;}
            if gpu>=0.0{st.present_gpu=gpu;}
            st.gap_max=st.gap_max.max(gap);
            st.frame_age=now.saturating_duration_since(arrival).as_secs_f64()*1000.0;
            if is_mid{st.mid_age=st.frame_age;}else{st.real_age=st.frame_age;}
            st.age_samples.push(st.frame_age);if last.is_some(){st.gap_samples.push(gap);}
            st.active=true;
            st.status=if s.mode==Mode::X2{if s.debug{"Motion diagnostic / midpoint slots".into()}else{"X2 / real fallback".into()}}else{"Real-only overlay".into()};
        }
    });
    if rc==1{*last=Some(now);}
}
// A single nonblocking presentation attempt per loop. Never sleep inside a pair.
fn service_pending(s:&Shared,e:&Engine,pending:&mut Option<Pending>,last:&mut Option<Instant>,budget:&mut BudgetController)->Result<(),String>{
    let Some(p)=pending.as_mut() else{return Ok(());};
    let now=Instant::now();
    match slot_action(now,p.mid,p.due,p.mid_deadline,p.expire){
        SlotAction::Drop=>{
            if p.mid{
                budget.outcome(p.tier,false);
                s.update(|st|{st.slots.expired+=1;st.deadline_skips+=1;});
            }
            discard_pending(s,e,pending);return Ok(());
        }
        SlotAction::SkipMid=>{
            budget.outcome(p.tier,false);
            e.advance();p.mid=false;p.due=now;
            s.update(|st|{st.mid_skips+=1;st.deadline_skips+=1;st.slots.expired+=1;});
        }
        SlotAction::Wait=>return Ok(()),
        SlotAction::Mid|SlotAction::Real=>{}
    }
    if p.mid{
        if s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some(){return Ok(());}
        let start=Instant::now();let mut gpu=-1.0;
        let rc=e.draw_mid(p.mid_token,&mut gpu);
        note_draw(s,rc,true,start.elapsed().as_secs_f64()*1000.0,gpu,p.frame.arrival,last);
        match rc{
            1=>{budget.outcome(p.tier,true);e.advance();p.mid=false;},
            3|4=>{},
            0=>{e.advance();p.mid=false;p.due=now;s.update(|st|{st.mid_skips+=1;st.active=false;});},
            _=>return Err(format!("Midpoint Present failed: {rc}")),
        }
        return Ok(());
    }
    if now<p.due{return Ok(());}
    let start=Instant::now();let mut gpu=-1.0;
    let rc=e.draw_real(&p.frame,p.real_token,&mut gpu);
    note_draw(s,rc,false,start.elapsed().as_secs_f64()*1000.0,gpu,p.frame.arrival,last);
    match rc{
        1=>{*pending=None;},
        3=>{},
        0=>{s.update(|st|{st.active=false;st.real_skips+=1;});*pending=None;},
        _=>return Err(format!("Real Present failed: {rc}")),
    }
    Ok(())
}
fn output(s:&Shared,control_finished:impl Fn()->bool)->Result<(),String>{
    let mut engine:Option<Engine>=None;
    let mut size=[0,0];
    let mut clock=SourceClock::new(s.interval);
    let mut budget=BudgetController::new(s.profile);
    let mut last_serial=0;
    s.update(|st|st.tier=budget.tier());
    let mut pending:Option<Pending>=None;
    let mut next_present_token=0u64;
    let mut last_present:Option<Instant>=None;
    let mut log_at=Instant::now();let mut counts=[0u64;5];
    let mut next_poll=Instant::now();
    while !s.stopped(){
        if control_finished(){return Err("WGC stopped unexpectedly".into());}
        let now=Instant::now();
        if log_at.elapsed()>=Duration::from_secs(1){
            let elapsed=log_at.elapsed().as_secs_f64();
            if let Some(e)=&engine {if s.mode==Mode::X2{
                let sample=e.metrics();
                let [a,b]=sample.totals();
                budget.sample(sample.id,sample.tier,[a,b]);
                s.update(|st|{st.flow_gpu=a;st.warp_gpu=b;st.stages=sample.describe();});
            }}
            // Snapshot counters under lock, then nonblocking enqueue to the log worker.
            let line=if let Ok(mut st)=s.stats.lock(){
                st.capture_fps=(st.captured-counts[0]) as f64/elapsed;
                st.accepted_fps=(st.accepted-counts[1]) as f64/elapsed;
                st.real_fps=(st.real-counts[2]) as f64/elapsed;
                st.mid_fps=(st.mid-counts[3]) as f64/elapsed;
                let missed=st.mid_skips-counts[4];
                let completed=st.mid-counts[3]+missed;
                let sampled_tier=budget.tier();
                let fresh=budget.fresh();
                if s.mode==Mode::X2{budget.observe(clock.half(),completed,missed);}
                st.tier_switches=budget.switches;st.estimate=if budget.estimate()>0.0{budget.estimate()}else{-1.0};
                st.tier=budget.tier();st.budget_ms=BudgetController::available_ms(clock.half());
                st.timing_fresh=fresh&&sampled_tier==st.tier;
                counts=[st.captured,st.accepted,st.real,st.mid,st.mid_skips];
                st.age_p=st.age_samples.percentiles();st.gap_p=st.gap_samples.percentiles();
                let line=format!("mode={} capture_fps={:.1} accepted_fps={:.1} real_present_fps={:.1} mid_present_fps={:.1} mid_presents_incl_duplicates={} real_age_ms={:.2} mid_age_ms={:.2} estimate_ms={:.3} {} captured_gpu={} limited={} capture_drops={} overwritten={} mid_skips={} real_skips={} gpu_busy={} mid_gpu_wait={} present_busy={} capture_host_ms={:.2} capture_peak_ms={:.2} capture_gpu_ms={:.2} census_flow_gpu_ms={:.2} median_warp_gpu_ms={:.2} present_copy_gpu_ms={:.2} present_host_ms={:.2} present_peak_ms={:.2} frame_age_ms={:.2} max_present_gap_ms={:.2} profile={} tier={} gpu_budget_ms={:.2} budget_skips={} deadline_skips={} tier_switches={} engine_rebuilds={} timing_fresh={} age_p50_ms={:.2} age_p95_ms={:.2} age_p99_ms={:.2} gap_p95_ms={:.2} {} debug={} active={} status={}",
                    s.mode.name(),st.capture_fps,st.accepted_fps,st.real_fps,st.mid_fps,st.mid,st.real_age,st.mid_age,st.estimate,st.slots.describe(),st.accepted,st.limited,st.capture_drops,st.overwritten,st.mid_skips,st.real_skips,st.gpu_busy,st.mid_gpu_wait,st.present_busy,
                    st.capture_cpu,st.capture_max,st.capture_gpu,st.flow_gpu,st.warp_gpu,st.present_gpu,st.present_host,st.present_max,st.frame_age,st.gap_max,s.profile.name(),st.tier.name(),st.budget_ms,st.budget_skips,st.deadline_skips,st.tier_switches,st.engine_rebuilds,st.timing_fresh,st.age_p[0],st.age_p[1],st.age_p[2],st.gap_p[1],st.stages,s.debug,st.active,st.status);
                st.capture_max=0.0;st.present_max=0.0;st.gap_max=0.0;
                Some(line)
            }else{None};
            if let Some(line)=line{logging::write(&line);}
            log_at=Instant::now();
        }
        if let Some(e)=&engine{
            if now>=next_poll{
                next_poll=now+Duration::from_millis(8);
                match e.poll(){
                    -1=>return Ok(()),x if x<0=>return Err("Overlay poll failed".into()),
                    0=>{discard_pending(s,e,&mut pending);e.reset();clock.reset();budget.reset_timing();last_present=None;s.clear();
                        s.update(|st|{st.active=false;st.age_samples.reset();st.gap_samples.reset();st.status="Waiting for target focus".into();});
                        s.wake.wait(Duration::from_millis(8));continue;}
                    _=>{}
                }
            }
            // Only a sustained outage hides the overlay, not a missing midpoint.
            if last_present.is_some_and(|t|t.elapsed()>clock.age_limit().max(Duration::from_millis(130))){
                discard_pending(s,e,&mut pending);e.reset();clock.reset();budget.reset_timing();last_present=None;
                s.update(|st|{st.active=false;st.age_samples.reset();st.gap_samples.reset();st.status="No fresh presents; game visible".into();});
            }
            // Never retry an obsolete midpoint when a newer capture is waiting.
            let newer=s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some();
            if !newer||pending.as_ref().is_some_and(|p|!p.mid){
                service_pending(s,e,&mut pending,&mut last_present,&mut budget)?;
            }
        }
        if let Some(frame)=sample_latest(s){
            if s.mode==Mode::CaptureOnly{
                s.update(|st|{st.active=false;st.status="Capture-only / no overlay or shaders".into();});
                // Consume the owned GPU frame; no pixel readback and no overlay.
                continue;
            }
            if frame.arrival.elapsed()>clock.age_limit(){s.update(|st|st.slots.stale_captures+=1);continue;}
            if engine.as_ref().is_none_or(|e|size!=frame.size||!e.compatible(&frame)){
                if let Some(e)=&engine{discard_pending(s,e,&mut pending);s.update(|st|{st.engine_rebuilds+=1;st.age_samples.reset();st.gap_samples.reset();});}
                drop(engine.take());clock.reset();budget.new_engine();last_present=None;size=frame.size;
                engine=Some(Engine::new(&frame,s)?);next_poll=Instant::now();
                if frame.arrival.elapsed()>clock.age_limit(){s.update(|st|st.slots.stale_captures+=1);continue;}
                match engine.as_ref().unwrap().poll(){-1=>return Ok(()),0=>continue,x if x<0=>return Err("Initial overlay poll failed".into()),_=>{}}
            }
            let e=engine.as_ref().unwrap();
            // A real frame that missed its slot is replaced by the newest one.
            let pressure=pending.is_some();
            if let Some(p)=&pending{if p.mid{budget.outcome(p.tier,false);}}
            discard_pending(s,e,&mut pending);
            let contiguous=clock.pair_allowed(frame.arrival,frame.source_ticks,frame.serial==last_serial+1,pressure);
            last_serial=frame.serial;
            let half=clock.half();
            let guard=BudgetController::guard(half);
            let tier=budget.tier();
            let mut mid=false;
            if s.mode==Mode::X2{
                let sample=e.metrics();
                budget.sample(sample.id,sample.tier,sample.totals());
                // Check after touching the shared context. A newer arrival or
                // an outstanding real slot takes priority over optional work.
                let newer=s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some();
                if !contiguous||newer{
                    if !pressure{budget.gap();}
                    s.update(|st|{
                        st.slots.real+=1;
                        st.slots.pending_reseeds+=pressure as u64;
                        st.slots.superseded+=newer as u64;
                    });
                }else{
                    let admission=budget.admit(frame.arrival.elapsed(),half);
                    let rc=match admission{
                        Admission::Allow|Admission::Probe=>e.submit(&frame,tier,s.debug),
                        Admission::Deadline|Admission::EstimatedOverload=>0,
                    };
                    if !matches!(rc,0|2|3|4){return Err(format!("GPU submit failed: {rc}"));}
                    mid=rc==2;
                    if !mid{budget.outcome(tier,false);}
                    s.update(|st|{
                        st.slots.real+=1;st.slots.mid+=1;
                        st.slots.submitted+=mid as u64;
                        st.slots.probes+=(mid&&admission==Admission::Probe) as u64;
                        st.mid_skips+=(!mid) as u64;
                        st.gpu_busy+=(rc==3) as u64;
                        st.slots.no_slot+=(rc==4) as u64;
                        st.deadline_skips+=(admission==Admission::Deadline) as u64;
                        st.budget_skips+=(admission==Admission::EstimatedOverload) as u64;
                    });
                }
                if !mid{
                    e.clear_pair();
                    if e.submit(&frame,tier,s.debug)!=1{return Err("GPU reseed failed".into());}
                }
            }else{s.update(|st|st.slots.real+=1);}
            // Keep the half-period phase only for a real midpoint pair.
            // No generated frame means no artificial extra wait for real.
            let due=real_due(frame.arrival,half,mid);
            let mid_deadline=if mid{due-guard}else{due};
            let expire=frame.arrival+clock.age_limit();
            let mid_token=next_present_token;
            let real_token=next_present_token.wrapping_add(1);
            next_present_token=next_present_token.wrapping_add(2);
            pending=Some(Pending{tier,frame,mid,due,mid_deadline,expire,mid_token,real_token});
            service_pending(s,e,&mut pending,&mut last_present,&mut budget)?;
        }
        let wait=match &pending{
            Some(p) if p.mid=>retry_delay(p.mid_deadline,Instant::now()).min(Duration::from_micros(500)),
            Some(p) if p.due<=Instant::now()=>Duration::from_micros(500),
            Some(p)=>retry_delay(p.due,Instant::now()),
            None=>Duration::from_millis(8),
        };
        s.wake.wait(wait);
    }
    Ok(())
}
fn run(target:Window,s:Arc<Shared>)->Result<(),String>{
    let settings=Settings::new(target,CursorCaptureSettings::WithoutCursor,DrawBorderSettings::Default,SecondaryWindowSettings::Default,
        MinimumUpdateIntervalSettings::Default,DirtyRegionSettings::Default,ColorFormat::Rgba8,s.clone());
    let control=Handler::start_free_threaded(settings).map_err(|e|e.to_string())?;
    let result=output(&s,||control.is_finished());
    let capture=if control.is_finished(){control.wait()}else{control.stop()}.map_err(|e|e.to_string());
    result.and(capture)
}
#[derive(Clone)]
struct Target{window:Window,pid:u32,title:String,profile_key:Option<String>}
#[derive(Default)]
struct App{targets:Vec<Target>,selected:Option<usize>,fps:u32,mode:Mode,profile:Profile,debug:bool,profiles:profiles::Profiles,session:Option<(Arc<Shared>,thread::JoinHandle<()>)>,status:String}
impl App{
    fn refresh(&mut self){
        self.targets.clear();self.selected=None;
        match Window::enumerate(){
            Ok(windows)=>{for window in windows{
                let Ok(pid)=window.process_id() else{continue};if pid==std::process::id(){continue;}
                let Ok(title)=window.title() else{continue};if title.trim().is_empty(){continue;}
                self.targets.push(Target{window,pid,title,profile_key:profiles::executable_key(pid)});
            }self.targets.sort_by(|a,b|a.title.cmp(&b.title));self.status=format!("{} windows",self.targets.len());}
            Err(e)=>self.status=e.to_string(),
        }
    }
    fn load_selected_profile(&mut self){
        if let Some(v)=self.selected.and_then(|i|self.targets.get(i)).and_then(|t|t.profile_key.as_ref()).and_then(|k|self.profiles.get(k)){
            self.fps=v.fps;self.mode=Mode::from_code(v.mode);self.profile=v.profile;
            self.status="Loaded saved executable profile".into();
        }
    }
    fn save_selected_profile(&mut self){
        let Some(key)=self.selected.and_then(|i|self.targets.get(i)).and_then(|t|t.profile_key.clone())else{
            self.status="Executable metadata unavailable; profile not saved".into();return;
        };
        let v=profiles::Saved{fps:self.fps,mode:self.mode.code(),profile:self.profile};
        self.status=match self.profiles.save(&key,v){Ok(())=>"Saved game profile locally".into(),Err(e)=>format!("Profile save failed: {e}")};
    }
    fn start(&mut self){
        let Some(t)=self.selected.and_then(|i|self.targets.get(i)).cloned()else{return;};
        let api=match Api::load(){Ok(a)=>a,Err(e)=>{self.status=e;return;}};
        let wake=match Wake::new(api.clone()){Ok(w)=>w,Err(e)=>{self.status=e;return;}};
        let s=Arc::new(Shared{api,hwnd:t.window.as_raw_hwnd() as usize,pid:t.pid,interval:Duration::from_secs_f64(1.0/self.fps.max(1) as f64),
            mode:self.mode,profile:self.profile,debug:self.debug,wake,stop:AtomicBool::new(false),latest:Mutex::new(None),stats:Mutex::new(Stats::default())});
        let state=s.clone();
        logging::write(&format!("start HLSL 0.2.3 source_cap={} mode={} profile={} GPU_ONLY=1",self.fps,self.mode.name(),self.profile.name()));
        match thread::Builder::new().name("hlsl-output".into()).spawn(move||{
            let result=run(t.window,state.clone());
            let status=match result{Ok(())=>"Stopped".into(),Err(e)=>format!("Error: {e}")};
            logging::write(&status);state.status(status);state.request_stop();state.update(|st|st.active=false);
            // Capture/output has ended; a bounded diagnostic drain is safe here.
            logging::flush_on_stop();
        }){
            Ok(h)=>self.session=Some((s,h)),Err(e)=>self.status=e.to_string(),
        }
    }
}
impl eframe::App for App{
    fn update(&mut self,ctx:&egui::Context,_:&mut eframe::Frame){
        if self.fps==0{self.fps=60;}
        if self.session.as_ref().is_some_and(|(_,h)|h.is_finished()){
            if let Some((s,h))=self.session.take(){let _=h.join();if let Ok(st)=s.stats.lock(){self.status=st.status.clone();}}
        }
        egui::CentralPanel::default().show(ctx,|ui|{
            egui::ScrollArea::vertical().show(ui,|ui|{
            ui.heading("LarpFG HLSL / 0.2.3 ALPHA");
            ui.small("Adaptive Compute & GPU Benchmark Update");
            ui.label("Independent GPU-only engine. No RIFE / Vulkan / models.");
            ui.label("Borderless game. Ctrl+Shift+F11 stops overlay modes; use Stop for capture-only.");
            ui.add_enabled_ui(self.session.is_none(),|ui|{
                if ui.button("Refresh windows").clicked(){self.refresh();}
                let old_selection=self.selected;
                let selected=self.selected.and_then(|i|self.targets.get(i)).map_or("Select window",|t|t.title.as_str());
                egui::ComboBox::from_id_salt("target").selected_text(selected).width(380.0).show_ui(ui,|ui|{
                    for(i,t)in self.targets.iter().enumerate(){ui.selectable_value(&mut self.selected,Some(i),&t.title);}
                });
                if old_selection!=self.selected{self.load_selected_profile();}
                ui.horizontal(|ui|{ui.label("Source FPS cap:");for fps in [24,30,45,60,72]{ui.selectable_value(&mut self.fps,fps,fps.to_string());}});
                ui.horizontal(|ui|{ui.selectable_value(&mut self.mode,Mode::X2,"X2 FG");
                    ui.selectable_value(&mut self.mode,Mode::RealOnly,"Real only");
                    ui.selectable_value(&mut self.mode,Mode::CaptureOnly,"Capture only");});
                ui.add_enabled_ui(self.mode==Mode::X2,|ui|{
                    ui.horizontal(|ui|{ui.label("GPU profile:");
                        for p in [Profile::Auto,Profile::Quality,Profile::Balanced,Profile::Performance]{ui.selectable_value(&mut self.profile,p,p.name());}
                    });
                    ui.small("Auto: 8px detail in Quality/Balanced; temporal HUD in Quality; Performance skips both.");
                    ui.checkbox(&mut self.debug,"Motion diagnostic (midpoint slots only)");
                });
                ui.horizontal(|ui|{
                    if ui.add_enabled(self.selected.is_some(),egui::Button::new("Start selected mode")).clicked(){self.start();}
                    if ui.add_enabled(self.selected.is_some(),egui::Button::new("Save game profile")).clicked(){self.save_selected_profile();}
                });
            });
            if let Some((s,_))=&self.session{
                if ui.button("Stop").clicked(){s.request_stop();}
                if let Ok(st)=s.stats.lock(){
                    ui.label(&st.status);
                    if !st.adapter.is_empty(){ui.label(st.adapter.as_str());}
                    ui.label(format!("{} | WGC {:.1} | accepted {:.1} | real {:.1} + mid {:.1} FPS",s.mode.name(),st.capture_fps,st.accepted_fps,st.real_fps,st.mid_fps));
                    ui.label(format!("Midpoint Presents (incl. duplicates) {} | missed mid {} | missed real {} | mailbox replaced {}",st.mid,st.mid_skips,st.real_skips,st.overwritten));
                    if s.mode==Mode::X2{
                        ui.label(format!("{} → {} | compute budget {:.2} ms | timing fresh {}",s.profile.name(),st.tier.name(),st.budget_ms,st.timing_fresh));
                        ui.label(format!("Estimate {:.2} ms | overload skips {} | deadlines {} ({} after dispatch) | switches {}",
                            st.estimate,st.budget_skips,st.deadline_skips,st.slots.expired,st.tier_switches));
                        ui.label(format!("Slots: real {} | mid {} | dispatched {} ({} probes) | compute busy {} | output busy {}",
                            st.slots.real,st.slots.mid,st.slots.submitted,st.slots.probes,st.gpu_busy,st.slots.no_slot));
                    }
                    ui.label(format!("GPU ms: capture {:.2} | Census/Flow {:.2} | Median/Gate/Warp {:.2} | copy {:.2}",st.capture_gpu,st.flow_gpu,st.warp_gpu,st.present_gpu));
                    if s.mode==Mode::X2{ui.small(st.stages.as_str());}
                    ui.label(format!("Host ms: capture {:.2} | Present call {:.2} | frame age {:.2}",st.capture_cpu,st.present_host,st.frame_age));
                    ui.label(format!("Present age ms: p50 {:.2} | p95 {:.2} | p99 {:.2} | gap p95 {:.2}",st.age_p[0],st.age_p[1],st.age_p[2],st.gap_p[1]));
                    ui.small("Present counters / ages are host-side, not scanout FPS or input-to-photon latency. -1 = no result.");
                }
                ctx.request_repaint_after(Duration::from_millis(250));
            }else{ui.label(&self.status);}
            ui.small("Local diagnostic file: larpfg-hlsl.log");
            });
        });
    }
}
impl Drop for App{fn drop(&mut self){if let Some((s,_))=&self.session{s.request_stop();}}}
fn main()->eframe::Result<()>{
    logging::write("LarpFG HLSL 0.2.3 launched");
    eframe::run_native("LarpFG HLSL 0.2.3 Alpha",eframe::NativeOptions::default(),Box::new(|_|Ok(Box::new(App::default()))))
}
