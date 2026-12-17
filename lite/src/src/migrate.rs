// First start: bring over what the Electron Intent kept in its page storage (lighting looks, Auto Switch rules,
// calibration backups, the switch library, ...). Chromium keeps localStorage in LevelDB: a copy of the folder is read
// (the original is never touched; it may be in use), and every key of the file:// page is handed to the new page,
// which stores those it doesn't have yet.
use rusty_leveldb::{LdbIterator, Options, DB};
use serde_json::{Map, Value};

fn decode(b: &[u8]) -> Option<String> {
    match b.first()? {
        0 => { let u: Vec<u16> = b[1..].chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])).collect(); Some(String::from_utf16_lossy(&u)) }
        1 => Some(b[1..].iter().map(|&c| c as char).collect()),
        _ => None,
    }
}

pub fn electron_storage() -> Option<Value> {
    let src = crate::util::electron_dir().join("Local Storage").join("leveldb");
    if !src.is_dir() { return None; }
    let tmp = std::env::temp_dir().join(format!("intent-import-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&tmp); std::fs::create_dir_all(&tmp).ok()?;
    for e in std::fs::read_dir(&src).ok()?.flatten() {
        let n = e.file_name(); if n == "LOCK" { continue; }
        let _ = std::fs::copy(e.path(), tmp.join(&n));
    }
    let mut out = Map::new();
    let mut o = Options::default(); o.create_if_missing = false;
    if let Ok(mut db) = DB::open(&tmp, o) {
        if let Ok(mut it) = db.new_iter() {
            let (mut k, mut v) = (Vec::new(), Vec::new());
            while it.advance() {
                if !it.current(&mut k, &mut v) { continue; }
                if !k.starts_with(b"_file://") { continue; }
                let Some(z) = k.iter().position(|&c| c == 0) else { continue };
                if let (Some(key), Some(val)) = (decode(&k[z + 1..]), decode(&v)) { out.insert(key, Value::String(val)); }
            }
        }
    }
    let _ = std::fs::remove_dir_all(&tmp);
    crate::util::log(&format!("import: {} keys from the Electron app", out.len()));
    if out.is_empty() { None } else { Some(Value::Object(out)) }
}
