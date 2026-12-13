//! Window capture diagnostic, deliberately independent of the offline RIFE lab.
use eframe::egui;
use std::{
    sync::{mpsc, Arc, Mutex},
    thread,
    time::{Duration, Instant},
};
use windows_capture::{
    capture::{Context, GraphicsCaptureApiHandler},
    frame::Frame,
    graphics_capture_api::InternalCaptureControl,
    settings::{
        ColorFormat, CursorCaptureSettings, DirtyRegionSettings, DrawBorderSettings,
        MinimumUpdateIntervalSettings, SecondaryWindowSettings, Settings,
    },
    window::Window,
};

const PREVIEW_INTERVAL: Duration = Duration::from_millis(33);
const MAX_WIDTH: usize = 1280;
const MAX_HEIGHT: usize = 720;

struct Preview {
    size: [usize; 2],
    rgba: Vec<u8>,
    processing_ms: f64,
    arrival: Instant,
}

#[derive(Default)]
struct Shared {
    captured: u64,
    produced: u64,
    overwritten: u64,
    source: [usize; 2],
    arrival: Option<Instant>,
    latest: Option<Preview>,
    fg: Option<Arc<crate::fg::Sink>>,
}

type Mailbox = Arc<Mutex<Shared>>;

// Downsample for the diagnostic display only. Respect D3D row pitch and
// ignore window alpha; captured RGB is displayed against an opaque background.
fn preview_rgba(raw: &[u8], width: usize, height: usize, pitch: usize)
    -> Result<([usize; 2], Vec<u8>), String>
{
    rgba_with_limit(raw, width, height, pitch, [MAX_WIDTH, MAX_HEIGHT])
}

fn scaled_size(width: usize, height: usize, limit: [usize;2]) -> [usize;2] {
    let scale = (limit[0] as f64 / width as f64).min(limit[1] as f64 / height as f64).min(1.0);
    [((width as f64 * scale).floor() as usize).max(1), ((height as f64 * scale).floor() as usize).max(1)]
}

fn rgba_with_limit(raw: &[u8], width: usize, height: usize, pitch: usize, limit: [usize;2])
    -> Result<([usize; 2], Vec<u8>), String>
{
    let row = width.checked_mul(4).ok_or("Invalid frame width")?;
    let required = pitch.checked_mul(height).ok_or("Invalid frame size")?;
    if width == 0 || height == 0 || pitch < row || raw.len() < required {
        return Err("Invalid capture buffer dimensions".into());
    }
    let [w,h] = scaled_size(width,height,limit);
    let mut rgba = Vec::with_capacity(w * h * 4);
    if w == width && h == height {
        for line in raw.chunks_exact(pitch).take(height) { rgba.extend_from_slice(&line[..row]); }
        for alpha in rgba.iter_mut().skip(3).step_by(4) { *alpha = 255; }
        return Ok(([w,h],rgba));
    }
    let offsets: Vec<usize> = (0..w).map(|x| (x * width / w)*4).collect();
    for y in 0..h {
        let src_y = y * height / h;
        let line = &raw[src_y * pitch..src_y * pitch + row];
        for &i in &offsets {
            rgba.extend_from_slice(&[line[i], line[i + 1], line[i + 2], 255]);
        }
    }
    Ok(([w, h], rgba))
}

struct Handler {
    shared: Mailbox,
    last_preview: Option<Instant>,
    gpu_readback: Option<crate::capture_gpu::Reader>,
    gpu_failed: bool,
}

impl GraphicsCaptureApiHandler for Handler {
    type Flags = Mailbox;
    type Error = String;

    fn new(ctx: Context<Self::Flags>) -> Result<Self, Self::Error> {
        Ok(Self { shared: ctx.flags, last_preview: None, gpu_readback: None, gpu_failed: false })
    }

