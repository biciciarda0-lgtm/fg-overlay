//! Persistent in-process RIFE diagnostic. A single worker owns native state.
use eframe::egui;
use std::{
    ffi::{c_char, c_void},
    os::windows::ffi::OsStrExt,
    sync::{Arc, Mutex, Condvar, atomic::{AtomicBool, Ordering}},
    thread,
    time::{Duration, Instant},
};

type Create = unsafe extern "C" fn(*const u16, i32, *mut c_char, i32) -> *mut c_void;
type Process = unsafe extern "C" fn(*mut c_void, *const u8, *const u8, *mut u8, i32, i32, usize) -> i32;
type ScaledProcess = unsafe extern "C" fn(*mut c_void, *const u8, *const u8, *mut u8, i32, i32, usize, i32, i32, *mut f64) -> i32;
type FlowAvailable = unsafe extern "C" fn(*mut c_void) -> i32;
type Destroy = unsafe extern "C" fn(*mut c_void);

pub(crate) struct Native {
    handle: *mut c_void,
    process: Process,
    scaled_process: ScaledProcess,
    flow_available: FlowAvailable,
    destroy: Destroy,
    _library: libloading::Library,
    input_a: Vec<u8>, input_b: Vec<u8>, output: Vec<u8>,
    last_b: Option<Arc<Vec<u8>>>,
    pub convert_ms: f64,
    pub native_ms: f64,
    pub stage_host_ms: [f64;4],
}

impl Native {
    pub(crate) fn new(gpu: i32) -> Result<(Self, String), String> {
        let root = std::env::current_exe().map_err(|e| e.to_string())?
            .parent().ok_or("EXE klasoru bulunamadi")?.to_path_buf();
        let model = root.join("models").join("rife-v4.6");
        for (name, length) in [("flownet.param", 16749), ("flownet.bin", 10614320)] {
            let path = model.join(name);
            if std::fs::metadata(&path).map(|m| m.len()).ok() != Some(length) {
                return Err(format!("Model dosyasi eksik veya hatali: {} (beklenen {} bayt, mevcut {:?})", path.display(), length, std::fs::metadata(&path).ok().map(|m| m.len())));
            }
        }
        // Explicit absolute DLL path; no PATH search for the bridge itself.
        let library = unsafe { libloading::Library::new(root.join("larpfg_rife.dll")) }
            .map_err(|e| format!("RIFE DLL yuklenemedi: {e}. ZIP'in tamamini cikartin; Vulkan surucusunu kontrol edin."))?;
        unsafe {
            let abi = *library.get::<unsafe extern "C" fn() -> i32>(b"lf_abi_version\0").map_err(|e| e.to_string())?;
            if abi() != 2 { return Err("RIFE ABI uyumsuz".into()); }
            let create = *library.get::<Create>(b"lf_create\0").map_err(|e| e.to_string())?;
            let process = *library.get::<Process>(b"lf_interpolate\0").map_err(|e| e.to_string())?;
            let scaled_process = *library.get::<ScaledProcess>(b"lf_interpolate_scaled_rgba\0").map_err(|e| e.to_string())?;
            let flow_available = *library.get::<FlowAvailable>(b"lf_flow_available\0").map_err(|e| e.to_string())?;
            let destroy = *library.get::<Destroy>(b"lf_destroy\0").map_err(|e| e.to_string())?;
            let wide: Vec<u16> = model.as_os_str().encode_wide().chain(Some(0)).collect();
            let mut info = [0u8; 512];
            let handle = create(wide.as_ptr(), gpu, info.as_mut_ptr().cast(), info.len() as i32);
            let end = info.iter().position(|&v| v == 0).unwrap_or(info.len());
            let text = String::from_utf8_lossy(&info[..end]).into_owned();
            if handle.is_null() { return Err(text); }
            Ok((Self { handle, process, scaled_process, flow_available, destroy, _library: library, input_a: Vec::new(), input_b: Vec::new(), output: Vec::new(), last_b: None, convert_ms: 0.0, native_ms: 0.0, stage_host_ms: [-1.0;4] }, text))
        }
    }

