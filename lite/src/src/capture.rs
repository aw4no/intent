// The screen, on the graphics card. DXGI Desktop Duplication hands over each new desktop image as a GPU texture; it's
// copied (GPU to GPU) into a texture with a full mip chain, the card builds the smaller sizes (GenerateMips: each level
// is the 2 x 2 average of the one above), and only the one level the lighting asked for (256 x 144-ish for the colour
// effects, larger for HUD bars and numbers) comes back to RAM - straight into memory the page shares with this
// process, so the page never gets a copy of the full screen and nothing goes through a message.
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use windows::core::Interface;
use windows::Win32::Foundation::HMODULE;
use windows::Win32::Graphics::Direct3D::*;
use windows::Win32::Graphics::Direct3D11::*;
use windows::Win32::Graphics::Dxgi::Common::*;
use windows::Win32::Graphics::Dxgi::*;

pub const HDR: usize = 64;                     // header: i32 seq, slot, w, h, slot bytes
/// memory shared with the page (a WebView2 shared buffer), written only under this lock
pub struct Shared { pub ptr: *mut u8, pub len: usize, pub gen: u32 }
unsafe impl Send for Shared {}

#[derive(Clone, Copy, PartialEq)]
pub struct Want { pub w: u32, pub h: u32, pub fps: u32 }

pub struct Cap {
    pub want: Mutex<Want>,
    pub on: AtomicBool,
    pub display: Mutex<Option<String>>,       // \\.\DISPLAY2 ...; None = the main screen
    pub shared: Arc<Mutex<Option<Shared>>>,
    pub restart: AtomicBool,
    need: AtomicU32,                           // bytes the shared buffer must hold (asked of the UI thread)
}

pub struct Hooks {
    pub need_buffer: Box<dyn Fn(usize) + Send + Sync>,    // UI thread: make a shared buffer this big, hand it to the page
    pub frame: Box<dyn Fn(u32, u32, u32, u32, u32) + Send + Sync>, // (gen, seq, slot, w, h): a new picture is in the buffer
}

impl Cap {
    pub fn new() -> Arc<Cap> {
        Arc::new(Cap { want: Mutex::new(Want { w: 256, h: 144, fps: 10 }), on: AtomicBool::new(false), display: Mutex::new(None),
            shared: Arc::new(Mutex::new(None)), restart: AtomicBool::new(false), need: AtomicU32::new(0) })
    }
    pub fn start(self: &Arc<Self>, hooks: Arc<Hooks>) {
        if self.on.swap(true, Ordering::SeqCst) { return; }
        let me = self.clone();
        std::thread::Builder::new().name("capture".into()).spawn(move || {
            while me.on.load(Ordering::SeqCst) {
                me.restart.store(false, Ordering::SeqCst);
                if let Err(e) = me.run(&hooks) { crate::util::log(&format!("capture: {e}")); }
                if me.on.load(Ordering::SeqCst) && !me.restart.load(Ordering::SeqCst) { std::thread::sleep(Duration::from_millis(1000)); }
            }
        }).ok();
    }
    pub fn stop(&self) { self.on.store(false, Ordering::SeqCst); }

    fn output(&self) -> windows::core::Result<(IDXGIAdapter1, IDXGIOutput)> {
        let want = self.display.lock().unwrap().clone();
        let f: IDXGIFactory1 = unsafe { CreateDXGIFactory1()? };
        let mut first = None;
        let mut i = 0;
        while let Ok(a) = unsafe { f.EnumAdapters1(i) } {
            let mut j = 0;
            while let Ok(o) = unsafe { a.EnumOutputs(j) } {
                let d = unsafe { o.GetDesc()? };
                let name = String::from_utf16_lossy(&d.DeviceName[..d.DeviceName.iter().position(|&c| c == 0).unwrap_or(0)]);
                let main = d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0;
                if want.as_deref() == Some(name.as_str()) { return Ok((a, o)); }
                if want.is_none() && main { return Ok((a, o)); }
                if first.is_none() { first = Some((a.clone(), o.clone())); }
                j += 1;
            }
            i += 1;
        }
        first.ok_or_else(|| windows::core::Error::from(DXGI_ERROR_NOT_FOUND))
    }