    fn on_frame_arrived(&mut self, frame: &mut Frame<'_>, _: InternalCaptureControl)
        -> Result<(), Self::Error>
    {
        let arrival = Instant::now();
        let width = frame.width() as usize;
        let height = frame.height() as usize;
        // Count all delivered WGC frames, not just preview samples.
        let fg = {
            let mut shared = self.shared.lock().map_err(|_| "Capture mailbox poisoned")?;
            shared.captured += 1;
            shared.source = [width, height];
            shared.arrival = Some(arrival);
            shared.fg.clone()
        };
        if width == 0 || height == 0 {
            return Ok(());
        }
        if fg.as_ref().is_some_and(|sink| !sink.wants_frame()) { self.last_preview = None; if let Some(reader) = &mut self.gpu_readback { reader.reset(); } return Ok(()); }
        let interval = fg.as_ref().map_or(PREVIEW_INTERVAL, |sink| sink.interval);
        if self.last_preview.is_some_and(|t| arrival.duration_since(t) < interval) {
            return Ok(());
        }
        if fg.as_ref().is_some_and(|sink| !sink.wants_readback()) { return Ok(()); }
        self.last_preview = Some(arrival);
        let limit = fg.as_ref().map_or([MAX_WIDTH, MAX_HEIGHT], |sink| sink.max_size);
        // The live path resizes on D3D11 and maps only completed staging copies.
        if let Some(sink) = fg.as_ref() {
            if !self.gpu_failed {
                if self.gpu_readback.is_none() {
                    match crate::capture_gpu::Reader::new() {
                        Ok(reader) => { self.gpu_readback = Some(reader); crate::logging::write("capture backend=D3D11 async staging + shared-original candidate"); }
                        Err(e) => { self.gpu_failed = true; crate::logging::write(&format!("capture GPU init failed: {e}; CPU fallback")); }
                    }
                }
                if let Some(reader) = &mut self.gpu_readback {
                    let size = scaled_size(width,height,limit);
                    match reader.read(frame,size,arrival) {
                        Ok(Some((rgba, captured_at, gpu, gpu_ms))) => {
                            let ms = arrival.elapsed().as_secs_f64()*1000.0;
                            if captured_at.elapsed() <= sink.interval.mul_f64(2.5) {
                                sink.offer(crate::rife::Sample { size, rgba: Arc::new(rgba), gpu, arrival: captured_at }, ms, gpu_ms);
                                if let Ok(mut shared) = self.shared.lock() { shared.produced += 1; }
                            } else { sink.capture_pending(); }
                            return Ok(());
                        }
                        Ok(None) => { sink.capture_pending(); return Ok(()); }
                        Err(e) => {
                            crate::logging::write(&format!("capture GPU path failed: {e}; CPU fallback"));
                            self.gpu_failed = true;
                            self.gpu_readback = None;
                        }
                    }
                }
            }
        }
        let mut buffer = frame.buffer().map_err(|e| e.to_string())?;
        let pitch = buffer.row_pitch() as usize;
        let (size, rgba) = rgba_with_limit(buffer.as_raw_buffer(), width, height, pitch, limit)?;
        drop(buffer);
        let processing_ms = arrival.elapsed().as_secs_f64() * 1000.0;

        // Live X2 bypasses egui and delivers directly to the inference/presenter mailbox.
        if let Some(sink) = fg {
            sink.offer(crate::rife::Sample { size, rgba: Arc::new(rgba), gpu: None, arrival }, processing_ms, -1.0);
            if let Ok(mut shared) = self.shared.lock() { shared.produced += 1; }
            return Ok(());
        }
        // Single latest-frame slot: slow UI cannot grow an unbounded queue.
        let mut shared = self.shared.lock().map_err(|_| "Capture mailbox poisoned")?;
        if shared.latest.replace(Preview { size, rgba, processing_ms, arrival }).is_some() {
            shared.overwritten += 1;
        }
        shared.produced += 1;
        Ok(())
    }
}

#[derive(Clone)]
struct Target {
    window: Window,
    pid: u32,
    label: String,
}

enum Event {
    Started,
    Finished(Result<(), String>),
}

fn capture_worker(target: Target, shared: Mailbox, stop: mpsc::Receiver<()>,
                  events: mpsc::Sender<Event>) {
    let result = (|| -> Result<(), String> {
        // Check that the explicitly selected window is still owned by the same process.
        if !target.window.is_valid() || target.window.process_id().ok() != Some(target.pid) {
            return Err("Pencere artik kullanilabilir degil. Listeyi yenileyin.".into());
        }
        let is_fg = shared.lock().map_err(|_| "Capture mailbox poisoned")?.fg.is_some();
        let settings = Settings::new(
            target.window,
            if is_fg { CursorCaptureSettings::WithoutCursor } else { CursorCaptureSettings::Default },
            DrawBorderSettings::Default,
            SecondaryWindowSettings::Default,
            MinimumUpdateIntervalSettings::Default,
            DirtyRegionSettings::Default,
            ColorFormat::Rgba8,
            shared,
        );
        let control = Handler::start_free_threaded(settings).map_err(|e| e.to_string())?;
        let _ = events.send(Event::Started);
        loop {
            if control.is_finished() {
                return control.wait().map_err(|e| e.to_string());
            }
            match stop.recv_timeout(Duration::from_millis(50)) {
                Ok(()) | Err(mpsc::RecvTimeoutError::Disconnected) => {
                    return control.stop().map_err(|e| e.to_string());
                }
                Err(mpsc::RecvTimeoutError::Timeout) => {}
            }
        }
    })();
    let _ = events.send(Event::Finished(result));
}

struct Session {
    stop: mpsc::Sender<()>,
    events: mpsc::Receiver<Event>,
    shared: Mailbox,
    stopping: bool,
}

#[derive(Default)]
pub struct CaptureUi {
    rife: crate::rife::RifeUi,
    fg: Option<crate::fg::Session>,
    fg_fps: u32,
    fg_resolution: u32,
    fg_flow_scale: bool,
    fg_meter: Option<crate::fg::Meter>,
    fg_sample: Option<(Instant,u64,u64)>,
    fg_real_rate: f64,
    fg_mid_rate: f64,
    fg_log_at: Option<Instant>,
    targets: Vec<Target>,
    selected: Option<usize>,
    session: Option<Session>,
    texture: Option<egui::TextureHandle>,
    status: String,
    source: [usize; 2],
    capture_fps: f64,
    preview_fps: f64,
    processing_ms: Option<f64>,
    preview_arrival: Option<Instant>,
    last_arrival: Option<Instant>,
    sample: Option<(Instant, u64, u64)>,
    total: u64,
    overwritten: u64,
}

impl CaptureUi {
    fn refresh(&mut self) {
        self.selected = None;
        self.targets.clear();
        match Window::enumerate() {
            Ok(windows) => {
                for window in windows {
                    let Ok(pid) = window.process_id() else { continue };
                    if pid == std::process::id() { continue; }
                    let Ok(title) = window.title() else { continue };
                    if title.trim().is_empty() { continue; }
                    self.targets.push(Target { window, pid, label: format!("{title} (PID {pid})") });
                }
                self.targets.sort_by(|a, b| a.label.cmp(&b.label));
                self.status = format!("{} pencere bulundu. Bir pencere secin.", self.targets.len());
            }
            Err(e) => self.status = format!("Pencere listesi: {e}"),
        }
    }

