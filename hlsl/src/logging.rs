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
    let seconds = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs();
    format!("{seconds} {}\n", message.replace(['\r', '\n'], " "))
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
