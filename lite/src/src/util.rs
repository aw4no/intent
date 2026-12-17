// Paths, settings, the log, start-with-Windows, and small Win32 helpers.
use serde::{Deserialize, Serialize};
use std::path::PathBuf;
use windows::core::{HSTRING, PCWSTR};
use windows::Win32::System::Registry::*;

pub const APP: &str = "Intent Lite";
pub const VERSION: &str = env!("CARGO_PKG_VERSION");

fn env_dir(var: &str) -> PathBuf {
    std::env::var_os(var).map(PathBuf::from).unwrap_or_else(|| std::env::temp_dir())
}
/// %APPDATA%\Intent Lite: settings, downloaded page ("core"), firmware, logs
pub fn data_dir() -> PathBuf {
    let d = env_dir("APPDATA").join(APP);
    let _ = std::fs::create_dir_all(&d);
    d
}
/// %LOCALAPPDATA%\Intent Lite\WebView2: the page's own browser profile (localStorage)
pub fn webview_dir() -> PathBuf {
    let d = env_dir("LOCALAPPDATA").join(APP).join("WebView2");
    let _ = std::fs::create_dir_all(&d);
    d
}
pub fn electron_dir() -> PathBuf { env_dir("APPDATA").join("Intent") }

pub fn log(m: &str) {
    use std::io::Write;
    let p = data_dir().join("intent-log.txt");
    if std::fs::metadata(&p).map(|m| m.len() > 200_000).unwrap_or(false) {
        let _ = std::fs::rename(&p, p.with_extension("txt.old"));
    }
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(&p) {
        let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        let _ = writeln!(f, "{t} {m}");
    }
}

#[derive(Serialize, Deserialize, Clone, Default)]
pub struct Settings {
    #[serde(default)] pub display: Option<String>,
    #[serde(default)] pub first_run_done: bool,
    #[serde(default)] pub imported: bool,
}
pub fn load_settings() -> Settings {
    std::fs::read(data_dir().join("app-settings.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}
pub fn save_settings(s: &Settings) {
    if let Ok(b) = serde_json::to_vec(s) { let _ = std::fs::write(data_dir().join("app-settings.json"), b); }
}

pub fn wide(s: &str) -> Vec<u16> { s.encode_utf16().chain(std::iter::once(0)).collect() }

// ---- start with Windows: HKCU\...\Run
const RUN: &str = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
fn run_key(write: bool) -> Option<HKEY> {
    let mut k = HKEY::default();
    let acc = if write { KEY_READ | KEY_WRITE } else { KEY_READ };
    unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, &HSTRING::from(RUN), Some(0), acc, &mut k).ok().ok()?; }
    Some(k)
}
pub fn run_get(name: &str) -> Option<String> {
    let k = run_key(false)?;
    let mut buf = vec![0u16; 1024];
    let mut len = (buf.len() * 2) as u32;
    let r = unsafe { RegQueryValueExW(k, &HSTRING::from(name), None, None, Some(buf.as_mut_ptr() as *mut u8), Some(&mut len)) };
    unsafe { let _ = RegCloseKey(k); }
    if r.is_err() { return None; }
    let n = (len as usize / 2).min(buf.len());
    Some(String::from_utf16_lossy(&buf[..n]).trim_end_matches('\0').to_string())
}
pub fn run_set(name: &str, value: Option<&str>) {
    let Some(k) = run_key(true) else { return };
    unsafe {
        match value {
            Some(v) => { let w = wide(v); let b = std::slice::from_raw_parts(w.as_ptr() as *const u8, w.len() * 2);
                let _ = RegSetValueExW(k, &HSTRING::from(name), Some(0), REG_SZ, Some(b)); }
            None => { let _ = RegDeleteValueW(k, &HSTRING::from(name)); }
        }
        let _ = RegCloseKey(k);
    }
}
pub fn exe_path() -> PathBuf { std::env::current_exe().unwrap_or_default() }
pub fn autostart_on() -> bool { run_get(APP).is_some() }
pub fn autostart_set(on: bool) {
    let v = format!("\"{}\" --hidden", exe_path().display());
    run_set(APP, if on { Some(&v) } else { None });
}
/// the Electron Intent also starts with Windows: two apps would fight over the keyboard. Its entry is turned off
/// (only if it really is Electron Intent's), and turned back on from its own tray menu if ever wanted.
pub fn electron_autostart_off() -> bool {
    for n in ["Intent", "electron.app.Intent"] {
        if let Some(v) = run_get(n) {
            if v.to_ascii_lowercase().contains("intent.exe") && !v.to_ascii_lowercase().contains("intent-lite") { run_set(n, None); return true; }
        }
    }
    false
}

/// is a process with this exe name running (other than us)?
pub fn process_running(exe: &str) -> bool {
    use windows::Win32::System::Diagnostics::ToolHelp::*;
    let me = std::process::id();
    unsafe {
        let Ok(snap) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else { return false };
        let mut e = PROCESSENTRY32W { dwSize: std::mem::size_of::<PROCESSENTRY32W>() as u32, ..Default::default() };
        let mut found = false;
        if Process32FirstW(snap, &mut e).is_ok() {
            loop {
                let n = String::from_utf16_lossy(&e.szExeFile[..e.szExeFile.iter().position(|&c| c == 0).unwrap_or(0)]);
                if e.th32ProcessID != me && n.eq_ignore_ascii_case(exe) { found = true; break; }
                if Process32NextW(snap, &mut e).is_err() { break; }
            }
        }
        let _ = windows::Win32::Foundation::CloseHandle(snap);
        found
    }
}

pub fn pcwstr(w: &[u16]) -> PCWSTR { PCWSTR(w.as_ptr()) }

/// version compare "1.2.3"
pub fn newer(a: &str, b: &str) -> bool {
    let p = |s: &str| s.split('.').map(|x| x.trim().parse::<u64>().unwrap_or(0)).collect::<Vec<_>>();
    let (x, y) = (p(a), p(b));
    for i in 0..3 { let (u, v) = (*x.get(i).unwrap_or(&0), *y.get(i).unwrap_or(&0)); if u != v { return u > v; } }
    false
}
