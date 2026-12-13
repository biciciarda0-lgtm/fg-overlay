//! Real X2 output pipeline. The capture, inference and presentation threads
//! have bounded mailboxes; only successful native Present calls are counted.
use crate::rife::{Native, Sample};
use std::{
    ffi::{c_char, c_void},
    sync::{Arc, Mutex, Condvar, atomic::{AtomicBool, Ordering}},
    thread::{self, JoinHandle},
    time::{Instant, Duration},
};

#[derive(Clone)]
struct Frame { id: u64, sample: Sample }
#[derive(Clone)]
struct Pair { a: Frame, b: Frame }
struct Packet { pair: Pair, mid: Arc<Vec<u8>> }

#[derive(Default)]
struct State {
    sequence: u64,
    last: Option<Frame>,
    pending: Option<Pair>,
    packet: Option<Packet>,
    generated: u64,
    dropped: u64,
    presented_real: u64,
    presented_mid: u64,
    fallback: u64,
    ms: f64,
    gpu: String,
    status: String,
    ready: bool,
    capture_ms: f64,
    present_ms: f64,
    busy: bool,
    skipped_busy: u64,
    skipped_scene: u64,
    skipped_age: u64,
    stale_output: u64,
    stalls: u64,
}

pub struct Sink {
    state: Mutex<State>,
    wake: Condvar,
    stop: AtomicBool,
    foreground: AtomicBool,
    pub interval: Duration,
    pub max_size: [usize; 2],
}
impl Sink {
    fn new(source_fps: u32, max_size: [usize; 2]) -> Self {
        Self {
            state: Mutex::new(State { status: "GPU ve sunum hazirlaniyor...".into(), ..Default::default() }),
            wake: Condvar::new(), stop: AtomicBool::new(false), foreground: AtomicBool::new(false),
            // Tolerance prevents small timing jitter from halving the sampled FPS.
            interval: Duration::from_secs_f64(0.9 / source_fps.max(1) as f64), max_size,
        }
    }
    pub fn stopped(&self) -> bool { self.stop.load(Ordering::Acquire) }
    fn halt(&self, reason: &str) {
        if !self.stop.swap(true, Ordering::AcqRel) {
            if let Ok(mut s) = self.state.lock() { s.status = reason.into(); }
            crate::logging::write(&format!("stop: {reason}"));
        }
        self.wake.notify_all();
    }
    pub fn wants_frame(&self) -> bool {
        !self.stopped() && self.foreground.load(Ordering::Acquire)
    }
    pub fn wants_readback(&self) -> bool {
        if !self.wants_frame() { return false; }
        self.state.lock().map(|mut s| {
            if !s.ready || (s.busy && s.pending.is_some()) { s.skipped_busy += 1; false } else { true }
        }).unwrap_or(false)
    }
    pub fn offer(&self, sample: Sample, capture_ms: f64) {
        if !self.wants_frame() { return; }
        if let Ok(mut s) = self.state.lock() {
            s.capture_ms = capture_ms;
            s.sequence += 1;
            let current = Frame { id: s.sequence, sample };
            if let Some(a) = s.last.replace(current.clone()) {
                let gap = current.sample.arrival.saturating_duration_since(a.sample.arrival);
                if a.sample.size == current.sample.size && !gap.is_zero() && gap <= Duration::from_millis(150) {
                    if s.pending.replace(Pair { a, b: current }).is_some() { s.dropped += 1; }
                    self.wake.notify_one();
                }
            }
        }
    }
    fn deactivate(&self) {
        self.foreground.store(false, Ordering::Release);
        if let Ok(mut s) = self.state.lock() {
            s.last = None; s.pending = None; s.packet = None;
        }
    }
}

