// Intent Lite: the Intent page in Windows' own WebView2, with the app around it in Rust.
// Rust does what Electron's Node side did (tray, start with Windows, updates, flashing, the focused app) and what
// Chromium did for the page (the keyboard over HID, screen and system sound) - see hid.rs, capture.rs, audio.rs.
#![windows_subsystem = "windows"]
mod audio;
mod capture;
mod focus;
mod hid;
mod migrate;
mod net;
mod selftest;
mod update;
mod util;

use base64::Engine;
use serde_json::{json, Value};
use std::sync::atomic::Ordering;
use std::sync::mpsc;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tao::event::{Event, StartCause, WindowEvent};
use tao::event_loop::{ControlFlow, EventLoopBuilder};
use tao::window::{Icon, WindowBuilder};
use tray_icon::menu::{CheckMenuItem, Menu, MenuEvent, MenuItem, PredefinedMenuItem, Submenu};
use tray_icon::{MouseButton, TrayIconBuilder, TrayIconEvent};
use webview2_com::Microsoft::Web::WebView2::Win32::*;
use windows::core::{Interface, HSTRING, PCWSTR};
use wry::{MemoryUsageLevel, WebContext, WebViewBuilder, WebViewBuilderExtWindows, WebViewExtWindows};

#[derive(Debug)]
enum Ev {
    Post(Value),          // a message for the page
    HidWake,              // input reports waiting
    Focus(Value),
    NeedVideo(usize),     // the capture needs a shared buffer this big
    NeedAudio,
    Show, Reload, Restart, Quit, Hello, Tray(String), TrayClick, PageDied,
}

const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;

struct Shm { obj: Option<ICoreWebView2SharedBuffer>, meta: String }

