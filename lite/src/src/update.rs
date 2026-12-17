// Updates from github.com/aw4no/intent, the same update.json the Electron app reads.
//   page:  index.html + version.json, checked by SHA-256, swapped into %APPDATA%\Intent Lite\core, page reloaded.
//   app:   update.json "lite": {version, file, sha256, size} - the new Intent-Lite.exe, checked, swapped in place
//          (Windows lets a running exe be renamed), then the app restarts.
//   keyboard: the firmware updater is downloaded and checked, then IROK's updater is driven exactly as before
//          (flash.ps1, the same script; PowerShell runs only while flashing).
use crate::net;
use crate::util::{self, newer};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::io::BufRead;
use std::path::PathBuf;
use std::sync::Mutex;

const BASE: &str = "https://raw.githubusercontent.com/aw4no/intent/";
const CORE_FILES: [&str; 2] = ["index.html", "version.json"];
pub const BUNDLED_PAGE: &[u8] = include_bytes!("../assets/index.html");
pub const BUNDLED_VER: &str = include_str!("../assets/version.json");
const FLASH_PS: &str = include_str!("flash.ps1");

pub fn sha(b: &[u8]) -> String { Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect() }
pub fn user_core() -> PathBuf { util::data_dir().join("core") }
fn ver_of(s: &str) -> (String, u64) {
    let v: Value = serde_json::from_str(s).unwrap_or(json!({}));
    (v["core"].as_str().unwrap_or("0.0.0").to_string(), v["page"].as_u64().unwrap_or(0))
}
/// the page to show: a downloaded one if it's newer than the one built in
pub fn page() -> (Vec<u8>, String, u64) {
    let (bc, bp) = ver_of(BUNDLED_VER);
    let d = user_core();
    if let (Ok(v), Ok(h)) = (std::fs::read_to_string(d.join("version.json")), std::fs::read(d.join("index.html"))) {
        let (uc, up) = ver_of(&v);
        if newer(&uc, &bc) && h.len() > 100_000 { return (h, uc, up); }
    }
    (BUNDLED_PAGE.to_vec(), bc, bp)
}

pub struct Upd { pub st: Mutex<Value>, pub busy: Mutex<bool>, send: Box<dyn Fn(Value) + Send + Sync> }

