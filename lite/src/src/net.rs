// HTTPS GET through Windows' own WinHTTP (system certificates and proxy; no TLS library in the app).
use windows::core::HSTRING;
use windows::Win32::Networking::WinHttp::*;

struct H(*mut core::ffi::c_void);
impl Drop for H { fn drop(&mut self) { if !self.0.is_null() { unsafe { let _ = WinHttpCloseHandle(self.0); } } } }

pub fn get(url: &str, headers: &[(&str, &str)], mut on_bytes: impl FnMut(usize)) -> Result<Vec<u8>, String> {
    let rest = url.strip_prefix("https://").ok_or("https only")?;
    let (host, path) = match rest.find('/') { Some(i) => (&rest[..i], &rest[i..]), None => (rest, "/") };
    unsafe {
        let s = H(WinHttpOpen(&HSTRING::from("Intent"), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, None, None, 0));
        if s.0.is_null() { return Err("no connection (WinHTTP)".into()); }
        let _ = WinHttpSetTimeouts(s.0, 10_000, 10_000, 20_000, 60_000);
        let c = H(WinHttpConnect(s.0, &HSTRING::from(host), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if c.0.is_null() { return Err("no connection to GitHub (offline?)".into()); }
        let r = H(WinHttpOpenRequest(c.0, &HSTRING::from("GET"), &HSTRING::from(path), None, None, std::ptr::null_mut(), WINHTTP_FLAG_SECURE));
        if r.0.is_null() { return Err("request failed".into()); }
        let mut hs = String::from("Cache-Control: no-cache\r\nUser-Agent: Intent\r\n");
        for (k, v) in headers { hs.push_str(&format!("{k}: {v}\r\n")); }
        let hw: Vec<u16> = hs.encode_utf16().collect();
        if WinHttpSendRequest(r.0, Some(&hw), None, 0, 0, 0).is_err() || WinHttpReceiveResponse(r.0, std::ptr::null_mut()).is_err() {
            return Err("no connection to GitHub (offline?)".into());
        }
        let mut code: u32 = 0; let mut len = 4u32;
        let _ = WinHttpQueryHeaders(r.0, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, None, Some(&mut code as *mut u32 as *mut _), &mut len, std::ptr::null_mut());
        if code != 200 { return Err(format!("HTTP {code}")); }
        let mut out = Vec::new();
        loop {
            let mut avail = 0u32;
            if WinHttpQueryDataAvailable(r.0, &mut avail).is_err() { return Err("download interrupted".into()); }
            if avail == 0 { break; }
            let start = out.len(); out.resize(start + avail as usize, 0);
            let mut got = 0u32;
            if WinHttpReadData(r.0, out[start..].as_mut_ptr() as *mut _, avail, &mut got).is_err() { return Err("download interrupted".into()); }
            out.truncate(start + got as usize);
            on_bytes(out.len());
            if got == 0 { break; }
        }
        Ok(out)
    }
}
