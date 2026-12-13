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
}

type Mailbox = Arc<Mutex<Shared>>;

// Downsample for the diagnostic display only. Respect D3D row pitch and
// ignore window alpha; captured RGB is displayed against an opaque background.
fn preview_rgba(raw: &[u8], width: usize, height: usize, pitch: usize)
    -> Result<([usize; 2], Vec<u8>), String>
{
    let row = width.checked_mul(4).ok_or("Invalid frame width")?;
    let required = pitch.checked_mul(height).ok_or("Invalid frame size")?;
    if width == 0 || height == 0 || pitch < row || raw.len() < required {
        return Err("Invalid capture buffer dimensions".into());
    }
    let scale = (MAX_WIDTH as f64 / width as f64)
        .min(MAX_HEIGHT as f64 / height as f64).min(1.0);
    let w = ((width as f64 * scale).floor() as usize).max(1);
    let h = ((height as f64 * scale).floor() as usize).max(1);
    let mut rgba = Vec::with_capacity(w * h * 4);
    for y in 0..h {
        let src_y = y * height / h;
        let line = &raw[src_y * pitch..src_y * pitch + row];
        for x in 0..w {
            let i = (x * width / w) * 4;
            rgba.extend_from_slice(&[line[i], line[i + 1], line[i + 2], 255]);
        }
    }
    Ok(([w, h], rgba))
}

struct Handler {
    shared: Mailbox,
    last_preview: Option<Instant>,
}

impl GraphicsCaptureApiHandler for Handler {
    type Flags = Mailbox;
    type Error = String;

    fn new(ctx: Context<Self::Flags>) -> Result<Self, Self::Error> {
        Ok(Self { shared: ctx.flags, last_preview: None })
    }

    fn on_frame_arrived(&mut self, frame: &mut Frame<'_>, _: InternalCaptureControl)
        -> Result<(), Self::Error>
    {
        let arrival = Instant::now();
        let width = frame.width() as usize;
        let height = frame.height() as usize;
        // Count all delivered WGC frames, not just preview samples.
        {
            let mut shared = self.shared.lock().map_err(|_| "Capture mailbox poisoned")?;
            shared.captured += 1;
            shared.source = [width, height];
            shared.arrival = Some(arrival);
        }
        if width == 0 || height == 0 {
            return Ok(());
        }
        if self.last_preview.is_some_and(|t| arrival.duration_since(t) < PREVIEW_INTERVAL) {
            return Ok(());
        }
        self.last_preview = Some(arrival);
        let mut buffer = frame.buffer().map_err(|e| e.to_string())?;
        let pitch = buffer.row_pitch() as usize;
        let (size, rgba) = preview_rgba(buffer.as_raw_buffer(), width, height, pitch)?;
        drop(buffer);
        let processing_ms = arrival.elapsed().as_secs_f64() * 1000.0;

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
        let settings = Settings::new(
            target.window,
            CursorCaptureSettings::Default,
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

    fn start(&mut self) {
        let Some(target) = self.selected.and_then(|i| self.targets.get(i)).cloned() else {
            return;
        };
        let shared = Arc::new(Mutex::new(Shared::default()));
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
                self.rife.submit(crate::rife::Sample { size: preview.size, rgba: rgba.clone(), arrival: preview.arrival });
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
                    "Canli yakalama (FG kapali).".into()
                };
            }
        }
        if let Some(result) = finished {
            self.status = match result {
                Ok(()) => "Yakalama sona erdi.".into(),
                Err(e) => format!("Yakalama hatasi: {e}"),
            };
            self.rife.stop();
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
        ui.heading("Canli pencere yakalama");
        ui.label("Windows Graphics Capture | Sadece on izleme, frame generation yok.");
        ui.add_enabled_ui(self.session.is_none(), |ui| {
            if ui.button("Pencereleri yenile").clicked() { self.refresh(); }
            let label = self.selected.and_then(|i| self.targets.get(i))
                .map_or("Pencere secin", |target| target.label.as_str());
            egui::ComboBox::from_id_salt("capture-target")
                .selected_text(label).width(420.0).show_ui(ui, |ui| {
                    for (i, target) in self.targets.iter().enumerate() {
                        ui.selectable_value(&mut self.selected, Some(i), &target.label);
                    }
                });
            if ui.add_enabled(self.selected.is_some(), egui::Button::new("Yakalamayi baslat")).clicked() {
                self.start();
            }
        });
        if ui.add_enabled(self.session.as_ref().is_some_and(|s| !s.stopping),
                         egui::Button::new("Durdur")).clicked() {
            self.stop();
        }
        ui.label(&self.status);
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
        ui.small("WGC FPS, oyunun kendi render FPS olcumu degildir. On izleme 30 FPS / 720p ile sinirlidir.");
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
