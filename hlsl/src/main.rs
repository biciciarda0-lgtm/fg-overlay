#![cfg_attr(not(debug_assertions),windows_subsystem="windows")]
mod logging;
mod pacing;
mod budget;
mod scheduler;
mod profiles;
mod timing;
use pacing::{SourceLimiter,SourceClock,SlotAction};
use scheduler::{Decision,Slot,Work,OutputGate,Sleep};
use logging::{Trace,NATIVE};
use budget::{BudgetController,Profile,Tier};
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
    producer_push:unsafe extern "C" fn(Ptr,Ptr,Ptr,u32,u32,*mut f64,*mut f64)->Ptr,
    frame_release:Destroy,
    engine_create:unsafe extern "C" fn(Ptr,usize,u32,u32,*mut c_char,i32)->Ptr,
    engine_submit:unsafe extern "C" fn(Ptr,Ptr,u32,u32,*mut f64)->i32,
    engine_compatible:unsafe extern "C" fn(Ptr,Ptr)->i32,
    engine_poll:unsafe extern "C" fn(Ptr)->i32,
    engine_draw_mid:unsafe extern "C" fn(Ptr,u64,*mut f64,u32,*mut f64)->i32,
    engine_draw_real:unsafe extern "C" fn(Ptr,Ptr,u64,*mut f64,u32,*mut f64)->i32,
    engine_clear_pair:Destroy,
    wake_create:unsafe extern "C" fn()->Ptr,
    wake_signal:Destroy,
    wake_wait:unsafe extern "C" fn(Ptr,u32,Ptr)->i32,
    wake_destroy:Destroy,
    engine_advance:Destroy,engine_reset:Destroy,engine_destroy:Destroy,
    engine_metrics:unsafe extern "C" fn(Ptr,*mut f64,*mut u64,*mut u32,*mut f64),
}
impl Api{
    fn load()->Result<Arc<Self>,String>{
        let exe=std::env::current_exe().map_err(|e|e.to_string())?;
        let path=exe.parent().ok_or("EXE directory missing")?.join("larpfg_hlsl.dll");
        let lib=unsafe{libloading::Library::new(path)}.map_err(|e|e.to_string())?;
        unsafe{
            macro_rules! symbol{($n:literal)=>{*lib.get(concat!($n,"\0").as_bytes()).map_err(|e|e.to_string())?}}
            let stages:unsafe extern "C" fn()->u32=symbol!("lf_stage_count_v026");
            if stages() as usize!=NATIVE{return Err("Incompatible diagnostic layout".into());}
            Ok(Arc::new(Self{
                active:symbol!("lf_active"),producer_create:symbol!("lf_producer_create"),
                producer_destroy:symbol!("lf_producer_destroy"),producer_push:symbol!("lf_producer_push_v026"),frame_release:symbol!("lf_frame_release"),
                engine_create:symbol!("lf_engine_create"),engine_submit:symbol!("lf_engine_submit_v026"),engine_compatible:symbol!("lf_engine_compatible"),engine_poll:symbol!("lf_engine_poll"),
                engine_draw_mid:symbol!("lf_engine_draw_mid_v026"),engine_draw_real:symbol!("lf_engine_draw_real_v026"),
                engine_clear_pair:symbol!("lf_engine_clear_pair"),
                wake_create:symbol!("lf_wake_create"),wake_signal:symbol!("lf_wake_signal"),
                wake_wait:symbol!("lf_wake_wait_v026"),wake_destroy:symbol!("lf_wake_destroy"),
                engine_advance:symbol!("lf_engine_advance"),engine_reset:symbol!("lf_engine_reset"),
                engine_destroy:symbol!("lf_engine_destroy"),engine_metrics:symbol!("lf_engine_metrics_v026"),_lib:lib,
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
        logging::write(&format!("engine width={} height={} adapter={name}",frame.size[0],frame.size[1]));
        s.update(|st|st.adapter=name);
        Ok(Self{handle,api:s.api.clone()})
    }
    fn poll(&self)->i32{unsafe{(self.api.engine_poll)(self.handle)}}
    fn reset(&self){unsafe{(self.api.engine_reset)(self.handle)}}
    fn advance(&self){unsafe{(self.api.engine_advance)(self.handle)}}
    fn submit(&self,f:&GpuFrame,tier:Tier,debug:bool,slack:u32,t:&mut Trace)->i32{unsafe{(self.api.engine_submit)(self.handle,f.ptr(),tier as u32|((debug as u32)<<8),slack,t.as_mut_ptr())}}
    fn compatible(&self,f:&GpuFrame)->bool{unsafe{(self.api.engine_compatible)(self.handle,f.ptr())!=0}}
    fn clear_pair(&self){unsafe{(self.api.engine_clear_pair)(self.handle)}}
    fn draw_mid(&self,token:u64,ms:&mut f64,us:u32,t:&mut Trace)->i32{unsafe{(self.api.engine_draw_mid)(self.handle,token,ms,us,t.as_mut_ptr())}}
    fn draw_real(&self,f:&GpuFrame,token:u64,ms:&mut f64,us:u32,t:&mut Trace)->i32{unsafe{(self.api.engine_draw_real)(self.handle,f.ptr(),token,ms,us,t.as_mut_ptr())}}
    fn metrics(&self,t:&mut Trace)->timing::ComputeSample{
        let mut sample=timing::ComputeSample{id:0,tier:u32::MAX,ms:[-1.;7]};
        unsafe{(self.api.engine_metrics)(self.handle,sample.ms.as_mut_ptr(),&mut sample.id,&mut sample.tier,t.as_mut_ptr())};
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
    fn wait(&self,d:Duration,credit:Option<&Engine>)->Result<bool,String>{
        let e=credit.map_or(std::ptr::null_mut(),|e|e.handle);
        match unsafe{(self.api.wake_wait)(self.handle as Ptr,d.as_micros().clamp(1,20_000) as u32,e)}{
            0|1=>Ok(false),2=>Ok(true),_=>Err("Output wait failed".into())
        }
    }
}
impl Drop for Wake{fn drop(&mut self){unsafe{(self.api.wake_destroy)(self.handle as Ptr)}}}
#[derive(Default)]
struct Slots{
    real:u64,mid:u64,submitted:u64,probes:u64,no_slot:u64,expired:u64,real_busy:u64,mid_busy:u64,native_late:u64,
    real_credit:u64,mid_credit:u64,real_drawing:u64,mid_drawing:u64,credit_wakes:u64,real_expired:u64,
    pending_reseeds:u64,superseded:u64,stale_captures:u64,
}
struct Stats{
    path:logging::PathStats,slots:Slots,estimate:f64,size:[u32;2],
    stages:String,adapter:String,real_age:f64,mid_age:f64,status:String,captured:u64,accepted:u64,limited:u64,overwritten:u64,capture_drops:u64,
    mid_skips:u64,real_skips:u64,gpu_busy:u64,mid_gpu_wait:u64,present_busy:u64,real:u64,mid:u64,
    capture_cpu:f64,capture_max:f64,capture_gpu:f64,flow_gpu:f64,warp_gpu:f64,
    present_gpu:f64,present_host:f64,present_max:f64,frame_age:f64,gap_max:f64,
    real_fps:f64,mid_fps:f64,capture_fps:f64,accepted_fps:f64,active:bool,
    age_samples:timing::Samples,gap_samples:timing::Samples,age_p:[f64;3],gap_p:[f64;3],
    tier:Tier,budget_ms:f64,budget_skips:u64,deadline_skips:u64,tier_switches:u64,engine_rebuilds:u64,timing_fresh:bool,
}
impl Stats {
    fn diagnostic(&mut self) -> logging::Snapshot {
        let detail=format!("size={}x{} real_age_ms={:.2} mid_age_ms={:.2} estimate_ms={:.3} capture_host_last_ms={:.2} capture_gpu_last_ms={:.2} census_flow_gpu_last_ms={:.2} median_warp_gpu_last_ms={:.2} present_copy_gpu_last_ms={:.2} present_host_last_ms={:.2} frame_age_last_ms={:.2} gpu_budget_ms={:.2} timing_fresh={} rolling_age_p50_ms={:.2} rolling_age_p95_ms={:.2} rolling_age_p99_ms={:.2} rolling_gap_p50_ms={:.2} rolling_gap_p95_ms={:.2} rolling_gap_p99_ms={:.2} latest_sample=[{}]",
            self.size[0],self.size[1],self.real_age,self.mid_age,self.estimate,self.capture_cpu,self.capture_gpu,self.flow_gpu,self.warp_gpu,self.present_gpu,self.present_host,self.frame_age,self.budget_ms,self.timing_fresh,
            self.age_p[0],self.age_p[1],self.age_p[2],self.gap_p[0],self.gap_p[1],self.gap_p[2],self.stages);
        let snap=logging::Snapshot{
            path:std::mem::take(&mut self.path),
            counts:[self.captured,self.accepted,self.real,self.mid,self.limited,self.capture_drops,self.overwritten,self.mid_skips,self.real_skips,self.gpu_busy,self.mid_gpu_wait,self.present_busy,self.budget_skips,self.deadline_skips,self.tier_switches,self.engine_rebuilds,self.slots.real,self.slots.mid,self.slots.submitted,self.slots.probes,self.slots.no_slot,self.slots.expired,self.slots.pending_reseeds,self.slots.superseded,self.slots.stale_captures,self.slots.real_busy,self.slots.mid_busy,self.slots.native_late,
                self.slots.real_credit,self.slots.mid_credit,self.slots.real_drawing,self.slots.mid_drawing,self.slots.credit_wakes,self.slots.real_expired],
            peaks:[self.capture_max,self.present_max,self.gap_max],active:self.active,tier:self.tier.name(),status:self.status.clone(),detail,
        };
        self.capture_max=0.;self.present_max=0.;self.gap_max=0.;
        snap
    }
}
impl Default for Stats{
    fn default()->Self{Self{path:Default::default(),slots:Slots::default(),estimate:-1.,size:[0;2],stages:String::new(),adapter:String::new(),real_age:-1.,mid_age:-1.,status:"Starting WGC...".into(),captured:0,accepted:0,limited:0,overwritten:0,capture_drops:0,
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
        let mut trace=[-1.;NATIVE];
        let raw=unsafe{(self.s.api.producer_push)(self.producer as Ptr,frame.as_raw_texture().as_raw(),frame.device_context().as_raw(),size[0],size[1],&mut ms,trace.as_mut_ptr())};
        let host=now.elapsed().as_secs_f64()*1000.0;
        if raw.is_null(){self.s.update(|s|{s.path.observe(&trace);s.capture_drops+=1;s.capture_max=s.capture_max.max(host);});return Ok(());}
        let owned=GpuFrame{source_ticks:frame.timestamp().ok().map(|t|t.Duration),serial:self.serial,handle:raw as usize,api:self.s.api.clone(),arrival:now,size};
        let overwritten=self.s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.replace(owned).is_some();
        self.s.update(|s|{s.path.observe(&trace);s.accepted+=1;s.size=size;s.overwritten+=overwritten as u64;s.capture_cpu=host;s.capture_max=s.capture_max.max(host);s.capture_gpu=ms;});
        self.s.wake.signal();
        Ok(())
    }
}
impl Drop for Handler{fn drop(&mut self){unsafe{(self.s.api.producer_destroy)(self.producer as Ptr)}}}
fn sample_latest(s:&Shared)->Option<GpuFrame>{s.latest.lock().ok()?.take()}

// One pending real frame with at most one earlier midpoint, no backlog.
struct Pending{slot:Slot,frame:GpuFrame,mid_token:u64,real_token:u64}
fn discard_pending(s:&Shared,e:&Engine,pending:&mut Option<Pending>){
    if let Some(p)=pending.take(){
        if p.slot.mid{e.advance();}
        s.update(|st|{st.mid_skips+=p.slot.mid as u64;st.real_skips+=1;});
    }
}
fn note_draw(s:&Shared,rc:i32,is_mid:bool,host:f64,gpu:f64,trace:&Trace,arrival:Instant,last:&mut Option<Instant>){
    let now=Instant::now();
    let gap=last.map_or(0.0,|t|now.saturating_duration_since(t).as_secs_f64()*1000.0);
    s.update(|st|{
        st.path.observe(trace);
        st.present_host=host;st.present_max=st.present_max.max(host);
        if rc==3||rc==6{
            st.present_busy+=1;
            match (is_mid,rc){
                (true,3)=>st.slots.mid_credit+=1,(false,3)=>st.slots.real_credit+=1,
                (true,_)=>st.slots.mid_drawing+=1,(false,_)=>st.slots.real_drawing+=1,
            }
            if is_mid{st.slots.mid_busy+=1;}else{st.slots.real_busy+=1;}
        }else if rc==4{st.mid_gpu_wait+=1;}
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
fn service_pending(s:&Shared,e:&Engine,pending:&mut Option<Pending>,last:&mut Option<Instant>,budget:&mut BudgetController,gate:&mut OutputGate)->Result<(),String>{
    let Some(p)=pending.as_mut() else{return Ok(());};
    let newer=s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some();
    let now=Instant::now();
    match p.slot.action(now,newer,budget){
        SlotAction::Drop=>{
            gate.missed(&mut p.slot,now);
            if p.slot.mid{
                s.update(|st|{st.slots.expired+=1;st.deadline_skips+=1;});
            }
            discard_pending(s,e,pending);return Ok(());
        }
        SlotAction::SkipMid=>{
            gate.missed(&mut p.slot,now);
            e.advance();
            s.update(|st|{st.mid_skips+=1;st.deadline_skips+=1;st.slots.expired+=1;});
        }
        SlotAction::Wait=>return Ok(()),
        SlotAction::Mid|SlotAction::Real=>{}
    }
    if !gate.ready(now)||s.stopped(){return Ok(());}
    if p.slot.mid{
        let mut trace=[-1.;NATIVE];
        let start=Instant::now();let mut gpu=-1.0;
        let rc=e.draw_mid(p.mid_token,&mut gpu,p.slot.mid_deadline.saturating_duration_since(start).as_micros() as u32,&mut trace);
        gate.draw_result(true,rc,Instant::now());
        note_draw(s,rc,true,start.elapsed().as_secs_f64()*1000.0,gpu,&trace,p.frame.arrival,last);
        p.slot.mid_result(rc,Instant::now(),budget)?;
        if !p.slot.mid{e.advance();}
        if rc==0{s.update(|st|{st.mid_skips+=1;st.active=false;});}
        if rc!=5{return Ok(());}
        s.update(|st|{st.slots.expired+=1;st.deadline_skips+=1;st.mid_skips+=1;});
        if s.stopped()||s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some(){return Ok(());}
        if p.slot.action(Instant::now(),false,budget)==SlotAction::Drop{
            discard_pending(s,e,pending);return Ok(());
        }
    }
    let start=Instant::now();let mut gpu=-1.0;
    let mut trace=[-1.;NATIVE];
    let us=p.slot.expire.saturating_duration_since(start).as_micros() as u32;
    let rc=e.draw_real(&p.frame,p.real_token,&mut gpu,us,&mut trace);
    gate.draw_result(false,rc,Instant::now());
    note_draw(s,rc,false,start.elapsed().as_secs_f64()*1000.0,gpu,&trace,p.frame.arrival,last);
    match rc{
        1=>{*pending=None;},
        3|6=>{},
        5=>{gate.missed(&mut p.slot,Instant::now());s.update(|st|{st.slots.real_expired+=1;st.real_skips+=1;});*pending=None;},
        0=>{s.update(|st|{st.active=false;st.real_skips+=1;});*pending=None;},
        _=>return Err(format!("Real Present failed: {rc}")),
    }
    Ok(())
}
fn output(s:&Shared,control_finished:impl Fn()->bool,report:&mut logging::Report,log_at:&mut Instant)->Result<(),String>{
    let mut engine:Option<Engine>=None;
    let mut size=[0,0];
    let mut clock=SourceClock::new(s.interval);
    let mut budget=BudgetController::new(s.profile);
    let mut last_serial=0;
    s.update(|st|st.tier=budget.tier());
    let mut pending:Option<Pending>=None;
    let mut gate=OutputGate::default();
    let mut next_present_token=0u64;
    let mut last_present:Option<Instant>=None;
    let mut counts=[0u64;4];
    let mut next_poll=Instant::now();
    let result=(|| -> Result<(),String>{
    while !s.stopped(){
        if control_finished(){return Err("WGC stopped unexpectedly".into());}
        let now=Instant::now();
        if now.duration_since(*log_at)>=Duration::from_secs(1){
            let elapsed=now.duration_since(*log_at).as_secs_f64();
            let mut trace=[-1.;NATIVE];
            let sample=if s.mode==Mode::X2 {engine.as_ref().map(|e|e.metrics(&mut trace))}else{None};
            if let Some(sample)=&sample {
                let [a,b]=sample.totals();
                budget.sample(sample.id,sample.tier,[a,b]);
                s.update(|st|{st.path.observe(&trace);st.flow_gpu=a;st.warp_gpu=b;st.stages=sample.describe();});
            }
            // Take the snapshot under lock. Aggregate/format and enqueue outside it.
            let snap=if let Ok(mut st)=s.stats.lock(){
                st.capture_fps=(st.captured-counts[0]) as f64/elapsed;
                st.accepted_fps=(st.accepted-counts[1]) as f64/elapsed;
                st.real_fps=(st.real-counts[2]) as f64/elapsed;
                st.mid_fps=(st.mid-counts[3]) as f64/elapsed;
                let sampled_tier=budget.tier();
                let fresh=budget.fresh();
                if s.mode==Mode::X2{budget.finish_window(clock.window_half());}
                st.tier_switches=budget.switches;st.estimate=if budget.estimate()>0.0{budget.estimate()}else{-1.0};
                st.tier=budget.tier();st.budget_ms=BudgetController::available_ms(clock.half());
                st.timing_fresh=fresh&&sampled_tier==st.tier;
                counts=[st.captured,st.accepted,st.real,st.mid];
                st.age_p=st.age_samples.percentiles();st.gap_p=st.gap_samples.percentiles();
                Some(st.diagnostic())
            }else{None};
            if let Some(snap)=snap {
                for line in report.record(elapsed,snap,sample.as_ref(),false){logging::write(&line);}
            }
            *log_at=now;
        }
        if let Some(e)=&engine{
            if now>=next_poll{
                next_poll=now+Duration::from_millis(8);
                match e.poll(){
                    -1=>return Ok(()),x if x<0=>return Err("Overlay poll failed".into()),
                    0=>{discard_pending(s,e,&mut pending);e.reset();gate=OutputGate::default();clock.reset();budget.reset_timing();last_present=None;s.clear();
                        s.update(|st|{st.active=false;st.age_samples.reset();st.gap_samples.reset();st.status="Waiting for target focus".into();});
                        s.wake.wait(Duration::from_millis(8),None)?;continue;}
                    _=>{}
                }
            }
            // Only a sustained outage hides the overlay, not a missing midpoint.
            if last_present.is_some_and(|t|t.elapsed()>clock.age_limit().max(Duration::from_millis(130))){
                discard_pending(s,e,&mut pending);e.reset();gate=OutputGate::default();clock.reset();budget.reset_timing();last_present=None;
                s.update(|st|{st.active=false;st.age_samples.reset();st.gap_samples.reset();st.status="No fresh presents; game visible".into();});
            }
        }
        // Take once before *any* retry. A due old real must not consume
        // the only presentation slot while a fresh capture is already ready.
        let input=match scheduler::next_work(sample_latest(s),Instant::now(),clock.age_limit(),|f|f.arrival){
            Work::Replace(frame)=>Some(frame),
            Work::Stale=>{s.update(|st|st.slots.stale_captures+=1);None}
            Work::Service=>None,
        };
        if let Some(frame)=input{
            if s.mode==Mode::CaptureOnly{
                s.update(|st|{st.active=false;st.status="Capture-only / no overlay or shaders".into();});
                // Consume the owned GPU frame; no pixel readback and no overlay.
                continue;
            }
            if engine.as_ref().is_none_or(|e|size!=frame.size||!e.compatible(&frame)){
                if let Some(e)=&engine{discard_pending(s,e,&mut pending);s.update(|st|{st.engine_rebuilds+=1;st.age_samples.reset();st.gap_samples.reset();st.flow_gpu=-1.;st.warp_gpu=-1.;st.stages.clear();});}
                drop(engine.take());gate=OutputGate::default();clock.reset();budget.new_engine();last_present=None;size=frame.size;
                engine=Some(Engine::new(&frame,s)?);next_poll=Instant::now();
                if frame.arrival.elapsed()>clock.age_limit(){s.update(|st|st.slots.stale_captures+=1);continue;}
                match engine.as_ref().unwrap().poll(){-1=>return Ok(()),0=>continue,x if x<0=>return Err("Initial overlay poll failed".into()),_=>{}}
            }
            let e=engine.as_ref().unwrap();
            // A real frame that missed its slot is replaced by the newest one.
            let pressure=pending.is_some();
            if let Some(p)=&mut pending{
                gate.missed(&mut p.slot,Instant::now());
                p.slot.replaced(&mut budget);
            }
            discard_pending(s,e,&mut pending);
            let contiguous=clock.pair_allowed(frame.arrival,frame.source_ticks,frame.serial==last_serial+1,pressure);
            last_serial=frame.serial;
            let half=clock.half();
            let tier=budget.tier();
            let mut mid=false;
            if s.mode==Mode::X2{
                if !contiguous&&!pressure{budget.gap();}
                // A reseed has no compute decision. Avoid touching the
                // immediate context just to poll timestamps on this path.
                let mut trace=[-1.;NATIVE];
                let check_at=Instant::now();
                let allowed=gate.allows_compute(check_at);
                if contiguous&&allowed{
                    let sample=e.metrics(&mut trace);
                    budget.sample(sample.id,sample.tier,sample.totals());
                }
                let newer=s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.is_some();
                let d=gate.admit(&mut budget,frame.arrival.elapsed(),half,contiguous,newer,check_at,
                    |tier,slack|e.submit(&frame,tier,s.debug,slack,&mut trace))?;
                mid=d.mid();
                s.update(|st|{
                    st.path.observe(&trace);
                    st.slots.real+=1;
                    st.slots.pending_reseeds+=pressure as u64;
                    st.slots.superseded+=(d==Decision::Superseded) as u64;
                    st.slots.mid+=d.eligible() as u64;
                    st.slots.submitted+=mid as u64;
                    st.slots.probes+=(d==Decision::Probe) as u64;
                    st.mid_skips+=(d.eligible()&&!mid) as u64;
                    st.gpu_busy+=(d==Decision::ComputeBusy) as u64;
                    st.slots.no_slot+=(d==Decision::OutputBusy) as u64;
                    st.deadline_skips+=matches!(d,Decision::Late|Decision::NativeLate) as u64;
                    st.slots.native_late+=(d==Decision::NativeLate) as u64;
                    st.budget_skips+=(d==Decision::Overload) as u64;
                });
                if !mid{
                    e.clear_pair();
                    if e.submit(&frame,tier,s.debug,0,&mut trace)!=1{return Err("GPU reseed failed".into());}
                }
            }else{s.update(|st|st.slots.real+=1);}
            let slot=Slot::new(tier,frame.arrival,half,clock.age_limit(),mid);
            let mid_token=next_present_token;
            let real_token=next_present_token.wrapping_add(1);
            next_present_token=next_present_token.wrapping_add(2);
            pending=Some(Pending{frame,slot,mid_token,real_token});
        }
        if let Some(e)=&engine{
            service_pending(s,e,&mut pending,&mut last_present,&mut budget,&mut gate)?;
        }
        let now=Instant::now();
        let (kind,mut wait)=gate.sleep(pending.as_ref().map(|p|&p.slot),now);
        if engine.is_some(){wait=wait.min(pacing::retry_delay(next_poll,now));}
        let credit=if kind==Sleep::Credit{engine.as_ref()}else{None};
        let start=Instant::now();
        let granted=s.wake.wait(wait,credit)?;
        if granted{gate.credit_received();}
        if kind!=Sleep::Idle{
            let elapsed=start.elapsed();
            s.update(|st|{st.path.sleep(kind,elapsed);st.slots.credit_wakes+=granted as u64;});
        }
    }
    Ok(())
    })();
    // Capture the controller state even if the last window was shorter than a second.
    s.update(|st|{st.tier=budget.tier();st.tier_switches=budget.switches;st.estimate=if budget.estimate()>0.{budget.estimate()}else{-1.};st.budget_ms=BudgetController::available_ms(clock.half());st.timing_fresh=false;});
    result
}
fn run(target:Window,s:Arc<Shared>,report:&mut logging::Report,log_at:&mut Instant)->Result<(),String>{
    let settings=Settings::new(target,CursorCaptureSettings::WithoutCursor,DrawBorderSettings::Default,SecondaryWindowSettings::Default,
        MinimumUpdateIntervalSettings::Default,DirtyRegionSettings::Default,ColorFormat::Rgba8,s.clone());
    let control=Handler::start_free_threaded(settings).map_err(|e|e.to_string())?;
    let result=output(&s,||control.is_finished(),report,log_at);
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
        let api=match Api::load(){Ok(a)=>a,Err(e)=>{logging::write(&format!("DLL load error: {e}"));self.status=e;return;}};
        let wake=match Wake::new(api.clone()){Ok(w)=>w,Err(e)=>{logging::write(&format!("Wake creation error: {e}"));self.status=e;return;}};
        let s=Arc::new(Shared{api,hwnd:t.window.as_raw_hwnd() as usize,pid:t.pid,interval:Duration::from_secs_f64(1.0/self.fps.max(1) as f64),
            mode:self.mode,profile:self.profile,debug:self.debug,wake,stop:AtomicBool::new(false),latest:Mutex::new(None),stats:Mutex::new(Stats::default())});
        let state=s.clone();
        logging::write(&format!("start HLSL 0.2.6 log_schema=3 source_cap={} mode={} profile={} debug={} GPU_ONLY=1",self.fps,self.mode.name(),self.profile.name(),self.debug));
        match thread::Builder::new().name("hlsl-output".into()).spawn(move||{
            let mut report=logging::Report::default();
            let mut log_at=Instant::now();
            let result=run(t.window,state.clone(),&mut report,&mut log_at);
            // Capture has joined, so the final partial window includes every remaining counter.
            let final_snapshot=state.stats.lock().ok().map(|mut st|{
                st.age_p=st.age_samples.percentiles();st.gap_p=st.gap_samples.percentiles();
                st.diagnostic()
            });
            if let Some(snap)=final_snapshot{
                for line in report.record(log_at.elapsed().as_secs_f64(),snap,None,true){logging::write(&line);}
            }
            let status=match result{Ok(())=>"Stopped".into(),Err(e)=>format!("Error: {e}")};
            logging::write(&status);state.status(status);state.request_stop();state.update(|st|st.active=false);
            // Capture/output has ended; a bounded diagnostic drain is safe here.
            logging::flush_on_stop();
        }){
            Ok(h)=>self.session=Some((s,h)),Err(e)=>{logging::write(&format!("Output thread error: {e}"));self.status=e.to_string();},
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
            ui.heading("LarpFG HLSL / 0.2.6 ALPHA");
            ui.small("Compact performance diagnostics");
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
                    ui.label(format!("{} | WGC {:.1} | accepted {:.1} | real {:.1} + mid {:.1} Presents/s",s.mode.name(),st.capture_fps,st.accepted_fps,st.real_fps,st.mid_fps));
                    ui.label(format!("Total overlay Presents/s {:.1} | busy attempts: real {} / mid {} | pending reseeds {}",
                        st.real_fps+st.mid_fps,st.slots.real_busy,st.slots.mid_busy,st.slots.pending_reseeds));
                    ui.label(format!("Midpoint Presents (incl. duplicates) {} | missed mid {} | missed real {} | mailbox replaced {}",st.mid,st.mid_skips,st.real_skips,st.overwritten));
                    if s.mode==Mode::X2{
                        ui.label(format!("{} → {} | compute budget {:.2} ms | timing fresh {}",s.profile.name(),st.tier.name(),st.budget_ms,st.timing_fresh));
                        ui.label(format!("Estimate {:.2} ms | overload skips {} | deadlines {} ({} after dispatch) | switches {}",
                            st.estimate,st.budget_skips,st.deadline_skips,st.slots.expired,st.tier_switches));
                        ui.label(format!("Slots: real {} | mid {} | dispatched {} ({} probes) | compute busy {} | output guard {}",
                            st.slots.real,st.slots.mid,st.slots.submitted,st.slots.probes,st.gpu_busy,st.slots.no_slot));
                    }
                    ui.label(format!("GPU ms: capture {:.2} | Census/Flow {:.2} | Median/Gate/Warp {:.2} | copy {:.2}",st.capture_gpu,st.flow_gpu,st.warp_gpu,st.present_gpu));
                    if s.mode==Mode::X2{ui.small(st.stages.as_str());}
                    ui.label(format!("Host ms: capture {:.2} | draw attempt {:.2} | frame age {:.2}",st.capture_cpu,st.present_host,st.frame_age));
                    ui.label(format!("Present age ms: p50 {:.2} | p95 {:.2} | p99 {:.2} | gap p95 {:.2}",st.age_p[0],st.age_p[1],st.age_p[2],st.gap_p[1]));
                    ui.small("Present counters / ages are host-side, not scanout FPS or input-to-photon latency. -1 = no result.");
                }
                ctx.request_repaint_after(Duration::from_millis(250));
            }else{ui.label(&self.status);}
            ui.small("Log: larpfg-hlsl.log (10s windows + Stop summary)");
            });
        });
    }
}
impl Drop for App{fn drop(&mut self){if let Some((s,_))=&self.session{s.request_stop();}}}
fn main()->eframe::Result<()>{
    logging::write("LarpFG HLSL 0.2.6 launched");
    eframe::run_native("LarpFG HLSL 0.2.6 Alpha",eframe::NativeOptions::default(),Box::new(|_|Ok(Box::new(App::default()))))
}
