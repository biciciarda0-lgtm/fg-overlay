#![cfg_attr(not(debug_assertions),windows_subsystem="windows")]
mod logging;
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
    engine_create:unsafe extern "C" fn(Ptr,usize,u32,*mut c_char,i32)->Ptr,
    engine_submit:unsafe extern "C" fn(Ptr,Ptr)->i32,
    engine_poll:unsafe extern "C" fn(Ptr)->i32,
    engine_draw:unsafe extern "C" fn(Ptr,i32,*mut f64)->i32,
    engine_advance:Destroy,engine_reset:Destroy,engine_destroy:Destroy,
    engine_metrics:unsafe extern "C" fn(Ptr,*mut f64,*mut f64),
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
                engine_create:symbol!("lf_engine_create"),engine_submit:symbol!("lf_engine_submit"),engine_poll:symbol!("lf_engine_poll"),
                engine_draw:symbol!("lf_engine_draw"),engine_advance:symbol!("lf_engine_advance"),engine_reset:symbol!("lf_engine_reset"),
                engine_destroy:symbol!("lf_engine_destroy"),engine_metrics:symbol!("lf_engine_metrics"),_lib:lib,
            }))
        }
    }
}
struct GpuFrame{handle:usize,api:Arc<Api>,arrival:Instant,size:[u32;2]}
impl GpuFrame{fn ptr(&self)->Ptr{self.handle as Ptr}}
impl Drop for GpuFrame{fn drop(&mut self){unsafe{(self.api.frame_release)(self.ptr())}}}
struct Engine{handle:Ptr,api:Arc<Api>}
impl Engine{
    fn new(frame:&GpuFrame,s:&Shared)->Result<Self,String>{
        let mut info=[0u8;512];
        let handle=unsafe{(s.api.engine_create)(frame.ptr(),s.hwnd,s.pid,info.as_mut_ptr().cast(),info.len() as i32)};
        let len=info.iter().position(|&b|b==0).unwrap_or(info.len());
        let name=String::from_utf8_lossy(&info[..len]).to_string();
        if handle.is_null(){return Err(name);}
        logging::write(&format!("engine: {name}"));
        s.status(name);
        Ok(Self{handle,api:s.api.clone()})
    }
    fn poll(&self)->i32{unsafe{(self.api.engine_poll)(self.handle)}}
    fn reset(&self){unsafe{(self.api.engine_reset)(self.handle)}}
    fn advance(&self){unsafe{(self.api.engine_advance)(self.handle)}}
    fn submit(&self,f:&GpuFrame)->i32{unsafe{(self.api.engine_submit)(self.handle,f.ptr())}}
    fn draw(&self,step:i32,ms:&mut f64)->i32{unsafe{(self.api.engine_draw)(self.handle,step,ms)}}
    fn metrics(&self)->[f64;2]{let mut a=-1.0;let mut b=-1.0;unsafe{(self.api.engine_metrics)(self.handle,&mut a,&mut b)};[a,b]}
}
impl Drop for Engine{fn drop(&mut self){unsafe{(self.api.engine_destroy)(self.handle)}}}
struct Stats{
    status:String,captured:u64,accepted:u64,overwritten:u64,dropped:u64,generated:u64,real:u64,mid:u64,
    capture_cpu:f64,capture_gpu:f64,flow_gpu:f64,warp_gpu:f64,present_gpu:f64,present_host:f64,
    real_fps:f64,mid_fps:f64,capture_fps:f64,active:bool,
}
impl Default for Stats{
    fn default()->Self{Self{status:"Starting WGC...".into(),captured:0,accepted:0,overwritten:0,dropped:0,generated:0,real:0,mid:0,
    capture_cpu:-1.0,capture_gpu:-1.0,flow_gpu:-1.0,warp_gpu:-1.0,present_gpu:-1.0,present_host:-1.0,real_fps:0.0,mid_fps:0.0,capture_fps:0.0,active:false}}
}
struct Shared{api:Arc<Api>,hwnd:usize,pid:u32,interval:Duration,stop:AtomicBool,latest:Mutex<Option<GpuFrame>>,stats:Mutex<Stats>}
impl Shared{
    fn status(&self,text:String){if let Ok(mut s)=self.stats.lock(){s.status=text;}}
    fn update(&self,f:impl FnOnce(&mut Stats)){if let Ok(mut s)=self.stats.lock(){f(&mut s);}}
    fn stopped(&self)->bool{self.stop.load(Ordering::Acquire)}
    fn clear(&self){if let Ok(mut l)=self.latest.lock(){*l=None;}}
}
struct Handler{s:Arc<Shared>,producer:usize,last:Option<Instant>}
impl GraphicsCaptureApiHandler for Handler{
    type Flags=Arc<Shared>;type Error=String;
    fn new(ctx:Context<Self::Flags>)->Result<Self,String>{
        let p=unsafe{(ctx.flags.api.producer_create)()} as usize;
        if p==0{return Err("GPU producer allocation failed".into());}
        Ok(Self{s:ctx.flags,producer:p,last:None})
    }
    fn on_frame_arrived(&mut self,frame:&mut Frame<'_>,_:InternalCaptureControl)->Result<(),String>{
        let now=Instant::now();
        self.s.update(|s|s.captured+=1);
        if self.s.stopped(){return Ok(());}
        if unsafe{(self.s.api.active)(self.s.hwnd,self.s.pid)}==0{self.last=None;return Ok(());}
        if self.last.is_some_and(|t|now.duration_since(t)<self.s.interval.mul_f64(0.85)){return Ok(());}
        self.last=Some(now);
        let size=[frame.width(),frame.height()];
        let mut ms=-1.0;
        let raw=unsafe{(self.s.api.producer_push)(self.producer as Ptr,frame.as_raw_texture().as_raw(),frame.device_context().as_raw(),size[0],size[1],&mut ms)};
        if raw.is_null(){self.s.update(|s|s.dropped+=1);return Ok(());}
        let owned=GpuFrame{handle:raw as usize,api:self.s.api.clone(),arrival:now,size};
        let overwritten=self.s.latest.lock().map_err(|_|"GPU mailbox poisoned")?.replace(owned).is_some();
        self.s.update(|s|{s.accepted+=1;s.overwritten+=overwritten as u64;s.capture_cpu=now.elapsed().as_secs_f64()*1000.0;s.capture_gpu=ms;});
        Ok(())
    }
}
impl Drop for Handler{fn drop(&mut self){unsafe{(self.s.api.producer_destroy)(self.producer as Ptr)}}}
fn sample_latest(s:&Shared)->Option<GpuFrame>{s.latest.lock().ok()?.take()}
fn half_gap(a:Instant,b:Instant)->Duration{(b.saturating_duration_since(a)/2).clamp(Duration::from_millis(5),Duration::from_millis(50))}
fn output(s:&Shared,control_finished:impl Fn()->bool)->Result<(),String>{
    let mut engine:Option<Engine>=None;
    let mut size=[0,0];
    let mut previous:Option<Instant>=None;
    let mut last_present:Option<Instant>=None;
    let mut shown=false;
    let mut log_at=Instant::now();let mut counts=[0u64;3];
    while !s.stopped(){
        if control_finished(){return Err("WGC stopped unexpectedly".into());}
        if log_at.elapsed()>=Duration::from_secs(1){
            let elapsed=log_at.elapsed().as_secs_f64();
            if let Some(e)=&engine{let [a,b]=e.metrics();s.update(|st|{st.flow_gpu=a;st.warp_gpu=b;});}
            if let Ok(mut st)=s.stats.lock(){
                st.capture_fps=(st.captured-counts[0]) as f64/elapsed;
                st.real_fps=(st.real-counts[1]) as f64/elapsed;
                st.mid_fps=(st.mid-counts[2]) as f64/elapsed;
                counts=[st.captured,st.real,st.mid];
                logging::write(&format!("capture_fps={:.1} real_present_fps={:.1} mid_present_fps={:.1} generated={} captured_gpu={} dropped={} overwritten={} capture_host_ms={:.2} capture_gpu_ms={:.2} census_flow_gpu_ms={:.2} median_warp_gpu_ms={:.2} present_copy_gpu_ms={:.2} present_host_ms={:.2} active={} status={}",
                    st.capture_fps,st.real_fps,st.mid_fps,st.generated,st.accepted,st.dropped,st.overwritten,st.capture_cpu,st.capture_gpu,st.flow_gpu,st.warp_gpu,st.present_gpu,st.present_host,st.active,st.status));
            }
            log_at=Instant::now();
        }
        if let Some(e)=&engine{
            match e.poll(){
                -1=>return Ok(()),x if x<0=>return Err("Overlay poll failed".into()),
                0=>{e.reset();previous=None;shown=false;s.clear();s.update(|st|st.active=false);thread::sleep(Duration::from_millis(4));continue;}
                _=>{}
            }
        }
        // Hide rather than leave a stale overlay covering the real game.
        if shown&&last_present.is_some_and(|t|t.elapsed()>s.interval.mul_f64(2.5)){
            if let Some(e)=&engine{e.reset();}
            shown=false;previous=None;s.update(|st|{st.active=false;st.status="Waiting for fresh GPU frames".into();});
        }
        let Some(frame)=sample_latest(s) else{thread::sleep(Duration::from_millis(1));continue;};
        let max_age=s.interval.mul_f64(3.0).clamp(Duration::from_millis(50),Duration::from_millis(140));
        if frame.arrival.elapsed()>max_age{s.update(|st|st.dropped+=1);continue;}
        if engine.is_none()||size!=frame.size{
            engine=None;previous=None;shown=false;size=frame.size;
            engine=Some(Engine::new(&frame,s)?);
            if frame.arrival.elapsed()>max_age{continue;}
        }
        let e=engine.as_ref().unwrap();
        if previous.is_some_and(|a|frame.arrival.saturating_duration_since(a)>s.interval.mul_f64(3.0)){
            e.reset();previous=None;shown=false;
        }
        let prev=previous;
        let submitted=e.submit(&frame);
        if submitted==3{s.update(|st|st.dropped+=1);continue;}
        if submitted<0{return Err(format!("GPU submit failed: {submitted}"));}
        if submitted==1{previous=Some(frame.arrival);continue;}
        if submitted!=2{continue;}
        let Some(a)=prev else{e.reset();previous=None;shown=false;continue;};
        // GPU work submitted; completion is counted only once the event is ready and a midpoint can be presented.
        let gap=half_gap(a,frame.arrival);
        let steps:&[i32]=if shown{&[1,2]}else{&[0,1,2]};
        // Carry cadence across pairs instead of restarting the clock at every pair.
        let now=Instant::now();
        let mut due=if shown {last_present.map_or(now,|t| (t+gap).max(now))} else {now};
        let mut success=true;
        for &step in steps{
            while Instant::now()<due&&!s.stopped(){
                match e.poll(){
                    -1=>return Ok(()),
                    x if x<0=>return Err("Overlay poll failed during pacing".into()),
                    0=>{success=false;break;},
                    _=>{}
                }
                thread::sleep(Duration::from_millis(1));
            }
            if !success||s.stopped(){success=false;break;}
            let started=Instant::now();let mut gpu_ms=-1.0;
            loop{
                if s.stopped()||frame.arrival.elapsed()>max_age{success=false;break;}
                let rc=e.draw(step,&mut gpu_ms);
                match rc{
                    1=>{
                        last_present=Some(Instant::now());
                        s.update(|st|{if step==1{st.mid+=1;st.generated+=1;}else{st.real+=1;}st.present_gpu=gpu_ms;st.present_host=started.elapsed().as_secs_f64()*1000.0;st.active=true;st.status="X2 presenting (GPU only)".into();});
                        break;
                    },
                    3=>{thread::sleep(Duration::from_millis(1));},
                    -1=>return Ok(()),
                    0=>{success=false;break;},
                    _=>return Err(format!("Present failed: {rc}")),
                }
            }
            if !success{break;}
            due=last_present.unwrap_or_else(Instant::now)+gap;
        }
        e.advance();
        if success{previous=Some(frame.arrival);shown=true;}
        else{e.reset();previous=None;shown=false;s.update(|st|{st.active=false;st.dropped+=1;st.status="Late frame skipped; game visible".into();});}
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
struct Target{window:Window,pid:u32,title:String}
#[derive(Default)]
struct App{targets:Vec<Target>,selected:Option<usize>,fps:u32,session:Option<(Arc<Shared>,thread::JoinHandle<()>)>,status:String}
impl App{
    fn refresh(&mut self){
        self.targets.clear();self.selected=None;
        match Window::enumerate(){
            Ok(windows)=>{for window in windows{
                let Ok(pid)=window.process_id() else{continue};if pid==std::process::id(){continue;}
                let Ok(title)=window.title() else{continue};if title.trim().is_empty(){continue;}
                self.targets.push(Target{window,pid,title});
            }self.targets.sort_by(|a,b|a.title.cmp(&b.title));self.status=format!("{} windows",self.targets.len());}
            Err(e)=>self.status=e.to_string(),
        }
    }
    fn start(&mut self){
        let Some(t)=self.selected.and_then(|i|self.targets.get(i)).cloned()else{return;};
        let api=match Api::load(){Ok(a)=>a,Err(e)=>{self.status=e;return;}};
        let s=Arc::new(Shared{api,hwnd:t.window.as_raw_hwnd() as usize,pid:t.pid,interval:Duration::from_secs_f64(1.0/self.fps.max(1) as f64),
            stop:AtomicBool::new(false),latest:Mutex::new(None),stats:Mutex::new(Stats::default())});
        let state=s.clone();
        logging::write(&format!("start HLSL 0.1.1 source_cap={} GPU_ONLY=1",self.fps));
        match thread::Builder::new().name("hlsl-output".into()).spawn(move||{
            let result=run(t.window,state.clone());
            let status=match result{Ok(())=>"Stopped".into(),Err(e)=>format!("Error: {e}")};
            logging::write(&status);state.status(status);state.stop.store(true,Ordering::Release);state.update(|st|st.active=false);
        }){
            Ok(h)=>self.session=Some((s,h)),Err(e)=>self.status=e.to_string(),
        }
    }
}
impl eframe::App for App{
    fn update(&mut self,ctx:&egui::Context,_:&mut eframe::Frame){
        if self.fps==0{self.fps=30;}
        if self.session.as_ref().is_some_and(|(_,h)|h.is_finished()){
            if let Some((s,h))=self.session.take(){let _=h.join();if let Ok(st)=s.stats.lock(){self.status=st.status.clone();}}
        }
        egui::CentralPanel::default().show(ctx,|ui|{
            ui.heading("LarpFG HLSL / 0.1.1 ALPHA");
            ui.label("Independent GPU-only X2 prototype. No RIFE / Vulkan / models.");
            ui.label("Borderless window mode. Ctrl+Shift+F11 stops FG.");
            ui.add_enabled_ui(self.session.is_none(),|ui|{
                if ui.button("Refresh windows").clicked(){self.refresh();}
                let selected=self.selected.and_then(|i|self.targets.get(i)).map_or("Select window",|t|t.title.as_str());
                egui::ComboBox::from_id_salt("target").selected_text(selected).width(380.0).show_ui(ui,|ui|{
                    for(i,t)in self.targets.iter().enumerate(){ui.selectable_value(&mut self.selected,Some(i),&t.title);}
                });
                ui.horizontal(|ui|{ui.label("Source FPS cap:");for fps in [24,30,45,60]{ui.selectable_value(&mut self.fps,fps,fps.to_string());}});
                if ui.add_enabled(self.selected.is_some(),egui::Button::new("Start X2")).clicked(){self.start();}
            });
            if let Some((s,_))=&self.session{
                if ui.button("Stop").clicked(){s.stop.store(true,Ordering::Release);}
                if let Ok(st)=s.stats.lock(){
                    ui.label(&st.status);
                    ui.label(format!("{} | WGC {:.1} | real {:.1} | generated present {:.1} FPS",if st.active{"FG ACTIVE"}else{"FG NOT PRESENTING"},st.capture_fps,st.real_fps,st.mid_fps));
                    ui.label(format!("Completed midpoint presents {} / successfully presented {} | dropped {}",st.generated,st.mid,st.dropped));
                    ui.label(format!("GPU ms: capture {:.2} | Census/Flow {:.2} | Median/Warp {:.2} | copy {:.2}",st.capture_gpu,st.flow_gpu,st.warp_gpu,st.present_gpu));
                    ui.small("Counters are successful Present calls, not verified monitor refreshes. -1 = no timestamp result.");
                }
                ctx.request_repaint_after(Duration::from_millis(100));
            }else{ui.label(&self.status);}
            ui.small("Local diagnostic file: larpfg-hlsl.log");
        });
    }
}
impl Drop for App{fn drop(&mut self){if let Some((s,_))=&self.session{s.stop.store(true,Ordering::Release);}}}
#[cfg(test)]
mod tests{
    use super::*;
    #[test]fn half_gap_is_bounded(){let a=Instant::now();assert_eq!(half_gap(a,a+Duration::from_millis(32)),Duration::from_millis(16));assert_eq!(half_gap(a,a),Duration::from_millis(5));assert_eq!(half_gap(a,a+Duration::from_millis(200)),Duration::from_millis(50));}
}
fn main()->eframe::Result<()>{
    logging::write("LarpFG HLSL 0.1.1 launched");
    eframe::run_native("LarpFG HLSL",eframe::NativeOptions::default(),Box::new(|_|Ok(Box::new(App::default()))))
}
