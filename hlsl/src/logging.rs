//! Local low-rate diagnostic log; never writes frame contents.
use std::{io::Write, fs::OpenOptions, sync::Mutex, time::{SystemTime,UNIX_EPOCH}};
static LOCK: Mutex<()> = Mutex::new(());
const MAX: u64 = 10_000_000;
pub fn write(message: &str) {
    let Ok(_guard) = LOCK.lock() else { return };
    let Ok(exe) = std::env::current_exe() else { return };
    let Some(root) = exe.parent() else { return };
    let path = root.join("larpfg-hlsl.log");
    let seconds = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs();
    let line = format!("{seconds} {}\n",message.replace(['\r','\n']," "));
    if std::fs::metadata(&path).map(|m| m.len().saturating_add(line.len() as u64) > MAX).unwrap_or(false) {
        if std::fs::remove_file(&path).is_err() { return; }
    }
    if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(path) { let _ = f.write_all(line.as_bytes()); }
}