    pub(crate) fn has_flow_scale(&self) -> bool { unsafe { (self.flow_available)(self.handle) == 1 } }
    pub(crate) fn interpolate(&mut self, a: &Sample, b: &Sample) -> Result<Vec<u8>, String> {
        self.interpolate_with_limit(a,b,None)
    }
    pub(crate) fn interpolate_with_limit(&mut self, a: &Sample, b: &Sample, limit: Option<[usize;2]>) -> Result<Vec<u8>, String> {
        if a.size != b.size { return Err("Kare boyutlari degisti".into()); }
        let [w, h] = a.size;
        if w == 0 || h == 0 || w > 1920 || h > 1080 { return Err("On izleme boyutu gecersiz".into()); }
        let length = w * h * 3;
        if a.rgba.len() != w*h*4 || b.rgba.len() != w*h*4 { return Err("Kare tamponu gecersiz".into()); }
        self.stage_host_ms = [-1.0;4];
        // Flow Scale accepts WGC's native packed RGBA; no CPU swizzle of either
        // source frame or the output. The old BGR path is retained for the lab.
        if let Some(limit) = limit {
            let [fw,fh] = flow_size([w,h],limit);
            let mut rgba=vec![0u8;w*h*4];
            let started=Instant::now();
            let status=unsafe{(self.scaled_process)(self.handle,a.rgba.as_ptr(),b.rgba.as_ptr(),rgba.as_mut_ptr(),w as i32,h as i32,rgba.len(),fw as i32,fh as i32,self.stage_host_ms.as_mut_ptr())};
            self.native_ms=started.elapsed().as_secs_f64()*1000.0;
            self.convert_ms=0.0;
            self.last_b=None;
            if status!=0 { return Err(format!("RIFE RGBA Flow Scale hatasi: {status}")); }
            return Ok(rgba);
        }
        let conversion_start = Instant::now();
        if self.last_b.as_ref().is_some_and(|last| Arc::ptr_eq(last,&a.rgba)) {
            std::mem::swap(&mut self.input_a,&mut self.input_b);
        } else { rgba_to_bgr_into(&a.rgba, &mut self.input_a); }
        rgba_to_bgr_into(&b.rgba, &mut self.input_b);
        self.last_b = Some(b.rgba.clone());
        self.output.resize(length,0);
        let converted = Instant::now();
        let status = unsafe {
            (self.process)(self.handle,self.input_a.as_ptr(),self.input_b.as_ptr(),self.output.as_mut_ptr(),w as i32,h as i32,length)
        };
        if status != 0 { return Err(format!("RIFE islem hatasi: {status}")); }
        self.native_ms = converted.elapsed().as_secs_f64()*1000.0;
        let after_native = Instant::now();
        let rgba = bgr_to_rgba(&self.output);
        self.convert_ms = (converted.duration_since(conversion_start) + after_native.elapsed()).as_secs_f64()*1000.0;
        Ok(rgba)
    }
}
pub(crate) fn flow_size([w,h]: [usize;2], [lw,lh]: [usize;2]) -> [usize;2] {
    let scale = (lw as f64 / w.max(1) as f64).min(lh as f64 / h.max(1) as f64).min(1.0);
    [((w as f64*scale).floor() as usize).max(1), ((h as f64*scale).floor() as usize).max(1)]
}
impl Drop for Native {
    fn drop(&mut self) { unsafe { (self.destroy)(self.handle) }; }
}

fn rgba_to_bgr_into(input: &[u8], output: &mut Vec<u8>) {
    output.resize(input.len()/4*3,0);
    for (p,q) in input.chunks_exact(4).zip(output.chunks_exact_mut(3)) { q.copy_from_slice(&[p[2],p[1],p[0]]); }
}
#[cfg(test)]
fn rgba_to_bgr(input: &[u8]) -> Vec<u8> { let mut out = Vec::new(); rgba_to_bgr_into(input,&mut out); out }
fn bgr_to_rgba(input: &[u8]) -> Vec<u8> {
    let mut output = Vec::with_capacity(input.len() / 3 * 4);
    for p in input.chunks_exact(3) { output.extend_from_slice(&[p[2], p[1], p[0], 255]); }
    output
}