fn main() {
    if std::env::args().any(|a| a == "--selftest") { selftest::run(); return; }
    // ---- one Intent Lite at a time: a second start just opens the first one's window
    unsafe {
        use windows::Win32::System::Threading::*;
        let _m = CreateMutexW(None, true, &HSTRING::from("Local\\IntentLite.single"));
        if windows::Win32::Foundation::GetLastError() == windows::Win32::Foundation::ERROR_ALREADY_EXISTS {
            if let Ok(e) = OpenEventW(EVENT_MODIFY_STATE, false, &HSTRING::from("Local\\IntentLite.show")) { let _ = SetEvent(e); }
            return;
        }
        std::mem::forget(_m);
    }
    let hidden = std::env::args().any(|a| a == "--hidden");
    let mut settings = util::load_settings();
    let mut notices: Vec<String> = Vec::new();
    if !settings.first_run_done {
        util::autostart_set(true);
        if util::electron_autostart_off() { notices.push("Intent Lite now starts with Windows instead of the Electron Intent app (its own start-with-Windows was turned off).".into()); }
        settings.first_run_done = true; util::save_settings(&settings);
    }
    if util::process_running("Intent.exe") {
        notices.push("The Electron Intent app is still running. Quit it from its tray icon (right-click, Quit), or the two apps will both drive the keyboard.".into());
    }
    let import = if settings.imported { None } else { migrate::electron_storage() };

    let el = EventLoopBuilder::<Ev>::with_user_event().build();
    let proxy = el.create_proxy();
    {   // the second start's "show me"
        let p = proxy.clone();
        std::thread::spawn(move || unsafe {
            use windows::Win32::System::Threading::*;
            let Ok(e) = CreateEventW(None, false, false, &HSTRING::from("Local\\IntentLite.show")) else { return };
            loop { WaitForSingleObject(e, INFINITE); let _ = p.send_event(Ev::Show); }
        });
    }

    // ---- the pieces
    let px = proxy.clone();
    let hid = hid::Hid::new(Arc::new(move || { let _ = px.send_event(Ev::HidWake); }));
    let cap = capture::Cap::new();
    *cap.display.lock().unwrap() = settings.display.clone();
    let aud = audio::Audio::new();
    let focus = Arc::new(Mutex::new(json!({"exe": "", "title": "", "fullscreen": false})));
    let px = proxy.clone();
    let upd = Arc::new(update::Upd::new(move |v| { let _ = px.send_event(Ev::Post(v)); }));
    let px = proxy.clone();
    focus::start(move |v| { let _ = px.send_event(Ev::Focus(v)); });
    let px = proxy.clone();
    let hooks = Arc::new(capture::Hooks {
        need_buffer: Box::new({ let p = px.clone(); move |n| { let _ = p.send_event(Ev::NeedVideo(n)); } }),
        frame: Box::new(move |g, n, s, w, h| { let _ = px.send_event(Ev::Post(json!({"ev": "v", "g": g, "n": n, "s": s, "w": w, "h": h}))); }),
    });
    // writes to the keyboard, in order, off the UI thread
    let (wtx, wrx) = mpsc::channel::<(u64, String, u8, Vec<u8>)>();
    { let (hid, p) = (hid.clone(), proxy.clone());
      std::thread::Builder::new().name("hid-write".into()).spawn(move || for (id, dev, r, d) in wrx {
          let res = hid.send(&dev, r, &d);
          let _ = p.send_event(Ev::Post(match res { Ok(()) => json!({"id": id, "ok": true}), Err(e) => json!({"id": id, "ok": false, "err": e}) }));
      }).ok(); }
    // update checks: 3 s after start, then every hour
    { let (u, p) = (upd.clone(), proxy.clone());
      std::thread::spawn(move || { std::thread::sleep(Duration::from_secs(3)); loop { u.check(); let _ = p.send_event(Ev::Tray("refresh".into())); std::thread::sleep(Duration::from_secs(3600)); } }); }

    // ---- window + page
    let icon = |b: &[u8], s: u32| (b.to_vec(), s);
    let (wi, ws) = icon(include_bytes!("../assets/icon.rgba"), 64);
    let window = WindowBuilder::new().with_title("Intent").with_inner_size(tao::dpi::LogicalSize::new(1600.0, 1000.0))
        .with_min_inner_size(tao::dpi::LogicalSize::new(900.0, 600.0)).with_visible(false)
        .with_window_icon(Icon::from_rgba(wi, ws, ws).ok()).build(&el).expect("window");
    let mut wctx = WebContext::new(Some(util::webview_dir()));
    let ipc_proxy = proxy.clone();
    let (h2, c2, a2, u2, f2, wtx2) = (hid.clone(), cap.clone(), aud.clone(), upd.clone(), focus.clone(), wtx.clone());
    let hooks2 = hooks.clone();
    let mut init = String::new();
    if let Some(imp) = &import { init.push_str(&format!("window.__intentImport = {};\n", imp)); }
    init.push_str(include_str!("shim.js"));
    if !notices.is_empty() {
        init.push_str(&format!(r#"
addEventListener("DOMContentLoaded", () => {{ const n = {}; for (const t of n) {{ const d = document.createElement("div");
  d.style.cssText = "position:fixed;left:16px;right:16px;bottom:16px;z-index:99999;padding:12px 44px 12px 14px;border-radius:10px;background:#2a2410;color:#ffe9a8;font:13px/1.4 system-ui;border:1px solid #6b5a1c";
  d.textContent = t; const x = document.createElement("button"); x.textContent = "x"; x.style.cssText = "position:absolute;right:10px;top:8px;background:none;border:0;color:inherit;font:15px system-ui;cursor:pointer";
  x.onclick = () => d.remove(); d.appendChild(x); document.body.appendChild(d); }} }});"#, serde_json::to_string(&notices).unwrap()));
    }
    let webview = WebViewBuilder::new_with_web_context(&mut wctx)
        .with_initialization_script(&init)
        .with_custom_protocol("intent".into(), |_, req| {
            let p = req.uri().path();
            let (body, ct): (Vec<u8>, &str) = match p {
                "/" | "/index.html" => (update::page().0, "text/html; charset=utf-8"),
                "/icon.png" => (include_bytes!("../assets/icon.png").to_vec(), "image/png"),
                _ => (Vec::new(), "text/plain"),
            };
            let st = if body.is_empty() { 404 } else { 200 };
            wry::http::Response::builder().status(st).header("Content-Type", ct).header("Cache-Control", "no-store").body(std::borrow::Cow::Owned(body)).unwrap()
        })
        .with_url("intent://localhost/index.html")
        .with_devtools(std::env::var_os("INTENT_DEVTOOLS").is_some())
        .with_additional_browser_args("--disable-features=msWebOOUI,msPdfOOUI,msSmartScreenProtection,CalculateNativeWinOcclusion --disable-background-timer-throttling --disable-renderer-backgrounding --disable-backgrounding-occluded-windows --autoplay-policy=no-user-gesture-required")
        .with_background_color((0, 0, 0, 255))
        .with_ipc_handler(move |req| {
            let Ok(m) = serde_json::from_str::<Value>(req.body()) else { return };
            let id = m["id"].as_u64().unwrap_or(0);
            let p = ipc_proxy.clone();
            let reply = move |r: Result<Value, String>| { let _ = p.send_event(Ev::Post(match r { Ok(v) => json!({"id": id, "ok": true, "res": v}), Err(e) => json!({"id": id, "ok": false, "err": e}) })); };
            let dev = m["dev"].as_str().unwrap_or("").to_string();
            match m["op"].as_str().unwrap_or("") {
                "hello" => { let _ = ipc_proxy.send_event(Ev::Hello); reply(Ok(json!(true))); }
                "app:info" => reply(Ok(json!({"core": u2.st.lock().unwrap()["core"], "page": u2.st.lock().unwrap()["page"], "lite": util::VERSION, "upd": *u2.st.lock().unwrap(), "focus": *f2.lock().unwrap()}))),
                "focus:now" => reply(Ok(f2.lock().unwrap().clone())),
                "upd:check" => { let u = u2.clone(); std::thread::spawn(move || reply(Ok(u.check()))); }
                "upd:install" => { let (u, p) = (u2.clone(), ipc_proxy.clone()); std::thread::spawn(move || {
                    if std::mem::replace(&mut *u.busy.lock().unwrap(), true) { return reply(Ok(json!({"ok": false, "error": "an update is already running"}))); }
                    let r = u.install(); *u.busy.lock().unwrap() = false;
                    match r {
                        Ok(k) => { reply(Ok(json!({"ok": true, "pageOnly": k == "reload"}))); std::thread::sleep(Duration::from_millis(1800));
                                   let _ = p.send_event(if k == "reload" { Ev::Reload } else { Ev::Restart }); }
                        Err(e) => { let _ = p.send_event(Ev::Post(json!({"ev": "upd:progress", "d": {"kind": "app", "phase": "error", "text": e}}))); reply(Ok(json!({"ok": false, "error": e}))); }
                    } }); }
                "upd:flash" => { let (u, p) = (u2.clone(), ipc_proxy.clone()); let fw = m["fw"].as_str().map(String::from); std::thread::spawn(move || {
                    if std::mem::replace(&mut *u.busy.lock().unwrap(), true) { return reply(Ok(json!({"ok": false, "error": "an update is already running"}))); }
                    let show = move || { std::thread::sleep(Duration::from_millis(500)); let _ = p.send_event(Ev::Show); };
                    let r = u.flash(fw.as_deref(), &show); *u.busy.lock().unwrap() = false; reply(Ok(r)); }); }
                "app:restart" => { let _ = ipc_proxy.send_event(Ev::Restart); reply(Ok(json!(true))); }
                "imported" => { let mut s = util::load_settings(); s.imported = true; util::save_settings(&s); reply(Ok(json!(true))); }
                "hid:list" => { let f = m["filters"].as_array().cloned().unwrap_or_default(); let h = h2.clone(); std::thread::spawn(move || reply(Ok(h.list(&f)))); }
                "hid:open" => { let h = h2.clone(); std::thread::spawn(move || reply(h.open(&dev).map(|_| json!(true)))); }
                "hid:close" => { h2.close(&dev); reply(Ok(json!(true))); }
                "hid:send" => match B64.decode(m["d"].as_str().unwrap_or("")) {
                    Ok(d) => { let _ = wtx2.send((id, dev, m["r"].as_u64().unwrap_or(0) as u8, d)); }
                    Err(_) => reply(Err("bad data".into())),
                },
                "cap" => {
                    *c2.want.lock().unwrap() = capture::Want { w: m["w"].as_u64().unwrap_or(256).clamp(16, 7680) as u32, h: m["h"].as_u64().unwrap_or(144).clamp(9, 4320) as u32, fps: m["fps"].as_u64().unwrap_or(10).clamp(1, 60) as u32 };
                    if m["video"].as_bool().unwrap_or(false) { c2.start(hooks2.clone()); } else { c2.stop(); }
                    if m["audio"].as_bool().unwrap_or(false) { let _ = ipc_proxy.send_event(Ev::NeedAudio); a2.start(); } else { a2.stop(); }
                    reply(Ok(json!(true)));
                }
                o => reply(Err(format!("unknown: {o}"))),
            }
        })
        .build(&window).expect("webview");

    // the page process died (GPU driver reset, out of memory): reload it, at most 3 times in 10 minutes
    unsafe {
        let p = proxy.clone();
        let mut tok = Default::default();
        let _ = webview.webview().add_ProcessFailed(&webview2_com::ProcessFailedEventHandler::create(Box::new(move |_, _| { let _ = p.send_event(Ev::PageDied); Ok(()) })), &mut tok);
    }
    if !hidden { window.set_visible(true); window.set_focus(); }
    else { let _ = webview.set_memory_usage_level(MemoryUsageLevel::Low); }

    // ---- tray
    let tray_rgba = include_bytes!("../assets/tray.rgba").to_vec();
    let mut tray = TrayIconBuilder::new().with_tooltip("Intent").with_icon(tray_icon::Icon::from_rgba(tray_rgba, 32, 32).unwrap()).build().ok();
    let p = proxy.clone(); MenuEvent::set_event_handler(Some(move |e: MenuEvent| { let _ = p.send_event(Ev::Tray(e.id.0.clone())); }));
    let p = proxy.clone(); TrayIconEvent::set_event_handler(Some(move |e: TrayIconEvent| {
        if let TrayIconEvent::Click { button: MouseButton::Left, .. } | TrayIconEvent::DoubleClick { button: MouseButton::Left, .. } = e { let _ = p.send_event(Ev::TrayClick); } }));
    let build_menu = |upd: &update::Upd, display: &Option<String>| -> Menu {
        let st = upd.st.lock().unwrap().clone();
        let m = Menu::new();
        let _ = m.append(&MenuItem::with_id("open", "Open Intent", true, None));
        if st["appNew"].as_bool().unwrap_or(false) { let _ = m.append(&MenuItem::with_id("update", format!("Update Intent to {}", st["latest"]["core"].as_str().unwrap_or("")), true, None)); }
        let _ = m.append(&PredefinedMenuItem::separator());
        let sub = Submenu::new("Screen the lighting follows", true);
        let ds = capture::displays();
        for (i, (name, label)) in ds.iter().enumerate() {
            let on = display.as_deref() == Some(name.as_str()) || (display.is_none() && label.contains("(main)")) || (display.is_none() && i == 0 && !ds.iter().any(|d| d.1.contains("(main)")));
            let _ = sub.append(&CheckMenuItem::with_id(format!("disp:{name}"), label, true, on, None));
        }
        let _ = m.append(&sub);
        let _ = m.append(&CheckMenuItem::with_id("login", "Start with Windows", true, util::autostart_on(), None));
        let _ = m.append(&MenuItem::with_id("check", "Check for updates", true, None));
        let _ = m.append(&PredefinedMenuItem::separator());
        let _ = m.append(&MenuItem::with_id("ver", format!("Intent Lite {} · page {}", util::VERSION, st["core"].as_str().unwrap_or("")), false, None));
        let _ = m.append(&MenuItem::with_id("quit", "Quit (lighting goes back to the keyboard's own)", true, None));
        m
    };
    if let Some(t) = &tray { t.set_menu(Some(Box::new(build_menu(&upd, &settings.display)))); }

    let mut shm_v = Shm { obj: None, meta: String::new() };
    let mut shm_a = Shm { obj: None, meta: String::new() };
    let mut gen: u32 = 0;
    let mut revives: Vec<Instant> = Vec::new();
    let mut quitting = false;
    let post = |wv: &wry::WebView, v: &Value| unsafe { let s = HSTRING::from(v.to_string()); let _ = wv.webview().PostWebMessageAsJson(PCWSTR(s.as_ptr())); };
    let share = |wv: &wry::WebView, size: usize, meta: &str| -> Option<(ICoreWebView2SharedBuffer, *mut u8)> {
        unsafe {
            let env = wv.environment().cast::<ICoreWebView2Environment12>().ok()?;
            let b = env.CreateSharedBuffer(size as u64).ok()?;
            let mut p = std::ptr::null_mut(); b.Buffer(&mut p).ok()?;
            let m = HSTRING::from(meta);
            wv.webview().cast::<ICoreWebView2_17>().ok()?.PostSharedBufferToScript(&b, COREWEBVIEW2_SHARED_BUFFER_ACCESS_READ_ONLY, PCWSTR(m.as_ptr())).ok()?;
            Some((b, p))
        }
    };
    let repost = |wv: &wry::WebView, s: &Shm| unsafe {
        if let (Some(b), Ok(w)) = (&s.obj, wv.webview().cast::<ICoreWebView2_17>()) { let m = HSTRING::from(s.meta.as_str()); let _ = w.PostSharedBufferToScript(b, COREWEBVIEW2_SHARED_BUFFER_ACCESS_READ_ONLY, PCWSTR(m.as_ptr())); }
    };

    el.run(move |event, _, cf| {
        *cf = ControlFlow::Wait;
        let _ = &wctx;
        match event {
            Event::NewEvents(StartCause::Init) => {}
            Event::WindowEvent { event: WindowEvent::CloseRequested, .. } => {
                window.set_visible(false); let _ = webview.set_memory_usage_level(MemoryUsageLevel::Low);
            }
            Event::UserEvent(e) => match e {
                Ev::Post(v) => {
                    if v["ev"] == "upd:state" { if let Some(t) = &tray { t.set_menu(Some(Box::new(build_menu(&upd, &settings.display)))); } }
                    post(&webview, &v);
                }
                Ev::HidWake => { let d = hid.take(); if !d.is_empty() { post(&webview, &json!({"ev": "batch", "d": d})); } }
                Ev::Focus(v) => { *focus.lock().unwrap() = v.clone(); post(&webview, &json!({"ev": "focus:changed", "d": v})); }
                Ev::NeedVideo(n) => {
                    gen += 1;
                    let meta = json!({"kind": "video", "gen": gen}).to_string();
                    let size = (n + 1024 * 1024 - 1) / (1024 * 1024) * (1024 * 1024);
                    if let Some((b, p)) = share(&webview, size, &meta) {
                        let mut g = cap.shared.lock().unwrap();
                        *g = Some(capture::Shared { ptr: p, len: size, gen });
                        drop(g);
                        if let Some(old) = shm_v.obj.replace(b) { unsafe { let _ = old.Close(); } }
                        shm_v.meta = meta;
                    }
                }
                Ev::NeedAudio => {
                    if shm_a.obj.is_none() {
                        let meta = json!({"kind": "audio"}).to_string();
                        if let Some((b, p)) = share(&webview, audio::BYTES, &meta) {
                            *aud.shared.lock().unwrap() = Some(capture::Shared { ptr: p, len: audio::BYTES, gen: 0 });
                            shm_a = Shm { obj: Some(b), meta };
                        }
                    }
                }
                Ev::Hello => {            // a (re)loaded page: it has no tracks yet, and needs the shared memory again
                    cap.stop(); aud.stop();
                    repost(&webview, &shm_v); repost(&webview, &shm_a);
                }
                Ev::Show | Ev::TrayClick => {
                    let _ = webview.set_memory_usage_level(MemoryUsageLevel::Normal);
                    window.set_visible(true); window.set_minimized(false); window.set_focus();
                    let st = upd.st.lock().unwrap()["checked"].as_u64().unwrap_or(0);
                    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0);
                    if now.saturating_sub(st) > 600_000 { let u = upd.clone(); std::thread::spawn(move || { u.check(); }); }
                }
                Ev::Reload => { let _ = webview.reload(); }
                Ev::PageDied => {
                    revives.retain(|t| t.elapsed() < Duration::from_secs(600));
                    if revives.len() < 3 && !quitting { revives.push(Instant::now()); util::log("page restarted"); let _ = webview.reload(); }
                }
                Ev::Restart => {
                    quitting = true; cap.stop(); aud.stop();
                    let _ = std::process::Command::new(util::exe_path()).arg("--after-update").spawn();
                    *cf = ControlFlow::Exit;
                }
                Ev::Quit => { quitting = true; cap.stop(); aud.stop(); tray.take(); *cf = ControlFlow::Exit; }
                Ev::Tray(id) => {
                    match id.as_str() {
                        "open" => { let _ = proxy.send_event(Ev::Show); }
                        "update" => { let _ = proxy.send_event(Ev::Show); post(&webview, &json!({"ev": "upd:open", "d": "app"})); }
                        "check" => { let (u, p) = (upd.clone(), proxy.clone()); std::thread::spawn(move || { u.check(); let _ = p.send_event(Ev::Tray("refresh".into())); }); }
                        "login" => util::autostart_set(!util::autostart_on()),
                        "quit" => { let _ = proxy.send_event(Ev::Quit); }
                        d if d.starts_with("disp:") => {
                            settings.display = Some(d[5..].to_string()); util::save_settings(&settings);
                            *cap.display.lock().unwrap() = settings.display.clone(); cap.restart.store(true, Ordering::SeqCst);
                        }
                        _ => {}
                    }
                    if let Some(t) = &tray { t.set_menu(Some(Box::new(build_menu(&upd, &settings.display)))); }
                }
            },
            _ => {}
        }
    });
}