    fn start(&mut self) { self.start_capture(None); }

    fn start_fg(&mut self) {
        let Some(target) = self.selected.and_then(|i| self.targets.get(i)).cloned() else { return };
        if self.session.is_some() || self.fg.is_some() || self.rife.busy() { return; }
        let fps = if self.fg_fps == 0 { 30 } else { self.fg_fps };
        match crate::fg::Session::start(target.window.as_raw_hwnd() as usize, target.pid, self.rife.gpu_index(), fps, match self.fg_resolution { 1 => [960,540], 2 => [1920,1080], _ => [1280,720] }, self.fg_flow_scale) {
            Ok(fg) => {
                let sink = fg.sink.clone();
                self.fg = Some(fg);
                self.fg_meter = None;
                self.fg_sample = Some((Instant::now(), 0, 0));
                self.fg_real_rate = 0.0; self.fg_mid_rate = 0.0;
                self.fg_log_at = None;
                self.start_capture(Some(sink));
                if self.session.is_none() { if let Some(fg) = &self.fg { fg.stop(); } }
            }
            Err(e) => self.status = format!("FG baslatilamadi: {e}"),
        }
    }

    fn start_capture(&mut self, fg: Option<Arc<crate::fg::Sink>>) {
        let Some(target) = self.selected.and_then(|i| self.targets.get(i)).cloned() else {
            return;
        };
        let shared = Arc::new(Mutex::new(Shared { fg, ..Default::default() }));
        let (stop, stop_rx) = mpsc::channel();
        let (event_tx, events) = mpsc::channel();
        let worker_shared = shared.clone();
        match thread::Builder::new().name("wgc-session".into()).spawn(move || {
            capture_worker(target, worker_shared, stop_rx, event_tx);
        }) {
            Ok(_) => {
                self.session = Some(Session { stop, events, shared, stopping: false });
                self.texture = None;
                self.source = [0, 0];
                self.capture_fps = 0.0;
                self.preview_fps = 0.0;
                self.processing_ms = None;
                self.preview_arrival = None;
                self.last_arrival = None;
                self.total = 0;
                self.overwritten = 0;
                self.sample = Some((Instant::now(), 0, 0));
                self.status = "WGC baslatiliyor...".into();
            }
            Err(e) => self.status = format!("Yakalama baslatilamadi: {e}"),
        }
    }