impl Upd {
    pub fn new(send: impl Fn(Value) + Send + Sync + 'static) -> Upd {
        let (c, p) = { let x = page(); (x.1, x.2) };
        Upd { st: Mutex::new(json!({"state": "idle", "core": c, "page": p, "lite": util::VERSION, "latest": null, "restart": false,
            "firmware": null, "firmwares": [], "error": "", "checked": 0, "appNew": false})), busy: Mutex::new(false), send: Box::new(send) }
    }
    fn state(&self, s: &str, extra: Value) {
        let v = { let mut st = self.st.lock().unwrap(); st["state"] = json!(s);
            if let Value::Object(m) = extra { for (k, x) in m { st[k] = x; } } st.clone() };
        (self.send)(json!({"ev": "upd:state", "d": v}));
    }
    fn progress(&self, d: Value) { (self.send)(json!({"ev": "upd:progress", "d": d})); }
    fn base(&self) -> String {
        // GitHub's raw files are cached for minutes: read the newest commit's own files (never stale)
        if let Ok(b) = net::get("https://api.github.com/repos/aw4no/intent/commits/main", &[("Accept", "application/vnd.github.sha")], |_| {}) {
            let t = String::from_utf8_lossy(&b).trim().to_string();
            if t.len() == 40 && t.chars().all(|c| c.is_ascii_hexdigit()) { return format!("{BASE}{t}/"); }
        }
        format!("{BASE}main/")
    }
    pub fn check(&self) -> Value {
        if *self.busy.lock().unwrap() { return self.st.lock().unwrap().clone(); }
        self.state("checking", json!({}));
        let base = self.base();
        let r = net::get(&format!("{base}update.json"), &[], |_| {}).and_then(|b| serde_json::from_slice::<Value>(&b).map_err(|e| e.to_string()));
        match r {
            Err(e) => self.state("error", json!({"error": e})),
            Ok(m) => {
                let fw = if m["firmware"]["file"].is_string() && m["firmware"]["sha256"].is_string() {
                    json!({"build": m["firmware"]["build"], "notes": m["firmware"]["notes"].as_str().unwrap_or(""), "size": m["firmware"]["size"].as_u64().unwrap_or(0)}) } else { Value::Null };
                let fws: Vec<Value> = m["firmwares"].as_array().cloned().unwrap_or_default().into_iter()
                    .filter(|f| f["id"].is_string() && f["file"].is_string() && f["sha256"].is_string())
                    .map(|f| json!({"id": f["id"], "name": f["name"].as_str().unwrap_or(f["id"].as_str().unwrap_or("")), "kind": f["kind"].as_str().unwrap_or("intent"),
                        "build": f["build"].as_u64().unwrap_or(0), "notes": f["notes"].as_str().unwrap_or(""), "size": f["size"].as_u64().unwrap_or(0)})).collect();
                let (cur, _) = { let s = self.st.lock().unwrap(); (s["core"].as_str().unwrap_or("0").to_string(), 0) };
                let page_new = m["core"].as_str().map_or(false, |c| newer(c, &cur)) && m["files"]["index.html"].is_string();
                let lite_new = m["lite"]["version"].as_str().map_or(false, |v| newer(v, util::VERSION)) && m["lite"]["sha256"].is_string();
                let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis() as u64).unwrap_or(0);
                let mut latest = m.clone(); latest["base"] = json!(base);
                if lite_new { latest["core"] = m["lite"]["version"].clone(); }        // what the page shows as "the new version"
                self.state(if page_new || lite_new { "available" } else { "current" },
                    json!({"latest": latest, "firmware": fw, "firmwares": fws, "appNew": page_new || lite_new, "liteNew": lite_new, "checked": now}));
            }
        }
        self.st.lock().unwrap().clone()
    }
    fn get(&self, base: &str, rel: &str, kind: &str, text: &str, size: u64) -> Result<Vec<u8>, String> {
        net::get(&format!("{base}{rel}"), &[], |got| self.progress(json!({"kind": kind, "phase": "download",
            "p": if size > 0 { (got as f64 / size as f64).min(1.0) * if kind == "app" { 0.85 } else { 1.0 } } else { 0.5 }, "text": text})))
    }
    /// returns ("reload" | "restart" | error)
    pub fn install(&self) -> Result<&'static str, String> {
        let (m, lite_new) = { let s = self.st.lock().unwrap(); (s["latest"].clone(), s["liteNew"].as_bool().unwrap_or(false)) };
        if !self.st.lock().unwrap()["appNew"].as_bool().unwrap_or(false) { return Err("no app update".into()); }
        let base = m["base"].as_str().unwrap_or("").to_string();
        // the page
        if m["files"]["index.html"].is_string() && m["core"].is_string() {
            let tmp = util::data_dir().join("core-new"); let _ = std::fs::remove_dir_all(&tmp); std::fs::create_dir_all(&tmp).map_err(|e| e.to_string())?;
            for n in CORE_FILES {
                let want = m["files"][n].as_str().ok_or(format!("update.json lists no {n}"))?;
                let b = self.get(&base, &format!("core/{n}"), "app", &format!("Downloading {n}"), m["sizes"][n].as_u64().unwrap_or(0))?;
                if sha(&b) != want { return Err(format!("{n} arrived damaged (checksum)")); }
                std::fs::write(tmp.join(n), b).map_err(|e| e.to_string())?;
            }
            let dst = user_core(); let old = util::data_dir().join("core-old");
            let _ = std::fs::remove_dir_all(&old);
            if dst.exists() { let _ = std::fs::rename(&dst, &old); }
            std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())?;
        }
        self.progress(json!({"kind": "app", "phase": "verify", "p": 0.9, "text": "Every file checked (SHA-256)"}));
        if lite_new {
            let l = &m["lite"];
            let b = self.get(&base, l["file"].as_str().unwrap_or(""), "app", "Downloading Intent Lite", l["size"].as_u64().unwrap_or(0))?;
            if sha(&b) != l["sha256"].as_str().unwrap_or("") { return Err("the app download arrived damaged (checksum)".into()); }
            let exe = util::exe_path(); let new = exe.with_extension("exe.new"); let old = exe.with_extension("exe.old");
            std::fs::write(&new, b).map_err(|e| e.to_string())?;
            let _ = std::fs::remove_file(&old);
            std::fs::rename(&exe, &old).map_err(|e| format!("couldn't swap the app: {e}"))?;
            if let Err(e) = std::fs::rename(&new, &exe) { let _ = std::fs::rename(&old, &exe); return Err(format!("couldn't swap the app: {e}")); }
        }
        self.progress(json!({"kind": "app", "phase": "install", "p": 1, "text": if lite_new { "Installed: restarting Intent" } else { "Installed: reloading" }}));
        let (c, p) = { let x = page(); (x.1, x.2) };
        self.state("updated", json!({"core": c, "page": p, "appNew": false, "restart": false}));
        Ok(if lite_new { "restart" } else { "reload" })
    }

    pub fn flash(&self, id: Option<&str>, show: &(dyn Fn() + Send + Sync)) -> Value {
        let m = self.st.lock().unwrap()["latest"].clone();
        let base = m["base"].as_str().unwrap_or("").to_string();
        let f = match id {
            Some(i) => m["firmwares"].as_array().and_then(|a| a.iter().find(|f| f["id"].as_str() == Some(i)).cloned()),
            None => Some(m["firmware"].clone()),
        };
        let Some(f) = f.filter(|f| f["file"].is_string() && f["sha256"].is_string()) else {
            return json!({"ok": false, "error": if id.is_some() { "that firmware isn't in the update list" } else { "no firmware in the update" }}) };
        let sha256 = f["sha256"].as_str().unwrap().to_string();
        let stock = f["kind"].as_str() == Some("stock");
        let what = if stock { "IROK's original firmware".to_string() } else { format!("firmware build {}", f["build"]) };
        let fp = util::data_dir().join("firmware").join(format!("{}-{}.exe", if stock { "IROK-original".to_string() } else { format!("Intent-firmware-build{}", f["build"]) }, &sha256[..8]));
        let have = std::fs::read(&fp).map(|b| sha(&b) == sha256).unwrap_or(false);
        if !have {
            self.progress(json!({"kind": "fw", "phase": "download", "p": 0, "text": format!("Downloading {what}")}));
            let b = match self.get(&base, f["file"].as_str().unwrap(), "fw", &format!("Downloading {what}"), f["size"].as_u64().unwrap_or(0)) {
                Ok(b) => b, Err(e) => { self.progress(json!({"kind": "fw", "phase": "error", "text": e})); return json!({"ok": false, "error": e}); } };
            if sha(&b) != sha256 { let e = "the firmware download arrived damaged (checksum)"; self.progress(json!({"kind": "fw", "phase": "error", "text": e})); return json!({"ok": false, "error": e}); }
            let _ = std::fs::create_dir_all(fp.parent().unwrap()); let _ = std::fs::write(&fp, b);
        }
        self.progress(json!({"kind": "fw", "phase": "verify", "p": 1, "text": "Firmware checked (SHA-256)"}));
        let ps1 = util::data_dir().join("flash-driver.ps1"); let log = util::data_dir().join("flash-driver.log");
        let _ = std::fs::write(&ps1, FLASH_PS);
        if std::fs::metadata(&log).map(|m| m.len() > 200_000).unwrap_or(false) { let _ = std::fs::remove_file(&log); }
        use std::os::windows::process::CommandExt;
        let child = std::process::Command::new("powershell.exe")
            .args(["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File"]).arg(&ps1).arg("-Exe").arg(&fp).arg("-Log").arg(&log)
            .stdout(std::process::Stdio::piped()).stderr(std::process::Stdio::null()).creation_flags(0x0800_0000).spawn();
        let mut child = match child { Ok(c) => c, Err(e) => return json!({"ok": false, "error": format!("couldn't start PowerShell ({e})")}) };
        let mut result: Option<Value> = None;
        for l in std::io::BufReader::new(child.stdout.take().unwrap()).lines().map_while(Result::ok) {
            let Ok(o) = serde_json::from_str::<Value>(l.trim()) else { continue };
            let stg = o["stage"].as_str().unwrap_or("");
            match stg {
                "progress" => self.progress(json!({"kind": "fw", "phase": "write", "p": o["v"], "text": "Writing"})),
                "status" => self.progress(json!({"kind": "fw", "phase": "status", "text": o["text"]})),
                "done" => { result = Some(json!({"ok": true, "text": o["text"]})); self.progress(json!({"kind": "fw", "phase": "done", "p": 1, "text": o["text"]})); }
                "error" => { result = Some(json!({"ok": false, "error": o["text"]})); self.progress(json!({"kind": "fw", "phase": "error", "text": o["text"]})); }
                "exited" | "timeout" => {
                    result = Some(json!({"ok": false, "unknown": true, "likely": o["full"].as_bool().unwrap_or(false) || o["jump"].as_bool().unwrap_or(false),
                        "error": if stg == "timeout" { "the updater took too long" } else { "the updater closed" }}));
                    self.progress(json!({"kind": "fw", "phase": "check", "text": "Checking the keyboard"}));
                }
                _ => { self.progress(json!({"kind": "fw", "phase": stg, "text": o["text"].as_str().unwrap_or("")})); if stg == "clicked" { show(); } }
            }
        }
        let _ = child.wait();
        result.unwrap_or(json!({"ok": false, "unknown": true, "likely": false, "error": "the updater closed without a final message"}))
    }
}