#[derive(Clone)]
pub struct Sample {
    pub size: [usize; 2],
    pub rgba: Arc<Vec<u8>>,
    pub gpu: Option<Arc<crate::capture_gpu::GpuFrame>>,
    pub arrival: Instant,
}
struct Pair { a: Sample, b: Sample }
struct Output { size: [usize; 2], rgba: Vec<u8>, ms: f64, gap: f64, completed: Instant }

#[derive(Default)]
struct Shared {
    pending: Option<Pair>,
    latest: Option<Output>,
    status: String,
    processed: u64,
    dropped: u64,
    finished: bool,
}
struct Worker {
    shared: Arc<(Mutex<Shared>, Condvar)>,
    stop: Arc<AtomicBool>,
}
impl Worker {
    fn stop(&self) {
        self.stop.store(true, Ordering::Release);
        self.shared.1.notify_all();
    }
}
fn run(worker: &Worker, gpu: i32) -> Result<(), String> {
    let (mut engine, device) = Native::new(gpu)?;
    {
        let mut state = worker.shared.0.lock().map_err(|_| "RIFE mailbox poisoned")?;
        state.status = format!("RIFE v4.6 hazir | Vulkan GPU {device}");
    }
    loop {
        let mut state = worker.shared.0.lock().map_err(|_| "RIFE mailbox poisoned")?;
        while state.pending.is_none() && !worker.stop.load(Ordering::Acquire) {
            state = worker.shared.1.wait_timeout(state, Duration::from_millis(100))
                .map_err(|_| "RIFE mailbox poisoned")?.0;
        }
        if worker.stop.load(Ordering::Acquire) { return Ok(()); }
        let Some(pair) = state.pending.take() else { continue };
        drop(state);
        // Do not process old pairs after a busy phase or loading the model.
        if pair.b.arrival.elapsed() > Duration::from_millis(250) { continue; }
        let started = Instant::now();
        let rgba = engine.interpolate(&pair.a, &pair.b)?;
        let ms = started.elapsed().as_secs_f64() * 1000.0;
        let gap = pair.b.arrival.saturating_duration_since(pair.a.arrival).as_secs_f64() * 1000.0;
        let mut state = worker.shared.0.lock().map_err(|_| "RIFE mailbox poisoned")?;
        if worker.stop.load(Ordering::Acquire) { return Ok(()); }
        state.processed += 1;
        state.latest = Some(Output { size: pair.b.size, rgba, ms, gap, completed: Instant::now() });
    }
}