    pub fn stop(&mut self) {
        if let Some(fg) = &self.fg { fg.stop(); }
        self.rife.stop();
        if let Some(session) = &mut self.session {
            if !session.stopping {
                session.stopping = true;
                let _ = session.stop.send(());
                self.status = "Durduruluyor...".into();
            }
        }
    }

    pub fn poll(&mut self, ctx: &egui::Context) {
        self.rife.poll(ctx);
        let mut fg_stopped = false;
        let mut fg_finished = false;
        if let Some(fg) = &self.fg {
            if fg.failed_thread() { fg.stop(); }
            if let Some(meter) = fg.meter() {
                if let Some((then, real, mid)) = self.fg_sample {
                    let elapsed = then.elapsed().as_secs_f64();
                    if elapsed >= 0.5 {
                        self.fg_real_rate = (meter.real.saturating_sub(real)) as f64 / elapsed;
                        self.fg_mid_rate = (meter.mid.saturating_sub(mid)) as f64 / elapsed;
                        self.fg_sample = Some((Instant::now(), meter.real, meter.mid));
                    }
                }
                self.fg_meter = Some(meter);
                if self.fg_log_at.is_none_or(|t| t.elapsed() >= Duration::from_secs(1)) {
                    fg.log_metrics(self.capture_fps,self.fg_real_rate,self.fg_mid_rate);
                    self.fg_log_at = Some(Instant::now());
                }
            }
            fg_stopped = fg.sink.stopped();
            fg_finished = fg.finished();
            ctx.request_repaint_after(Duration::from_millis(50));
        }
        if fg_stopped { self.stop(); }
        if fg_finished { self.fg = None; self.fg_real_rate = 0.0; self.fg_mid_rate = 0.0; }
        let Some(session) = &self.session else { return };
        let mut finished = None;
        loop {
            match session.events.try_recv() {
                Ok(Event::Started) => {
                    if !session.stopping { self.status = "Yakalama acik; kare bekleniyor.".into(); }
                }
                Ok(Event::Finished(result)) => {
                    finished = Some(result);
                    break;
                }
                Err(mpsc::TryRecvError::Empty) => break,
                Err(mpsc::TryRecvError::Disconnected) => {
                    finished = Some(Err("Yakalama is parcacigi kapandi.".into()));
                    break;
                }
            }
        }
        let now = Instant::now();
        let snapshot = session.shared.lock().ok().map(|mut shared| (
            shared.captured, shared.produced, shared.overwritten,
            shared.source, shared.arrival, shared.latest.take(),
        ));
        if let Some((count, produced, overwritten, source, arrival, preview)) = snapshot {
            self.total = count;
            self.overwritten = overwritten;
            self.source = source;
            self.last_arrival = arrival;
            if let Some((then, previous, previous_preview)) = self.sample {
                let elapsed = now.duration_since(then).as_secs_f64();
                if elapsed >= 0.5 {
                    self.capture_fps = (count - previous) as f64 / elapsed;
                    self.preview_fps = (produced - previous_preview) as f64 / elapsed;
                    self.sample = Some((now, count, produced));
                }
            }
            if let Some(preview) = preview {
                let rgba = Arc::new(preview.rgba);
                self.rife.submit(crate::rife::Sample { size: preview.size, rgba: rgba.clone(), gpu: None, arrival: preview.arrival });
                let image = egui::ColorImage::from_rgba_unmultiplied(preview.size, &rgba);
                if let Some(texture) = &mut self.texture {
                    texture.set(image, egui::TextureOptions::LINEAR);
                } else {
                    self.texture = Some(ctx.load_texture("wgc-preview", image, egui::TextureOptions::LINEAR));
                }
                self.processing_ms = Some(preview.processing_ms);
                self.preview_arrival = Some(preview.arrival);
            }
            if count > 0 && !session.stopping {
                self.status = if arrival.is_some_and(|t| t.elapsed() > Duration::from_secs(1)) {
                    "Yeni kare gelmiyor; pencereyi acik tutun.".into()
                } else {
                    if self.fg.is_some() { "X2 yakalama acik".into() } else { "Canli yakalama (FG kapali).".into() }
                };
            }
        }
        if let Some(result) = finished {
            if let Err(ref e) = result { crate::logging::write(&format!("capture error: {e}")); }
            self.status = match result {
                Ok(()) => "Yakalama sona erdi.".into(),
                Err(e) => format!("Yakalama hatasi: {e}"),
            };
            self.rife.stop();
            if let Some(fg) = &self.fg { fg.stop(); }
            self.session = None;
            self.capture_fps = 0.0;
            self.preview_fps = 0.0;
            self.texture = None;
            self.processing_ms = None;
            self.preview_arrival = None;
        } else {
            ctx.request_repaint_after(PREVIEW_INTERVAL);
        }
    }

