// Intent-Lite.exe --selftest: checks every part on this PC without the window and writes a short report
// (%APPDATA%\Intent Lite\selftest.txt, opened in Notepad). Safe to run while Intent is open.
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

pub fn run() {
    let mut r = vec![format!("Intent Lite {} self test", crate::util::VERSION)];
    // WebView2
    unsafe {
        let mut v = windows::core::PWSTR::null();
        let ok = webview2_com::Microsoft::Web::WebView2::Win32::GetAvailableCoreWebView2BrowserVersionString(None, &mut v).is_ok() && !v.is_null();
        r.push(format!("WebView2: {}", if ok { v.to_string().unwrap_or_default() } else { "NOT INSTALLED (get it from microsoft.com/edge/webview2)".into() }));
    }
    // keyboard
    let devs = hidapi_list();
    r.push(format!("Keyboards (HID): {}", if devs.is_empty() { "none found".to_string() } else { devs.join("; ") }));
    if let Some(p) = mg75_path() { r.push(format!("MG75 status: {}", mg75_status(&p))); }
    // screen
    let cap = crate::capture::Cap::new();
    *cap.display.lock().unwrap() = crate::util::load_settings().display;
    let mut mem = vec![0u8; 16 << 20];
    *cap.shared.lock().unwrap() = Some(crate::capture::Shared { ptr: mem.as_mut_ptr(), len: mem.len(), gen: 1 });
    let got: Arc<Mutex<Option<(u32, u32, u32)>>> = Arc::new(Mutex::new(None));
    let need = Arc::new(AtomicU32::new(0));
    let (g2, n2) = (got.clone(), need.clone());
    let hooks = Arc::new(crate::capture::Hooks { need_buffer: Box::new(move |n| { n2.store(n as u32, Ordering::SeqCst); }),
        frame: Box::new(move |_, _, s, w, h| { *g2.lock().unwrap() = Some((s, w, h)); }) });
    let t = Instant::now(); cap.start(hooks);
    while t.elapsed() < Duration::from_secs(4) && got.lock().unwrap().is_none() { std::thread::sleep(Duration::from_millis(50)); }
    cap.stop(); std::thread::sleep(Duration::from_millis(300));
    match *got.lock().unwrap() {
        Some((s, w, h)) => {
            let lock = cap.shared.lock().unwrap(); let sh = lock.as_ref().unwrap();
            let px = unsafe { std::slice::from_raw_parts(sh.ptr.add(crate::capture::HDR + s as usize * (w * h * 4) as usize), (w * h * 4) as usize) };
            let mut c = [0u64; 3]; for p in px.chunks_exact(4) { c[0] += p[2] as u64; c[1] += p[1] as u64; c[2] += p[0] as u64; }
            let n = (w * h) as u64;
            r.push(format!("Screen (GPU capture): OK, {w} x {h} for a 256 x 144 request, {} ms, average colour rgb({}, {}, {})", t.elapsed().as_millis(), c[0] / n, c[1] / n, c[2] / n));
        }
        None => r.push(format!("Screen (GPU capture): FAILED (no picture in 4 s{}); see intent-log.txt", if need.load(Ordering::SeqCst) > 0 { ", buffer too small" } else { "" })),
    }
    // sound
    let aud = crate::audio::Audio::new();
    let mut am = vec![0u8; crate::audio::BYTES];
    *aud.shared.lock().unwrap() = Some(crate::capture::Shared { ptr: am.as_mut_ptr(), len: am.len(), gen: 0 });
    aud.start(); std::thread::sleep(Duration::from_millis(1500)); aud.stop(); std::thread::sleep(Duration::from_millis(100));
    let total = u32::from_le_bytes(am[0..4].try_into().unwrap()); let rate = u32::from_le_bytes(am[4..8].try_into().unwrap());
    let f: Vec<f32> = am[crate::audio::HDR..].chunks_exact(4).take((total as usize).min(crate::audio::CAP) * 2).map(|b| f32::from_le_bytes(b.try_into().unwrap())).collect();
    let rms = (f.iter().map(|x| x * x).sum::<f32>() / f.len().max(1) as f32).sqrt();
    r.push(format!("Sound (WASAPI loopback): {} frames in 1.5 s at {rate} Hz, level {rms:.4}{} (output {})", total,
        if total == 0 { " - FAILED" } else if rms < 0.0005 { " (silent: play something to see a level)" } else { "" }, aud.dev_id.lock().unwrap()));
    // updates
    match crate::net::get("https://raw.githubusercontent.com/aw4no/intent/main/update.json", &[], |_| {}) {
        Ok(b) => r.push(format!("GitHub: OK ({} bytes of update.json)", b.len())),
        Err(e) => r.push(format!("GitHub: FAILED ({e})")),
    }
    r.push(format!("Electron Intent running: {}", crate::util::process_running("Intent.exe")));
    r.push(format!("Electron Intent data to import: {}", crate::util::electron_dir().join("Local Storage").join("leveldb").is_dir()));
    let p = crate::util::data_dir().join("selftest.txt");
    let _ = std::fs::write(&p, r.join("\r\n"));
    let _ = std::process::Command::new("notepad.exe").arg(&p).spawn();
    drop(mem); drop(am);
}

fn hidapi_list() -> Vec<String> {
    let mut v = Vec::new();
    #[allow(deprecated)] let Ok(mut api) = hidapi::HidApi::new_without_enumerate() else { return v };
    for vid in crate::hid::VIDS { let _ = api.add_devices(vid, 0); }
    for d in api.device_list() { v.push(format!("{} {:04X}:{:04X} page {:04X}", d.product_string().unwrap_or("?"), d.vendor_id(), d.product_id(), d.usage_page())); }
    v
}
fn mg75_path() -> Option<std::ffi::CString> {
    #[allow(deprecated)] let mut api = hidapi::HidApi::new_without_enumerate().ok()?;
    let _ = api.add_devices(0x2F81, 0);
    let p = api.device_list().find(|d| d.usage_page() == 0xFF01).map(|d| d.path().to_owned()); p
}
/// Intent's status request (INT1 op 0): the reply says the firmware is answering
fn mg75_status(p: &std::ffi::CStr) -> String {
    #[allow(deprecated)] let Ok(api) = hidapi::HidApi::new_without_enumerate() else { return "?".into() };
    let Ok(d) = api.open_path(p) else { return "couldn't open".into() };
    let mut q = vec![0u8; 65]; q[1..5].copy_from_slice(b"INT1");
    if d.write(&q).is_err() { return "write failed".into(); }
    let mut b = [0u8; 64]; let t = Instant::now();
    while t.elapsed() < Duration::from_millis(1500) {
        if let Ok(n) = d.read_timeout(&mut b, 200) { if n >= 8 && &b[0..4] == b"INT1" { return format!("Intent firmware answering (result {}, status {})", b[5], b[6]); } }
    }
    "no Intent answer (stock firmware, or another app has it busy)".into()
}