// Skip hard scene changes rather than blend unrelated images.
fn scene_cut(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() || a.is_empty() { return true; }
    let mut sum = 0u64;
    let mut count = 0u64;
    for (a,b) in a.chunks_exact(4).zip(b.chunks_exact(4)).step_by(97) {
        for c in 0..3 { sum += a[c].abs_diff(b[c]) as u64; count += 1; }
    }
    count == 0 || sum > 85 * count
}
fn inference(sink: &Sink, gpu: i32) -> Result<(), String> {
    let (mut engine, name) = Native::new(gpu)?;
    crate::logging::write(&format!("Vulkan device: {name}"));
    {
        let mut s = sink.state.lock().map_err(|_| "FG mailbox poisoned")?;
        s.gpu = name; s.ready = true;
        s.status = "RIFE hazir. Oyuna gecin; Ctrl+Shift+F11 durdurur.".into();
    }
    loop {
        let mut state = sink.state.lock().map_err(|_| "FG mailbox poisoned")?;
        while state.pending.is_none() && !sink.stopped() {
            state = sink.wake.wait_timeout(state, Duration::from_millis(50))
                .map_err(|_| "FG mailbox poisoned")?.0;
        }
        if sink.stopped() { return Ok(()); }
        let Some(pair) = state.pending.take() else { continue };
        state.busy = true;
        drop(state);
        let old = !sink.wants_frame() || pair.b.sample.arrival.elapsed() > Duration::from_millis(180);
        let cut = !old && scene_cut(&pair.a.sample.rgba, &pair.b.sample.rgba);
        if old || cut {
            if let Ok(mut s) = sink.state.lock() { s.busy = false; s.dropped += 1; if cut { s.skipped_scene += 1; } else { s.skipped_age += 1; } }
            continue;
        }
        let now = Instant::now();
        let mid = engine.interpolate(&pair.a.sample, &pair.b.sample)?;
        let ms = now.elapsed().as_secs_f64() * 1000.0;
        let mut s = sink.state.lock().map_err(|_| "FG mailbox poisoned")?;
        s.busy = false;
        if sink.stopped() { return Ok(()); }
        if !sink.wants_frame() { continue; }
        s.generated += 1;
        s.ms = ms;
        if s.packet.replace(Packet { pair, mid: Arc::new(mid) }).is_some() { s.dropped += 1; }
    }
}