    pub fn ui(&mut self, ui: &mut egui::Ui) {
        ui.heading("LarpFG X2 - canli oyun cikisi");
        ui.label("Oyunu kenarliksiz pencere modunda acin. FG baslatip oyuna gecin.");
        ui.add_enabled_ui(self.session.is_none() && self.fg.is_none() && !self.rife.busy(), |ui| {
            if ui.button("Pencereleri yenile").clicked() { self.refresh(); }
            let label = self.selected.and_then(|i| self.targets.get(i))
                .map_or("Pencere secin", |target| target.label.as_str());
            egui::ComboBox::from_id_salt("capture-target")
                .selected_text(label).width(420.0).show_ui(ui, |ui| {
                    for (i, target) in self.targets.iter().enumerate() {
                        ui.selectable_value(&mut self.selected, Some(i), &target.label);
                    }
                });
            if self.fg_fps == 0 { self.fg_fps = 30; }
            ui.horizontal(|ui| {
                ui.label("Kaynak FPS siniri:");
                for fps in [24, 30, 45, 60, 72] { ui.selectable_value(&mut self.fg_fps, fps, fps.to_string()); }
            });
            ui.horizontal(|ui| {
                ui.label("RIFE isleme cozunurlugu:");
                ui.selectable_value(&mut self.fg_resolution, 1, "540p Hiz");
                ui.selectable_value(&mut self.fg_resolution, 0, "720p Dengeli");
                ui.selectable_value(&mut self.fg_resolution, 2, "1080p Deneysel");
            });
            ui.checkbox(&mut self.fg_flow_scale, "Flow Scale (deneysel): dusuk cozunurlukte hareket, 1080p ye kadar cikis");
            if self.fg_flow_scale { ui.small("540p veya 720p hareket cozunurlugu onerilir. RIFE RGBA dogrudan GPU'ya yuklenir; RAM aktarimi henuz kalkmadi."); }
            ui.horizontal(|ui| {
                if ui.add_enabled(self.selected.is_some(), egui::Button::new("FG X2 BASLAT")).clicked() { self.start_fg(); }
                if ui.add_enabled(self.selected.is_some(), egui::Button::new("Sadece yakalama testi")).clicked() { self.start(); }
            });
        });
        if ui.add_enabled(self.fg.is_some() || self.session.as_ref().is_some_and(|s| !s.stopping),
                         egui::Button::new("Durdur")).clicked() {
            self.stop();
        }
        ui.label(&self.status);
        ui.strong("Ctrl+Shift+F11: FG durdur");
        ui.small("Otomatik log: EXE yaninda larpfg.log. RIFE gecikirse katman gizlenir; oyun gorunur.");
        if let Some(m) = &self.fg_meter {
            ui.label(&m.status);
            ui.label(format!("Vulkan GPU: {}", m.gpu));
            ui.heading(format!("Sunulan FPS: {:.1} = {:.1} gercek + {:.1} ara", self.fg_real_rate + self.fg_mid_rate, self.fg_real_rate, self.fg_mid_rate));
            ui.label(format!("Sunulan gercek: {} | Sunulan ara: {} | Uretilen ara: {}", m.real, m.mid, m.generated));
            ui.label(format!("RIFE: {:.2} ms | Atlanan: {} | Orijinale donus: {}", m.ms, m.dropped, m.fallback));
            ui.small("Sunulan FPS, basarili DXGI Present cagri hizidir; monitor olcumu veya oyunun render FPS degeri degildir.");
        }
        ui.separator();
        ui.label(format!("WGC kaynak: {} x {} | Yakalama: {:.1} FPS | On izleme: {:.1} FPS",
            self.source[0], self.source[1], self.capture_fps, self.preview_fps));
        ui.label(format!("Alinan kare: {} | UI beklerken degistirilen on izleme: {}",
            self.total, self.overwritten));
        if let Some(ms) = self.processing_ms {
            ui.label(format!("Son GPU okuma + on izleme hazirlama: {ms:.2} ms"));
        }
        if let Some(arrival) = self.preview_arrival {
            ui.label(format!("Son on izleme yasi: {:.0} ms (girdi gecikmesi degil)",
                arrival.elapsed().as_secs_f64() * 1000.0));
        }
        ui.small("WGC FPS, oyunun kendi render FPS olcumu degildir. FG kaynak siniri yukarida secilir.");
        if self.fg.is_some() { return; }
        self.rife.controls(ui, self.session.as_ref().is_some_and(|s| !s.stopping));
        ui.columns(2, |columns| {
            columns[0].label("WGC kaynak (orijinal)");
            columns[1].label("Son uretilen RIFE ara karesi");
            for (column, texture) in columns.iter_mut().zip([self.texture.as_ref(), self.rife.texture()]) {
                if let Some(texture) = texture {
                    let size = texture.size_vec2();
                    let scale = (column.available_width().max(1.0) / size.x)
                        .min(column.available_height().max(1.0) / size.y).min(1.0);
                    column.image((texture.id(), size * scale));
                }
            }
        });
    }
}

impl Drop for CaptureUi {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn padded_rows_and_alpha() {
        let raw = [1, 2, 3, 0, 4, 5, 6, 9, 99, 99, 99, 99,
                   7, 8, 9, 2, 10, 11, 12, 0, 99, 99, 99, 99];
        let (size, data) = preview_rgba(&raw, 2, 2, 12).unwrap();
        assert_eq!(size, [2, 2]);
        assert_eq!(data, vec![1,2,3,255,4,5,6,255,7,8,9,255,10,11,12,255]);
    }

    #[test]
    fn rejects_bad_buffer() {
        assert!(preview_rgba(&[0; 8], 2, 2, 8).is_err());
        assert!(preview_rgba(&[0; 8], 2, 1, 4).is_err());
        assert!(preview_rgba(&[], 0, 1, 0).is_err());
    }

    #[test]
    fn scales_to_preview_limit() {
        let raw = vec![42; 1920 * 1080 * 4];
        let (size, data) = preview_rgba(&raw, 1920, 1080, 1920 * 4).unwrap();
        assert_eq!(size, [1280, 720]);
        assert_eq!(data.len(), 1280 * 720 * 4);
        assert_eq!(&data[..4], &[42, 42, 42, 255]);
    }
}