#[derive(Default)]
pub struct RifeUi {
    gpu: i32,
    manual: bool,
    worker: Option<Worker>,
    previous: Option<Sample>,
    texture: Option<egui::TextureHandle>,
    status: String,
    ms: Option<f64>,
    gap: f64,
    processed: u64,
    dropped: u64,
    finished_at: Option<Instant>,
}
impl RifeUi {
    fn start(&mut self) {
        let shared = Arc::new((Mutex::new(Shared { status: "Vulkan ve model yukleniyor...".into(), ..Default::default() }), Condvar::new()));
        let stop = Arc::new(AtomicBool::new(false));
        let worker = Worker { shared: shared.clone(), stop: stop.clone() };
        let gpu = if self.manual { self.gpu } else { -1 };
        let launch = thread::Builder::new().name("rife-vulkan".into()).spawn(move || {
            let result = run(&worker, gpu);
            if let Ok(mut state) = worker.shared.0.lock() {
                state.finished = true;
                state.status = match result { Ok(()) => "RIFE durduruldu.".into(), Err(e) => format!("RIFE: {e}") };
            }
        });
        match launch {
            Ok(_) => {
                self.worker = Some(Worker { shared, stop });
                self.previous = None;
                self.texture = None;
                self.ms = None;
                self.processed = 0;
                self.dropped = 0;
                self.status = "Vulkan ve model yukleniyor...".into();
            }
            Err(e) => self.status = e.to_string(),
        }
    }
    pub fn busy(&self) -> bool { self.worker.is_some() }
    pub fn gpu_index(&self) -> i32 { if self.manual { self.gpu } else { -1 } }
    pub fn stop(&mut self) {
        if let Some(worker) = &self.worker { worker.stop(); }
        self.previous = None;
    }
    pub fn submit(&mut self, sample: Sample) {
        let Some(worker) = &self.worker else { return };
        if worker.stop.load(Ordering::Acquire) { return; }
        if let Some(a) = self.previous.replace(sample.clone()) {
            if a.size != sample.size || sample.arrival <= a.arrival ||
                sample.arrival.duration_since(a.arrival) > Duration::from_millis(150) { return; }
            if let Ok(mut state) = worker.shared.0.lock() {
                if state.pending.replace(Pair { a, b: sample }).is_some() { state.dropped += 1; }
                worker.shared.1.notify_one();
            }
        }
    }
    pub fn poll(&mut self, ctx: &egui::Context) {
        let Some(worker) = &self.worker else { return };
        let snapshot = worker.shared.0.lock().ok().map(|mut s|
            (s.finished, s.status.clone(), s.processed, s.dropped, s.latest.take()));
        if let Some((finished, status, count, dropped, output)) = snapshot {
            self.status = status;
            self.processed = count;
            self.dropped = dropped;
            if let Some(out) = output {
                let image = egui::ColorImage::from_rgba_unmultiplied(out.size, &out.rgba);
                if let Some(t) = &mut self.texture { t.set(image, egui::TextureOptions::LINEAR); }
                else { self.texture = Some(ctx.load_texture("rife-mid", image, egui::TextureOptions::LINEAR)); }
                self.ms = Some(out.ms);
                self.gap = out.gap;
                self.finished_at = Some(out.completed);
            }
            if finished {
                self.worker = None;
                self.previous = None;
            } else { ctx.request_repaint_after(Duration::from_millis(33)); }
        }
    }
    pub fn controls(&mut self, ui: &mut egui::Ui, capture_active: bool) {
        ui.separator();
        ui.label("RIFE v4.6 | GPU ara kare testi (oyun cikisina FG uygulanmaz)");
        ui.horizontal(|ui| {
            ui.add_enabled_ui(self.worker.is_none(), |ui| {
                ui.checkbox(&mut self.manual, "GPU indeksi sec");
                if self.manual { ui.add(egui::DragValue::new(&mut self.gpu).range(0..=15)); }
            });
            if ui.add_enabled(capture_active && self.worker.is_none(), egui::Button::new("RIFE baslat")).clicked() { self.start(); }
            if ui.add_enabled(self.worker.as_ref().is_some_and(|w| !w.stop.load(Ordering::Acquire)), egui::Button::new("RIFE durdur")).clicked() { self.stop(); }
        });
        ui.label(&self.status);
        if let Some(ms) = self.ms {
            ui.label(format!("Son interpolasyon + renk donusumu: {ms:.2} ms | Kaynak kare araligi: {:.1} ms", self.gap));
        }
        ui.label(format!("Uretilen ara kare: {} | Atlanan bekleyen cift: {}", self.processed, self.dropped));
    }
    pub fn texture(&self) -> Option<&egui::TextureHandle> { self.texture.as_ref() }
}
impl Drop for RifeUi { fn drop(&mut self) { self.stop(); } }

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn flow_size_preserves_aspect_and_never_upscales() {
        assert_eq!(flow_size([1920,1080],[960,540]),[960,540]);
        assert_eq!(flow_size([1600,900],[1280,720]),[1280,720]);
        assert_eq!(flow_size([640,480],[960,540]),[640,480]);
        assert_eq!(flow_size([1920,800],[960,540]),[960,400]);
    }
    #[test]
    fn color_order() {
        let rgba = [10, 20, 30, 0, 40, 50, 60, 1];
        assert_eq!(rgba_to_bgr(&rgba), [30,20,10,60,50,40]);
        assert_eq!(bgr_to_rgba(&rgba_to_bgr(&rgba)), [10,20,30,255,40,50,60,255]);
    }
}
