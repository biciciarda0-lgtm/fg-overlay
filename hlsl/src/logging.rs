//! Bounded asynchronous diagnostic log; no frame contents and no file IO on the live loop.
use std::{
    io::Write, fs::OpenOptions, path::Path,
    sync::{OnceLock, atomic::{AtomicU64, Ordering}, mpsc::{self, SyncSender, TrySendError}},
    time::{Duration, SystemTime, UNIX_EPOCH},
};
const MAX: u64 = 10_000_000;
const CAPACITY: usize = 128;
enum Message { Line(String), Flush(SyncSender<()>) }
static LOGGER: OnceLock<Option<SyncSender<Message>>> = OnceLock::new();
static DROPPED: AtomicU64 = AtomicU64::new(0);

fn append(path: &Path, line: &str) {
    if std::fs::metadata(path).map(|m| m.len().saturating_add(line.len() as u64) > MAX).unwrap_or(false) {
        if std::fs::remove_file(path).is_err() { return; }
    }
    if let Ok(mut file) = OpenOptions::new().create(true).append(true).open(path) {
        let _ = file.write_all(line.as_bytes());
    }
}
fn sender() -> Option<&'static SyncSender<Message>> {
    LOGGER.get_or_init(|| {
        let (tx, rx) = mpsc::sync_channel::<Message>(CAPACITY);
        std::thread::Builder::new().name("hlsl-log".into()).spawn(move || {
            let Ok(exe) = std::env::current_exe() else { return };
            let Some(root) = exe.parent() else { return };
            let path = root.join("larpfg-hlsl.log");
            while let Ok(message) = rx.recv() {
                let dropped = DROPPED.swap(0, Ordering::Relaxed);
                if dropped != 0 { append(&path, &format!("diagnostic_log_dropped={dropped}\n")); }
                match message {
                    Message::Line(line) => append(&path, &line),
                    Message::Flush(ack) => { let _ = ack.try_send(()); }
                }
            }
        }).ok().map(|_| tx)
    }).as_ref()
}
fn format_line(message: &str) -> String {
    let now = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
    format!("{}.{:03} {}\n", now.as_secs(), now.subsec_millis(), message.replace(['\r', '\n'], " "))
}
pub fn write(message: &str) {
    let Some(tx) = sender() else { return };
    if let Err(TrySendError::Full(_)) = tx.try_send(Message::Line(format_line(message))) {
        DROPPED.fetch_add(1, Ordering::Relaxed);
    }
}
/// Call only once the live session has stopped. Never block a rendering loop.
pub fn flush_on_stop() {
    if let Some(Some(tx)) = LOGGER.get() {
        let (ack, rx) = mpsc::sync_channel(1);
        if tx.try_send(Message::Flush(ack)).is_ok() {
            let _ = rx.recv_timeout(Duration::from_millis(250));
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn diagnostic_record_is_single_line() {
        let line = format_line("a\r\nb");
        assert!(line.ends_with(" a  b\n"));
        assert_eq!(line.lines().count(), 1);
    }
    #[test]
    fn bounded_queue_reports_overload_without_waiting() {
        let (tx, rx) = mpsc::sync_channel(1);
        assert!(tx.try_send(Message::Line("first".into())).is_ok());
        assert!(matches!(tx.try_send(Message::Line("second".into())), Err(TrySendError::Full(_))));
        assert!(matches!(rx.try_recv(), Ok(Message::Line(s)) if s == "first"));
    }
}

/// All counters are monotonically increasing within one capture session.
/// Rates are observed host-side Presents/captures, not measured display FPS.
pub const COUNTERS: [&str; 34] = [
    "captured", "accepted", "real_presents", "mid_presents_incl_duplicates",
    "limited", "capture_drops", "overwritten", "mid_skips", "real_skips",
    "gpu_busy", "mid_gpu_wait", "present_busy", "budget_skips", "deadline_skips",
    "tier_switches", "engine_rebuilds", "real_slots", "mid_slots",
    "mid_dispatches", "probe_dispatches", "output_slot_busy", "mid_expired_after_dispatch",
    "pending_reseeds", "superseded_before_dispatch", "stale_captures",
    "real_busy_attempts", "mid_busy_attempts", "native_submit_late",
    "real_credit_miss", "mid_credit_miss", "real_still_drawing", "mid_still_drawing",
    "credit_wakes", "real_native_expired",
];
const SUMMARY_SECONDS: f64 = 10.0;
const EVENT_SECONDS: f64 = 3.0;
type Counts = [u64; COUNTERS.len()];

// First 20 entries match native/engine.cpp Stage. Negative means no
// observation for this attempt. Host times overlap and must not be summed.
pub const NATIVE: usize = 20;
pub type Trace = [f64; NATIVE];
const NAMES: [&str; NATIVE + 3] = [
    "capture_lock_wait", "capture_lock_hold", "capture_setup", "capture_copy",
    "capture_flush", "capture_gpu_fresh", "submit_lock_wait", "submit_lock_hold",
    "compute_flush", "present_lock_wait", "present_lock_hold", "get_buffer",
    "present_setup", "present_copy", "present_gpu_fresh", "present_call",
    "credit_check", "event_check", "metrics_lock_wait", "metrics_lock_hold",
    "credit_wait", "drawing_backoff", "gpu_query_wait",
];
#[derive(Default, Clone, Copy)]
struct Measure { n: u64, sum: f64, peak: f64 }
impl Measure {
    fn push(&mut self, ms: f64) {
        if ms.is_finite() && ms >= 0. {
            self.n += 1;
            self.sum += ms;
            self.peak = self.peak.max(ms);
        }
    }
}
#[derive(Default)]
pub struct PathStats([Measure; NAMES.len()]);
impl PathStats {
    pub fn observe(&mut self, values: &Trace) {
        for (m, &v) in self.0.iter_mut().zip(values) { m.push(v); }
    }
    pub fn sleep(&mut self, kind: crate::scheduler::Sleep, duration: Duration) {
        use crate::scheduler::Sleep::*;
        let i = match kind { Credit => 0, Drawing => 1, Query => 2, Idle => return };
        self.0[NATIVE + i].push(duration.as_secs_f64() * 1000.);
    }
    fn merge(&mut self, other: &Self) {
        for (m, v) in self.0.iter_mut().zip(&other.0) {
            m.n += v.n;
            m.sum += v.sum;
            m.peak = m.peak.max(v.peak);
        }
    }
    fn describe(&self, out: &mut String) {
        for (name, m) in NAMES.into_iter().zip(&self.0) {
            if m.n == 0 { out.push_str(&format!(" {name}_n=0")); }
            else { out.push_str(&format!(" {name}_n/avg/max_ms={}/{:.4}/{:.4}", m.n, m.sum / m.n as f64, m.peak)); }
        }
    }
}

pub struct Snapshot {
    pub path: PathStats,
    pub counts: Counts,
    pub peaks: [f64; 3],
    pub active: bool,
    pub tier: &'static str,
    pub status: String,
    pub detail: String,
}
#[derive(Clone, Copy, Default)]
struct StageStats {
    n: u64,
    sum: [f64; 8],
    max: [f64; 8],
}
impl StageStats {
    fn add(&mut self, ms: [f64; 7]) {
        self.n += 1;
        let total: f64 = ms.iter().sum();
        for (i, v) in ms.into_iter().chain(std::iter::once(total)).enumerate() {
            self.sum[i] += v;
            self.max[i] = self.max[i].max(v);
        }
    }
    fn describe(&self, tier: usize) -> String {
        let name = ["quality", "balanced", "performance"][tier];
        let mut out = format!(" gpu_tier_{name}_observed_pairs={}", self.n);
        if self.n == 0 { return out; }
        for (i, stage) in ["census", "global", "match", "median_scene", "detail", "hud", "warp", "total"].into_iter().enumerate() {
            if (i == 4 && tier == 2) || (i == 5 && tier != 0) { continue; }
            out.push_str(&format!(" {name}_{stage}_avg/max_ms={:.3}/{:.3}", self.sum[i] / self.n as f64, self.max[i]));
        }
        out
    }
}
struct Window {
    path: PathStats,
    seconds: f64,
    counts: Counts,
    peaks: [f64; 3],
    min: [f64; 5],
    max: [f64; 5],
    rate_samples: u64,
    changes: u64,
    stages: [StageStats; 3],
    invalid_pairs: u64,
}
impl Default for Window {
    fn default() -> Self {
        Self { path: PathStats::default(), seconds: 0., counts: [0; COUNTERS.len()], peaks: [0.; 3],
            min: [f64::INFINITY; 5], max: [0.; 5], rate_samples: 0, changes: 0,
            stages: [StageStats::default(); 3], invalid_pairs: 0 }
    }
}
fn rate_counts(c: Counts) -> [u64; 5] { [c[0], c[1], c[2], c[3], c[2].saturating_add(c[3])] }
impl Window {
    fn add(&mut self, dt: f64, delta: Counts, peaks: [f64; 3], changed: bool, sample: Option<&crate::timing::ComputeSample>) {
        self.seconds += dt;
        for (n, d) in self.counts.iter_mut().zip(delta) { *n = n.saturating_add(d); }
        for (p, v) in self.peaks.iter_mut().zip(peaks) { *p = (*p).max(v); }
        self.changes += changed as u64;
        // Tiny partial intervals at Stop contribute to averages and counts, not extrema.
        if dt >= 0.5 {
            self.rate_samples += 1;
            for (i, n) in rate_counts(delta).into_iter().enumerate() {
                let fps = n as f64 / dt;
                self.min[i] = self.min[i].min(fps);
                self.max[i] = self.max[i].max(fps);
            }
        }
        if let Some(sample) = sample {
            if sample.totals()[0] >= 0.0 { self.stages[sample.tier as usize].add(sample.ms); }
            else { self.invalid_pairs += 1; }
        }
    }
    fn describe(&self, label: &str) -> String {
        let mut out = format!("{label} duration_s={:.3} rate_samples={} state_changes={}", self.seconds, self.rate_samples, self.changes);
        for (i, (name, n)) in ["capture", "accepted", "real_present", "mid_present", "total_present"].into_iter().zip(rate_counts(self.counts)).enumerate() {
            let avg = if self.seconds > 0.0 { n as f64 / self.seconds } else { 0.0 };
            out.push_str(&format!(" {name}_fps={avg:.2}"));
            if self.rate_samples > 0 { out.push_str(&format!(" {name}_fps_min/max={:.2}/{:.2}", self.min[i], self.max[i])); }
        }
        for (name, n) in COUNTERS.into_iter().zip(self.counts) { out.push_str(&format!(" {name}={n}")); }
        out.push_str(&format!(" capture_peak_ms={:.2} present_peak_ms={:.2} max_present_gap_ms={:.2} invalid_observed_gpu_pairs={}",
            self.peaks[0], self.peaks[1], self.peaks[2], self.invalid_pairs));
        // Tier-specific statistics are based only on distinct batches observed by the
        // one-second sampler, not every GPU pair. Never mix tiers or repeat stale IDs.
        self.path.describe(&mut out);
        for (tier, stages) in self.stages.iter().enumerate() {
            out.push_str(&stages.describe(tier));
        }
        out
    }
}
pub struct Report {
    previous: Counts,
    window: Window,
    session: Window,
    state: Option<(bool, &'static str, String)>,
    event_at: f64,
    suppressed: u64,
    last_pair: Option<(u64, u64)>,
}
impl Default for Report {
    fn default() -> Self {
        Self { previous: [0; COUNTERS.len()], window: Window::default(), session: Window::default(),
            state: None, event_at: -EVENT_SECONDS, suppressed: 0, last_pair: None }
    }
}
impl Report {
    /// Keep UI/control sampling independent of disk report cadence.
    pub fn record(&mut self, dt: f64, snap: Snapshot, gpu: Option<&crate::timing::ComputeSample>, final_record: bool) -> Vec<String> {
        let dt = dt.max(0.);
        let delta = std::array::from_fn(|i| snap.counts[i].saturating_sub(self.previous[i]));
        self.previous = snap.counts;
        let sample = gpu.filter(|s| s.id != 0 && self.last_pair != Some((snap.counts[15], s.id)));
        if let Some(s) = sample { self.last_pair = Some((snap.counts[15], s.id)); }
        let state = (snap.active, snap.tier, snap.status);
        let changed = self.state.as_ref() != Some(&state);
        self.window.path.merge(&snap.path);
        self.session.path.merge(&snap.path);
        self.window.add(dt, delta, snap.peaks, changed, sample);
        self.session.add(dt, delta, snap.peaks, changed, sample);
        let mut lines = Vec::new();
        if changed {
            self.state = Some(state);
            if self.session.seconds - self.event_at >= EVENT_SECONDS || final_record {
                lines.push(format!("event elapsed_s={:.3} active={} tier={} status={:?} suppressed_state_changes={}",
                    self.session.seconds, snap.active, snap.tier, self.state.as_ref().unwrap().2, self.suppressed));
                self.event_at = self.session.seconds;
                self.suppressed = 0;
            } else { self.suppressed += 1; }
        }
        if self.window.seconds >= SUMMARY_SECONDS || (final_record && (self.window.seconds > 0. || self.window.counts.iter().any(|n| *n != 0))) {
            lines.push(format!("{} elapsed_s={:.3} active={} tier={} status={:?} {}",
                self.window.describe("window"), self.session.seconds, snap.active, snap.tier, self.state.as_ref().unwrap().2, snap.detail));
            self.window = Window::default();
        }
        if final_record {
            lines.push(format!("{} final_active={} final_tier={} final_status={:?} suppressed_state_changes={} {}",
                self.session.describe("session_summary"), snap.active, snap.tier, self.state.as_ref().unwrap().2, self.suppressed, snap.detail));
        }
        lines
    }
}

#[cfg(test)]
mod report_tests {
    use super::*;
    fn snapshot(n: u64, peak: f64, tier: &'static str) -> Snapshot {
        let mut counts = [0; COUNTERS.len()]; counts[0] = n; counts[2] = n; counts[3] = n / 2;
        Snapshot { path: PathStats::default(), counts, peaks: [peak, peak, peak], active: true, tier, status: "running".into(), detail: "latest=ok".into() }
    }
    #[test]
    fn path_samples_include_only_observations_and_keep_partial_peaks() {
        let mut report = Report::default();
        let mut a = snapshot(1, 0., "balanced");
        let mut values = [-1.; NATIVE];
        values[0] = 3.;
        a.path.observe(&values);
        a.path.sleep(crate::scheduler::Sleep::Credit, Duration::from_millis(4));
        report.record(10., a, None, false);
        let mut b = snapshot(2, 0., "balanced");
        values[0] = 0.;
        b.path.observe(&values);
        let lines = report.record(1., b, None, true);
        assert!(lines[0].contains("credit_wait_n=0"));
        assert!(lines[1].contains("credit_wait_n/avg/max_ms=1/4.0000/4.0000"));
        assert!(lines[1].contains("capture_lock_wait_n/avg/max_ms=2/1.5000/3.0000"));
        assert!(lines[1].contains("present_call_n=0"));
    }
    #[test]
    fn ten_second_summary_and_final_partial_keep_deltas_and_peaks() {
        let mut r = Report::default();
        for i in 1..=9 {
            let lines = r.record(1., snapshot(i * 60, if i == 3 { 99. } else { 2. }, "balanced"), None, false);
            assert_eq!(lines.len(), if i == 1 {1} else {0});
        }
        let lines = r.record(1., snapshot(600, 2., "balanced"), None, false);
        assert_eq!(lines.len(), 1);
        assert!(lines[0].contains("duration_s=10.000"));
        assert!(lines[0].contains("total_present_fps=90.00"));
        assert!(lines[0].contains("capture_peak_ms=99.00"));
        let lines = r.record(0.25, snapshot(615, 3., "balanced"), None, true);
        assert_eq!(lines.len(), 2);
        assert!(lines[0].contains("captured=15 "));
        assert!(lines[1].contains("captured=615 "));
        assert!(lines[1].contains("rate_samples=10 "));
    }
    #[test]
    fn state_flaps_are_rate_limited() {
        let mut r = Report::default();
        for (i, tier) in ["balanced","quality","balanced","quality"].into_iter().enumerate() {
            let lines = r.record(1., snapshot(i as u64, 1., tier), None, false);
            assert_eq!(lines.len(), if i == 0 || i == 3 {1} else {0});
            if i == 3 { assert!(lines[0].contains("suppressed_state_changes=2")); }
        }
    }
    #[test]
    fn gpu_pairs_are_unique_per_engine_and_tier() {
        let mut r = Report::default();
        let sample = crate::timing::ComputeSample { id: 10, tier: 1, ms: [1.; 7] };
        for i in 1..=3 {
            let mut snap = snapshot(i, 1., "balanced");
            snap.counts[15] = if i == 3 {1} else {0};
            r.record(1., snap, Some(&sample), false);
        }
        let lines = r.record(0., snapshot(3, 1., "balanced"), None, true);
        assert!(lines.last().unwrap().contains("gpu_tier_balanced_observed_pairs=2"));
        assert!(lines.last().unwrap().contains("balanced_total_avg/max_ms=7.000/7.000"));
    }
}
