#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]
use eframe::egui;
#[cfg(windows)]
mod capture;
#[cfg(windows)]
mod capture_gpu;
#[cfg(windows)]
mod rife;
#[cfg(windows)]
mod fg;
#[cfg(windows)]
mod logging;

use std::{path::{Path, PathBuf}, process::Command, sync::mpsc, time::Instant};

struct App {
    #[cfg(windows)]
    capture: capture::CaptureUi,
    live: bool,
    engine: Option<PathBuf>, model: Option<PathBuf>, a: Option<PathBuf>, b: Option<PathBuf>,
    output: Option<PathBuf>, status: String, rx: Option<mpsc::Receiver<Result<String,String>>>,
    preview: Option<egui::TextureHandle>,
}
impl Default for App {
    fn default() -> Self {
        Self {
            #[cfg(windows)]
            capture: capture::CaptureUi::default(),
            live: true, engine: None, model: None, a: None, b: None,
            output: None, status: String::new(), rx: None, preview: None,
        }
    }
}
fn run(engine: &Path, model: &Path, a: &Path, b: &Path, output: &Path) -> Result<String,String> {
    let start = Instant::now();
    let engine = engine.canonicalize().map_err(|e| e.to_string())?;
    let model = model.canonicalize().map_err(|e| e.to_string())?;
    let a = image::open(a).map_err(|e| e.to_string())?.to_rgb8();
    let b = image::open(b).map_err(|e| e.to_string())?.to_rgb8();
    if a.dimensions() != b.dimensions() { return Err("Kare boyutlari ayni olmali.".into()); }
    let temp = tempfile::tempdir().map_err(|e| e.to_string())?;
    let p0 = temp.path().join("a.png"); let p1 = temp.path().join("b.png"); let p2 = temp.path().join("mid.png");
    a.save(&p0).map_err(|e| e.to_string())?; b.save(&p1).map_err(|e| e.to_string())?;
    let mut cmd = Command::new(&engine);
    cmd.arg("-0").arg(&p0).arg("-1").arg(&p1).arg("-o").arg(&p2).arg("-m").arg(&model);
    #[cfg(windows)] { use std::os::windows::process::CommandExt; cmd.creation_flags(0x08000000); }
    let result = cmd.output().map_err(|e| e.to_string())?;
    if !result.status.success() { return Err(format!("RIFE: {}\n{}", result.status, String::from_utf8_lossy(&result.stderr))); }
    let mid = image::open(&p2).map_err(|e| e.to_string())?.to_rgb8();
    if mid.dimensions() != a.dimensions() { return Err("RIFE cikis boyutu hatali.".into()); }
    mid.save_with_format(output, image::ImageFormat::Png).map_err(|e| e.to_string())?;
    Ok(format!("{} x {} | Toplam sure: {:.1} ms (surec baslatma ve disk dahil)", a.width(), a.height(), start.elapsed().as_secs_f64()*1000.0))
}
fn pick(ui: &mut egui::Ui, label: &str, path: &mut Option<PathBuf>, folder: bool) {
    ui.horizontal(|ui| { if ui.button(label).clicked() { let d = rfd::FileDialog::new(); let p = if folder { d.pick_folder() } else { d.pick_file() }; if p.is_some() { *path = p; } } ui.label(path.as_ref().map(|p| p.display().to_string()).unwrap_or_else(|| "Secilmedi".into())); });
}
impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        if let Some(rx) = &self.rx { match rx.try_recv() { Ok(r) => { self.rx = None; match r { Ok(s) => { self.status = s; if let Some(p) = &self.output { if let Ok(img) = image::open(p) { let img = img.to_rgba8(); self.preview = Some(ctx.load_texture("mid", egui::ColorImage::from_rgba_unmultiplied([img.width() as usize,img.height() as usize],img.as_raw()), Default::default())); } } }, Err(e) => self.status = e } }, Err(mpsc::TryRecvError::Disconnected) => { self.rx = None; self.status = "Islem sonlandi.".into(); }, _ => ctx.request_repaint_after(std::time::Duration::from_millis(100)) } }
        #[cfg(windows)]
        self.capture.poll(ctx);
        egui::CentralPanel::default().show(ctx, |ui| {
            ui.heading("LarpFG Reborn / 0.10.0");
            ui.horizontal(|ui| {
                ui.selectable_value(&mut self.live, false, "RIFE laboratuvari");
                ui.selectable_value(&mut self.live, true, "FG X2");
            });
            ui.separator();
            if self.live {
                #[cfg(windows)]
                self.capture.ui(ui);
                #[cfg(not(windows))]
                ui.label("Canli yakalama sadece Windows sisteminde kullanilabilir.");
                return;
            }
            #[cfg(windows)]
            self.capture.stop();
            ui.label("RIFE Vulkan - ara kare kalite laboratuvari"); ui.separator();
            ui.add_enabled_ui(self.rx.is_none(), |ui| {
                pick(ui,"RIFE EXE", &mut self.engine,false); pick(ui,"Model klasoru", &mut self.model,true); pick(ui,"Kare A", &mut self.a,false); pick(ui,"Kare B", &mut self.b,false);
                if ui.button("Ara kare olustur (X2)").clicked() { if let (Some(e),Some(m),Some(a),Some(b)) = (self.engine.clone(),self.model.clone(),self.a.clone(),self.b.clone()) { if let Some(o) = rfd::FileDialog::new().set_file_name("mid.png").add_filter("PNG", &["png"]).save_file() { let o = o.with_extension("png"); if o == a || o == b { self.status = "Kaynak kareyi ezmeyin.".into(); return; } self.output = Some(o.clone()); self.preview = None; let (tx,rx) = mpsc::channel(); self.rx = Some(rx); self.status = "Isleniyor...".into(); std::thread::spawn(move || { let _ = tx.send(run(&e,&m,&a,&b,&o)); }); } } else { self.status = "Tum girdileri secin.".into(); } }
            });
            ui.separator(); ui.label(&self.status); if let Some(t) = &self.preview { let size = t.size_vec2(); let scale = (ui.available_width()/size.x).min(ui.available_height().max(1.0)/size.y).min(1.0); ui.image((t.id(),size*scale)); }
        });
    }
}
fn main() -> eframe::Result<()> { #[cfg(windows)] crate::logging::write("LarpFG v0.10.0 launched"); eframe::run_native("LarpFG Reborn", eframe::NativeOptions::default(), Box::new(|_| Ok(Box::new(App::default())))) }