type Create = unsafe extern "C" fn(usize, u32, *mut c_char, i32) -> *mut c_void;
type Poll = unsafe extern "C" fn(*mut c_void) -> i32;
type FrameFn = unsafe extern "C" fn(*mut c_void, *const u8, i32, i32, usize) -> i32;
type VoidFn = unsafe extern "C" fn(*mut c_void);
struct Presenter {
    handle: *mut c_void, poll_fn: Poll, draw_fn: FrameFn, hide_fn: VoidFn, destroy: VoidFn,
    _library: libloading::Library,
}
impl Presenter {
    fn new(hwnd: usize, pid: u32) -> Result<Self, String> {
        let exe = std::env::current_exe().map_err(|e| e.to_string())?;
        let path = exe.parent().ok_or("EXE path missing")?.join("larpfg_rife.dll");
        let library = unsafe { libloading::Library::new(path) }.map_err(|e| e.to_string())?;
        unsafe {
            let create = *library.get::<Create>(b"lf_present_create\0").map_err(|e| e.to_string())?;
            let poll_fn = *library.get::<Poll>(b"lf_present_poll\0").map_err(|e| e.to_string())?;
            let draw_fn = *library.get::<FrameFn>(b"lf_present_frame\0").map_err(|e| e.to_string())?;
            let hide_fn = *library.get::<VoidFn>(b"lf_present_hide\0").map_err(|e| e.to_string())?;
            let destroy = *library.get::<VoidFn>(b"lf_present_destroy\0").map_err(|e| e.to_string())?;
            let mut info = [0u8;512];
            let handle = create(hwnd, pid, info.as_mut_ptr().cast(), info.len() as i32);
            if handle.is_null() {
                let end = info.iter().position(|&b| b == 0).unwrap_or(info.len());
                return Err(String::from_utf8_lossy(&info[..end]).into_owned());
            }
            Ok(Self { handle, poll_fn, draw_fn, hide_fn, destroy, _library: library })
        }
    }
    fn poll(&self) -> i32 { unsafe { (self.poll_fn)(self.handle) } }
    fn hide(&self) { unsafe { (self.hide_fn)(self.handle) } }
    fn draw(&self, size: [usize;2], pixels: &[u8]) -> i32 {
        unsafe { (self.draw_fn)(self.handle, pixels.as_ptr(), size[0] as i32, size[1] as i32, pixels.len()) }
    }
}
impl Drop for Presenter { fn drop(&mut self) { unsafe { (self.destroy)(self.handle) }; } }

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Step { RealA, Mid, RealB }
// Never display an intermediate after its later real frame has been displayed.
fn plan(last_real: Option<u64>, a: u64, b: u64) -> Vec<Step> {
    if b <= a || last_real.is_some_and(|last| last > a) { return vec![]; }
    if last_real == Some(a) { vec![Step::Mid, Step::RealB] }
    else { vec![Step::RealA, Step::Mid, Step::RealB] }
}
fn half_interval(pair: &Pair) -> Duration {
    (pair.b.sample.arrival.saturating_duration_since(pair.a.sample.arrival) / 2)
        .clamp(Duration::from_millis(5), Duration::from_millis(50))
}
fn output(sink: &Sink, hwnd: usize, pid: u32) -> Result<(), String> {
    let presenter = Presenter::new(hwnd, pid)?;
    let mut last_real = None;
    let mut last_present = Instant::now();
    let mut shown = false;
    let mut next_due = Instant::now();
    let mut stall = false;
    while !sink.stopped() {
        let active = presenter.poll();
        if active < 0 {
            if active == -1 { sink.halt("FG durduruldu (kisayol veya pencere kapandi)."); return Ok(()); }
            return Err("Sunum penceresi hatasi".into());
        }
        if active == 0 {
            if sink.foreground.load(Ordering::Acquire) { sink.deactivate(); }
            last_real = None; shown = false; next_due = Instant::now();
            thread::sleep(Duration::from_millis(8));
            continue;
        }
        sink.foreground.store(true, Ordering::Release);
        let (ready, latest, packet) = {
            let mut s = sink.state.lock().map_err(|_| "FG mailbox poisoned")?;
            (s.ready, s.last.clone(), s.packet.take())
        };
        if !ready { presenter.hide(); thread::sleep(Duration::from_millis(5)); continue; }
        let Some(latest) = latest else { presenter.hide(); shown = false; last_real = None; thread::sleep(Duration::from_millis(2)); continue; };
        if latest.sample.arrival.elapsed() > Duration::from_millis(250) {
            if !stall { if let Ok(mut s) = sink.state.lock() { s.stalls += 1; } stall = true; }
            presenter.hide(); shown = false; last_real = None;
            thread::sleep(Duration::from_millis(5)); continue;
        }
        stall = false;
        let mut delivered = false;
        if let Some(packet) = packet {
            if packet.pair.b.sample.arrival.elapsed() <= Duration::from_millis(200) {
                let steps = plan(last_real, packet.pair.a.id, packet.pair.b.id);
                let interval = half_interval(&packet.pair);
                if !steps.is_empty() {
                    if next_due + interval < Instant::now() { next_due = Instant::now(); }
                    for step in steps {
                        // Present at half the actual source-frame interval, aligned by DXGI vsync.
                        while Instant::now() < next_due && !sink.stopped() {
                            let active = presenter.poll();
                            if active < 0 { sink.halt("FG durduruldu."); return Ok(()); }
                            if active == 0 { sink.deactivate(); break; }
                            thread::sleep(Duration::from_millis(1));
                        }
                        if sink.stopped() { return Ok(()); }
                        if !sink.wants_frame() { break; }
                        let (size, rgba, real) = match step {
                            Step::RealA => (packet.pair.a.sample.size, &*packet.pair.a.sample.rgba, Some(packet.pair.a.id)),
                            Step::Mid => (packet.pair.b.sample.size, &*packet.mid, None),
                            Step::RealB => (packet.pair.b.sample.size, &*packet.pair.b.sample.rgba, Some(packet.pair.b.id)),
                        };
                        let draw_start = Instant::now();
                        let result = presenter.draw(size, rgba);
                        let draw_ms = draw_start.elapsed().as_secs_f64()*1000.0;
                        if result == -1 { sink.halt("FG durduruldu."); return Ok(()); }
                        if result < 0 { return Err("D3D11 Present basarisiz".into()); }
                        if result == 0 { sink.deactivate(); break; }
                        let mut s = sink.state.lock().map_err(|_| "FG mailbox poisoned")?;
                        s.present_ms = draw_ms;
                        if let Some(id) = real { last_real = Some(id); s.presented_real += 1; }
                        else { s.presented_mid += 1; }
                        s.status = "X2 sunum aktif (D3D11)".into();
                        delivered = true;
                        shown = true;
                        last_present = Instant::now();
                        next_due += interval;
                        if next_due + interval < last_present { next_due = last_present; }
                    }
                } else { if let Ok(mut s) = sink.state.lock() { s.stale_output += 1; } }
            } else { if let Ok(mut s) = sink.state.lock() { s.stale_output += 1; } }
        }
        // If inference misses its deadline, show a fresh original, never invent a
        // duplicate/generated count. Once fallback advances, stale pairs are rejected.
        if !delivered && shown && sink.wants_frame() &&
           last_present.elapsed() >= Duration::from_millis(100) &&
           last_real.is_none_or(|id| latest.id > id) {
            let result = presenter.draw(latest.sample.size, &latest.sample.rgba);
            if result == -1 { sink.halt("FG durduruldu."); return Ok(()); }
            if result < 0 { return Err("D3D11 fallback hatasi".into()); }
            if result == 1 {
                last_real = Some(latest.id); last_present = Instant::now();
                next_due = last_present;
                if let Ok(mut s) = sink.state.lock() {
                    s.presented_real += 1; s.fallback += 1;
                    s.status = "RIFE gecikti; orijinal kare gosterildi.".into();
                }
            }
        }
        thread::sleep(Duration::from_millis(1));
    }
    Ok(())
}