    fn run(&self, hooks: &Hooks) -> windows::core::Result<()> {
        let (adapter, output) = self.output()?;
        let (mut dev, mut ctx) = (None, None);
        unsafe { D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, HMODULE::default(), D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            None, D3D11_SDK_VERSION, Some(&mut dev), None, Some(&mut ctx))?; }
        let (dev, ctx): (ID3D11Device, ID3D11DeviceContext) = (dev.unwrap(), ctx.unwrap());
        // 8-bit BGRA even on an HDR desktop (Windows converts); older Windows: the plain call
        let dup: IDXGIOutputDuplication = match output.cast::<IDXGIOutput5>() {
            Ok(o5) => unsafe { o5.DuplicateOutput1(&dev, 0, &[DXGI_FORMAT_B8G8R8A8_UNORM])? },
            Err(_) => unsafe { output.cast::<IDXGIOutput1>()?.DuplicateOutput(&dev)? },
        };
        let dd = unsafe { dup.GetDesc() };
        let (sw, sh) = (dd.ModeDesc.Width, dd.ModeDesc.Height);
        let md = D3D11_TEXTURE2D_DESC { Width: sw, Height: sh, MipLevels: 0, ArraySize: 1, Format: DXGI_FORMAT_B8G8R8A8_UNORM,
            SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 }, Usage: D3D11_USAGE_DEFAULT,
            BindFlags: (D3D11_BIND_RENDER_TARGET.0 | D3D11_BIND_SHADER_RESOURCE.0) as u32, CPUAccessFlags: 0, MiscFlags: D3D11_RESOURCE_MISC_GENERATE_MIPS.0 as u32 };
        let mut mip = None; unsafe { dev.CreateTexture2D(&md, None, Some(&mut mip))?; }
        let mip = mip.unwrap();
        let mut srv = None; unsafe { dev.CreateShaderResourceView(&mip, None, Some(&mut srv))?; }
        let srv = srv.unwrap();
        let levels = 32 - sw.max(sh).leading_zeros();
        let mut staging: Option<(u32, ID3D11Texture2D)> = None;
        let mut seq: u32 = 0;
        let mut last = Instant::now() - Duration::from_secs(1);
        crate::util::log(&format!("capture: {sw} x {sh}, {levels} levels"));
        while self.on.load(Ordering::SeqCst) && !self.restart.load(Ordering::SeqCst) {
            let want = *self.want.lock().unwrap();
            let gap = Duration::from_millis(1000 / want.fps.clamp(1, 60) as u64);
            let since = last.elapsed(); if since < gap { std::thread::sleep(gap - since); }
            let mut info = DXGI_OUTDUPL_FRAME_INFO::default();
            let mut res: Option<IDXGIResource> = None;
            match unsafe { dup.AcquireNextFrame(200, &mut info, &mut res) } {
                Ok(()) => {}
                Err(e) if e.code() == DXGI_ERROR_WAIT_TIMEOUT => continue,      // nothing changed on screen
                Err(e) => return Err(e),                                         // ACCESS_LOST (mode change, UAC, lock screen): start over
            }
            let fresh = info.LastPresentTime != 0;                               // 0: only the mouse moved
            if fresh {
                if let Some(r) = &res { if let Ok(t) = r.cast::<ID3D11Texture2D>() { unsafe { ctx.CopySubresourceRegion(&mip, 0, 0, 0, 0, &t, 0, None); } } }
            }
            unsafe { let _ = dup.ReleaseFrame(); }
            if !fresh { continue; }
            unsafe { ctx.GenerateMips(&srv); }
            // the smallest level still at least as big as asked
            let mut l = 0; while l + 1 < levels && (sw >> (l + 1)) >= want.w && (sh >> (l + 1)) >= want.h { l += 1; }
            let (w, h) = ((sw >> l).max(1), (sh >> l).max(1));
            if staging.as_ref().map(|s| s.0) != Some(l) {
                let sd = D3D11_TEXTURE2D_DESC { Width: w, Height: h, MipLevels: 1, ArraySize: 1, Format: DXGI_FORMAT_B8G8R8A8_UNORM,
                    SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 }, Usage: D3D11_USAGE_STAGING, BindFlags: 0,
                    CPUAccessFlags: D3D11_CPU_ACCESS_READ.0 as u32, MiscFlags: 0 };
                let mut t = None; unsafe { dev.CreateTexture2D(&sd, None, Some(&mut t))?; }
                staging = Some((l, t.unwrap()));
            }
            let st = &staging.as_ref().unwrap().1;
            unsafe { ctx.CopySubresourceRegion(st, 0, 0, 0, 0, &mip, l, None); }
            let slot_bytes = (w * h * 4) as usize;
            let need = HDR + 2 * slot_bytes;
            let mut lock = self.shared.lock().unwrap();
            let ok = lock.as_ref().map_or(false, |s| s.len >= need && !s.ptr.is_null());
            if !ok {
                drop(lock);
                if self.need.swap(need as u32, Ordering::SeqCst) != need as u32 { (hooks.need_buffer)(need); }
                last = Instant::now(); continue;
            }
            let s = lock.as_mut().unwrap();
            let mut m = D3D11_MAPPED_SUBRESOURCE::default();
            unsafe { ctx.Map(st, 0, D3D11_MAP_READ, 0, Some(&mut m))?; }
            seq = seq.wrapping_add(1);
            let slot = seq & 1;
            unsafe {
                let dst = s.ptr.add(HDR + slot as usize * slot_bytes);
                for y in 0..h as usize {
                    std::ptr::copy_nonoverlapping((m.pData as *const u8).add(y * m.RowPitch as usize), dst.add(y * w as usize * 4), w as usize * 4);
                }
                ctx.Unmap(st, 0);
                let hd = s.ptr as *mut i32;
                *hd.add(1) = slot as i32; *hd.add(2) = w as i32; *hd.add(3) = h as i32; *hd.add(4) = slot_bytes as i32;
                std::sync::atomic::fence(Ordering::SeqCst);
                *hd = seq as i32;
            }
            let gen = s.gen; drop(lock);
            (hooks.frame)(gen, seq, slot, w, h);
            last = Instant::now();
        }
        Ok(())
    }
}

/// the screens, for the tray menu: (device name, label)
pub fn displays() -> Vec<(String, String)> {
    let mut v = Vec::new();
    let Ok(f) = (unsafe { CreateDXGIFactory1::<IDXGIFactory1>() }) else { return v };
    let mut i = 0;
    while let Ok(a) = unsafe { f.EnumAdapters1(i) } {
        let mut j = 0;
        while let Ok(o) = unsafe { a.EnumOutputs(j) } {
            if let Ok(d) = unsafe { o.GetDesc() } {
                let name = String::from_utf16_lossy(&d.DeviceName[..d.DeviceName.iter().position(|&c| c == 0).unwrap_or(0)]);
                let r = d.DesktopCoordinates; let main = r.left == 0 && r.top == 0;
                if !v.iter().any(|(n, _): &(String, String)| *n == name) {
                    v.push((name, format!("Screen {}: {} x {}{}", v.len() + 1, r.right - r.left, r.bottom - r.top, if main { " (main)" } else { "" })));
                }
            }
            j += 1;
        }
        i += 1;
    }
    v
}
