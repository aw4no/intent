// The keyboard link: the page's navigator.hid, done by Rust (hidapi, Windows' own HID driver).
// Each HID path (one Windows "top-level collection") is one device for the page, with its one collection, the way the
// page already picks its interfaces (usage page 0xFF01 on the MG75, 0xFFB0 / 0xFF80 on the AE64).
// A device that's open has two handles: one a thread reads from, one writes go through, so a write never waits for a
// read. Input reports are batched: the reader threads append, and one message carries everything since the last one.
use base64::Engine;
use hidapi::{HidApi, HidDevice};
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::ffi::CString;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

pub const VIDS: [u16; 2] = [0x2F81, 0x1CA6];
const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;

struct Open { w: Arc<Mutex<HidDevice>>, stop: Arc<AtomicBool> }

pub struct Hid {
    open: Mutex<HashMap<String, Open>>,
    pub inbox: Arc<Mutex<Vec<Value>>>,          // input reports waiting to go to the page
    wake: Arc<dyn Fn() + Send + Sync>,          // tells the UI thread there's something in the inbox
    known: Mutex<HashMap<String, Value>>,
}

fn dev_json(d: &hidapi::DeviceInfo) -> Value {
    json!({"id": d.path().to_string_lossy(), "vendorId": d.vendor_id(), "productId": d.product_id(),
           "productName": d.product_string().unwrap_or(""), "collections": [{"usagePage": d.usage_page(), "usage": d.usage()}]})
}
fn list_now() -> HashMap<String, Value> {
    let mut m = HashMap::new();
    if let Ok(api) = { #[allow(deprecated)] HidApi::new_without_enumerate() } {
        let mut api = api;
        for v in VIDS { let _ = api.add_devices(v, 0); }
        for d in api.device_list() { let j = dev_json(d); m.insert(j["id"].as_str().unwrap_or("").to_string(), j); }
    }
    m
}
fn matches(d: &Value, filters: &[Value]) -> bool {
    if filters.is_empty() { return true; }
    let c = &d["collections"][0];
    filters.iter().any(|f| {
        let ok = |k: &str, v: &Value| f.get(k).map_or(true, |x| x.as_u64() == v.as_u64());
        ok("vendorId", &d["vendorId"]) && ok("productId", &d["productId"]) && ok("usagePage", &c["usagePage"]) && ok("usage", &c["usage"])
    })
}
/// report descriptor -> does it use numbered reports (a Report ID item, tag 0x84)?
fn numbered(dev: &HidDevice) -> bool {
    let mut b = vec![0u8; 4096];
    let Ok(n) = dev.get_report_descriptor(&mut b) else { return false };
    let mut i = 0;
    while i < n {
        let p = b[i];
        if p == 0xFE { i += 3 + *b.get(i + 1).unwrap_or(&0) as usize; continue; }   // long item
        if p & 0xFC == 0x84 { return true; }
        i += 1 + [0, 1, 2, 4][(p & 3) as usize];
    }
    false
}

impl Hid {
    pub fn new(wake: Arc<dyn Fn() + Send + Sync>) -> Arc<Hid> {
        let h = Arc::new(Hid { open: Mutex::new(HashMap::new()), inbox: Arc::new(Mutex::new(Vec::new())), wake, known: Mutex::new(list_now()) });
        // plugged in / unplugged: compare the list every 1.5 s (enumerating only our two vendors is cheap)
        let w = Arc::downgrade(&h);
        std::thread::spawn(move || loop {
            std::thread::sleep(std::time::Duration::from_millis(1500));
            let Some(h) = w.upgrade() else { break };
            let now = list_now();
            let mut known = h.known.lock().unwrap();
            let gone: Vec<String> = known.keys().filter(|k| !now.contains_key(*k)).cloned().collect();
            let added: Vec<Value> = now.iter().filter(|(k, _)| !known.contains_key(*k)).map(|(_, v)| v.clone()).collect();
            if gone.is_empty() && added.is_empty() { continue; }
            for g in &gone { h.close(g); }
            *known = now; drop(known);
            h.push(json!({"ev": "hid:change", "added": added, "removed": gone}));
        });
        h
    }
    fn push(&self, v: Value) {
        let mut b = self.inbox.lock().unwrap();
        let first = b.is_empty(); b.push(v); drop(b);
        if first { (self.wake)(); }
    }
    pub fn list(&self, filters: &[Value]) -> Value {
        let now = list_now();
        let mut v: Vec<Value> = now.values().filter(|d| matches(d, filters)).cloned().collect();
        v.sort_by(|a, b| a["id"].as_str().cmp(&b["id"].as_str()));
        *self.known.lock().unwrap() = now;
        Value::Array(v)
    }
    pub fn open(self: &Arc<Self>, id: &str) -> Result<(), String> {
        if self.open.lock().unwrap().contains_key(id) { return Ok(()); }
        let api = { #[allow(deprecated)] HidApi::new_without_enumerate() }.map_err(|e| e.to_string())?;
        let p = CString::new(id).map_err(|_| "bad id")?;
        let r = api.open_path(&p).map_err(|e| format!("couldn't open the keyboard: {e}"))?;
        let w = api.open_path(&p).map_err(|e| format!("couldn't open the keyboard: {e}"))?;
        let num = numbered(&w);
        let stop = Arc::new(AtomicBool::new(false));
        let (st, me, idc) = (stop.clone(), Arc::downgrade(self), id.to_string());
        std::thread::Builder::new().name("hid-read".into()).spawn(move || {
            let mut buf = vec![0u8; 1024];
            while !st.load(Ordering::Relaxed) {
                match r.read_timeout(&mut buf, 100) {
                    Ok(0) => {}
                    Ok(n) => {
                        let (rid, d) = if num { (buf[0], &buf[1..n]) } else { (0, &buf[..n]) };
                        if let Some(h) = me.upgrade() { h.push(json!({"ev": "hid:in", "dev": idc, "r": rid, "d": B64.encode(d)})); }
                    }
                    Err(_) => {                       // unplugged / the handle died
                        if let Some(h) = me.upgrade() { h.open.lock().unwrap().remove(&idc); h.push(json!({"ev": "hid:lost", "dev": idc})); }
                        break;
                    }
                }
            }
        }).map_err(|e| e.to_string())?;
        self.open.lock().unwrap().insert(id.to_string(), Open { w: Arc::new(Mutex::new(w)), stop });
        Ok(())
    }
    pub fn close(&self, id: &str) {
        if let Some(o) = self.open.lock().unwrap().remove(id) { o.stop.store(true, Ordering::Relaxed); }
    }
    pub fn send(&self, id: &str, rid: u8, data: &[u8]) -> Result<(), String> {
        let w = self.open.lock().unwrap().get(id).map(|o| o.w.clone()).ok_or("the keyboard isn't open")?;
        let mut b = Vec::with_capacity(data.len() + 1); b.push(rid); b.extend_from_slice(data);
        let r = w.lock().unwrap().write(&b);
        r.map(|_| ()).map_err(|e| format!("write failed: {e}"))
    }
    pub fn take(&self) -> Vec<Value> { std::mem::take(&mut *self.inbox.lock().unwrap()) }
    pub fn known_ids(&self) -> HashSet<String> { self.known.lock().unwrap().keys().cloned().collect() }
}