pub struct Meter {
    pub status: String, pub gpu: String, pub generated: u64,
    pub real: u64, pub mid: u64, pub dropped: u64, pub fallback: u64, pub ms: f64,
}
pub struct Session {
    pub sink: Arc<Sink>,
    inference: JoinHandle<()>,
    output: JoinHandle<()>,
}
impl Session {
    pub fn start(hwnd: usize, pid: u32, gpu: i32, fps: u32, high: bool) -> Result<Self, String> {
        crate::logging::write(&format!("start source_cap={fps} high_resolution={high} gpu_index={gpu}"));
        let sink = Arc::new(Sink::new(fps, if high { [1920,1080] } else { [1280,720] }));
        let p = sink.clone();
        let output = thread::Builder::new().name("fg-present".into()).spawn(move || {
            if let Err(e) = output(&p, hwnd, pid) { p.halt(&format!("FG sunum: {e}")); }
        }).map_err(|e| e.to_string())?;
        let p = sink.clone();
        let inference = match thread::Builder::new().name("fg-rife".into()).spawn(move || {
            if let Err(e) = inference(&p, gpu) { p.halt(&format!("FG RIFE: {e}")); }
        }) {
            Ok(t) => t,
            Err(e) => { sink.halt("FG is parcacigi baslatilamadi"); return Err(e.to_string()); }
        };
        Ok(Self { sink, inference, output })
    }
    pub fn stop(&self) { self.sink.halt("FG durduruldu."); }
    pub fn finished(&self) -> bool { self.inference.is_finished() && self.output.is_finished() }
    pub fn failed_thread(&self) -> bool { !self.sink.stopped() && (self.inference.is_finished() || self.output.is_finished()) }
    pub fn log_metrics(&self, capture_fps: f64, real: f64, mid: f64) {
        let line = self.sink.state.lock().ok().map(|s| format!("capture_fps={capture_fps:.1} present_real_fps={real:.1} present_mid_fps={mid:.1} readback_resize_ms={:.2} rife_ms={:.2} present_ms={:.2} generated={} dropped={} busy_skips={} scene_skips={} age_skips={} stale_output={} fallback={} stalls={} foreground={} status={}", s.capture_ms,s.ms,s.present_ms,s.generated,s.dropped,s.skipped_busy,s.skipped_scene,s.skipped_age,s.stale_output,s.fallback,s.stalls,self.sink.wants_frame(),s.status));
        if let Some(line) = line { crate::logging::write(&line); }
    }
    pub fn meter(&self) -> Option<Meter> {
        self.sink.state.lock().ok().map(|s| Meter {
            status: s.status.clone(), gpu: s.gpu.clone(), generated: s.generated,
            real: s.presented_real, mid: s.presented_mid, dropped: s.dropped, fallback: s.fallback, ms: s.ms,
        })
    }
}
impl Drop for Session { fn drop(&mut self) { self.stop(); } }

#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn first_pair() { assert_eq!(plan(None, 1, 2), vec![Step::RealA,Step::Mid,Step::RealB]); }
    #[test] fn consecutive_pair() { assert_eq!(plan(Some(2),2,3), vec![Step::Mid,Step::RealB]); }
    #[test] fn stale_pair() { assert!(plan(Some(3),2,3).is_empty()); assert!(plan(Some(4),2,3).is_empty()); }
    #[test] fn scene_detector() { assert!(!scene_cut(&[5,5,5,255],&[10,10,10,255])); assert!(scene_cut(&[0,0,0,255],&[255,255,255,255])); }
}
