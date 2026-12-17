// The program in front (for Auto Switch): name, window title, fullscreen, path, the default sound output, and the
// program's own icon. Asked every 0.6 s straight from Windows (no PowerShell running in the background).
use serde_json::{json, Value};
use std::collections::HashMap;
use std::time::Duration;
use windows::core::PWSTR;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::Com::{CoInitializeEx, COINIT_APARTMENTTHREADED};
use windows::Win32::System::Threading::*;
use windows::Win32::Storage::FileSystem::FILE_FLAGS_AND_ATTRIBUTES;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

pub fn start(send: impl Fn(Value) + Send + 'static) {
    std::thread::Builder::new().name("focus".into()).spawn(move || {
        unsafe { let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED); }
        let (mut last, mut last_h, mut name, mut path, mut aud, mut n) = (String::new(), HWND::default(), String::new(), String::new(), String::new(), 0u32);
        let mut icons: HashMap<String, Option<String>> = HashMap::new();
        loop {
            if n % 3 == 0 { aud = crate::audio::default_output_id(); }
            n += 1;
            unsafe {
                let h = GetForegroundWindow();
                if !h.is_invalid() {
                    if h != last_h { (name, path) = proc_of(h); last_h = h; }
                    let mut t = [0u16; 512]; let len = GetWindowTextW(h, &mut t);
                    let title = String::from_utf16_lossy(&t[..len.max(0) as usize]).replace('\t', " ");
                    let mut r = RECT::default(); let _ = GetWindowRect(h, &mut r);
                    let mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
                    let mut mi = MONITORINFO { cbSize: std::mem::size_of::<MONITORINFO>() as u32, ..Default::default() };
                    let _ = GetMonitorInfoW(mon, &mut mi);
                    let b = mi.rcMonitor;
                    let full = r.left <= b.left && r.top <= b.top && r.right >= b.right && r.bottom >= b.bottom;
                    let line = format!("{name}\t{title}\t{full}\t{path}\t{aud}");
                    if line != last {
                        last = line;
                        if !icons.contains_key(&path) { if icons.len() > 48 { icons.clear(); } icons.insert(path.clone(), icon_of(&path)); }
                        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0);
                        send(json!({"exe": name, "title": title, "fullscreen": full, "path": path, "audio": aud, "at": now, "icon": icons.get(&path).cloned().flatten()}));
                    }
                }
            }
            std::thread::sleep(Duration::from_millis(600));
        }
    }).ok();
}

unsafe fn proc_of(h: HWND) -> (String, String) {
    let mut pid = 0u32; GetWindowThreadProcessId(h, Some(&mut pid));
    let Ok(p) = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid) else { return (String::new(), String::new()) };
    let mut buf = [0u16; 1024]; let mut len = buf.len() as u32;
    let ok = QueryFullProcessImageNameW(p, PROCESS_NAME_WIN32, PWSTR(buf.as_mut_ptr()), &mut len).is_ok();
    let _ = CloseHandle(p);
    if !ok { return (String::new(), String::new()); }
    let path = String::from_utf16_lossy(&buf[..len as usize]);
    let name = std::path::Path::new(&path).file_stem().map(|s| s.to_string_lossy().to_string()).unwrap_or_default();
    (name, path)
}

/// the program's 32 x 32 icon as a PNG data URL
fn icon_of(path: &str) -> Option<String> {
    if path.is_empty() { return None; }
    unsafe {
        let w = crate::util::wide(path);
        let mut fi = SHFILEINFOW::default();
        let r = SHGetFileInfoW(crate::util::pcwstr(&w), FILE_FLAGS_AND_ATTRIBUTES(0), Some(&mut fi), std::mem::size_of::<SHFILEINFOW>() as u32, SHGFI_ICON | SHGFI_LARGEICON);
        if r == 0 || fi.hIcon.is_invalid() { return None; }
        let out = icon_png(fi.hIcon);
        let _ = DestroyIcon(fi.hIcon);
        out.map(|p| format!("data:image/png;base64,{}", base64::Engine::encode(&base64::engine::general_purpose::STANDARD, p)))
    }
}
unsafe fn icon_png(ic: HICON) -> Option<Vec<u8>> {
    let mut ii = ICONINFO::default();
    GetIconInfo(ic, &mut ii).ok()?;
    let mut bm = BITMAP::default();
    GetObjectW(ii.hbmColor.into(), std::mem::size_of::<BITMAP>() as i32, Some(&mut bm as *mut _ as *mut _));
    let (w, h) = (bm.bmWidth.max(1) as usize, bm.bmHeight.max(1) as usize);
    let mut px = vec![0u8; w * h * 4];
    let mut bi = BITMAPINFO { bmiHeader: BITMAPINFOHEADER { biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32, biWidth: w as i32,
        biHeight: -(h as i32), biPlanes: 1, biBitCount: 32, biCompression: BI_RGB.0, ..Default::default() }, ..Default::default() };
    let dc = GetDC(None);
    let got = GetDIBits(dc, ii.hbmColor, 0, h as u32, Some(px.as_mut_ptr() as *mut _), &mut bi, DIB_RGB_COLORS);
    ReleaseDC(None, dc);
    let _ = DeleteObject(ii.hbmColor.into()); let _ = DeleteObject(ii.hbmMask.into());
    if got == 0 { return None; }
    let any_alpha = px.chunks_exact(4).any(|p| p[3] != 0);
    for p in px.chunks_exact_mut(4) { p.swap(0, 2); if !any_alpha { p[3] = 255; } }   // BGRA -> RGBA (old icons: no alpha)
    Some(png(w as u32, h as u32, &px))
}

/// a minimal PNG (stored, uncompressed: a 32 x 32 icon is 4 KB either way)
pub fn png(w: u32, h: u32, rgba: &[u8]) -> Vec<u8> {
    fn crc(d: &[u8]) -> u32 { let mut c = 0xFFFF_FFFFu32; for &b in d { c ^= b as u32; for _ in 0..8 { c = if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 }; } } !c }
    fn chunk(o: &mut Vec<u8>, t: &[u8], d: &[u8]) { o.extend((d.len() as u32).to_be_bytes()); let mut x = t.to_vec(); x.extend(d); o.extend(&x); o.extend(crc(&x).to_be_bytes()); }
    let mut raw = Vec::new();
    for y in 0..h as usize { raw.push(0); raw.extend(&rgba[y * w as usize * 4..(y + 1) * w as usize * 4]); }
    let mut z = vec![0x78, 0x01];
    for (i, blk) in raw.chunks(65535).enumerate() {
        let last = (i + 1) * 65535 >= raw.len();
        z.push(last as u8); z.extend((blk.len() as u16).to_le_bytes()); z.extend((!(blk.len() as u16)).to_le_bytes()); z.extend(blk);
    }
    let (mut a, mut b) = (1u32, 0u32); for &x in &raw { a = (a + x as u32) % 65521; b = (b + a) % 65521; }
    z.extend(((b << 16) | a).to_be_bytes());
    let mut o = vec![0x89, b'P', b'N', b'G', 13, 10, 26, 10];
    let mut ih = Vec::new(); ih.extend(w.to_be_bytes()); ih.extend(h.to_be_bytes()); ih.extend([8, 6, 0, 0, 0]);
    chunk(&mut o, b"IHDR", &ih); chunk(&mut o, b"IDAT", &z); chunk(&mut o, b"IEND", &[]);
    o
}
