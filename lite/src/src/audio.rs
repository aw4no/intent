// System sound: WASAPI loopback on the Windows default output (what you hear: IEMs, speakers ...). When the default
// output changes, it moves to the new one by itself. Samples go into a ring in memory shared with the page:
// header i32 [total frames written, sample rate, channels (2), capacity], then interleaved stereo f32.
// Windows sends nothing while nothing plays: the gap is filled with silence so the page's sound clock keeps running.
use crate::capture::Shared;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use windows::Win32::Media::Audio::*;
use windows::Win32::Media::KernelStreaming::WAVE_FORMAT_EXTENSIBLE;
use windows::Win32::Media::Multimedia::KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
use windows::Win32::Media::Multimedia::WAVE_FORMAT_IEEE_FLOAT;
use windows::Win32::System::Com::*;

pub const HDR: usize = 64;
pub const CAP: usize = 48000;               // 1 s at 48 kHz (enough for the page to fall behind a little)
pub const BYTES: usize = HDR + CAP * 2 * 4;

pub struct Audio { pub on: AtomicBool, pub shared: Arc<Mutex<Option<Shared>>>, pub dev_id: Mutex<String> }

pub fn default_output_id() -> String {
    unsafe {
        let Ok(e) = CoCreateInstance::<_, IMMDeviceEnumerator>(&MMDeviceEnumerator, None, CLSCTX_ALL) else { return String::new() };
        let Ok(d) = e.GetDefaultAudioEndpoint(eRender, eConsole) else { return String::new() };
        let Ok(id) = d.GetId() else { return String::new() };
        let s = id.to_string().unwrap_or_default(); CoTaskMemFree(Some(id.0 as _)); s
    }
}

impl Audio {
    pub fn new() -> Arc<Audio> { Arc::new(Audio { on: AtomicBool::new(false), shared: Arc::new(Mutex::new(None)), dev_id: Mutex::new(String::new()) }) }
    pub fn start(self: &Arc<Self>) {
        if self.on.swap(true, Ordering::SeqCst) { return; }
        let me = self.clone();
        std::thread::Builder::new().name("audio".into()).spawn(move || {
            unsafe { let _ = CoInitializeEx(None, COINIT_MULTITHREADED); }
            while me.on.load(Ordering::SeqCst) {
                if let Err(e) = me.run() { crate::util::log(&format!("audio: {e}")); std::thread::sleep(Duration::from_millis(1000)); }
            }
        }).ok();
    }
    pub fn stop(&self) { self.on.store(false, Ordering::SeqCst); }

    fn write(&self, rate: u32, lr: &[f32]) {
        let mut g = self.shared.lock().unwrap();
        let Some(s) = g.as_mut() else { return };
        if s.len < BYTES || s.ptr.is_null() { return; }
        unsafe {
            let hd = s.ptr as *mut u32;
            let mut total = *hd;
            let data = s.ptr.add(HDR) as *mut f32;
            for f in lr.chunks_exact(2) {
                let i = (total as usize % CAP) * 2;
                *data.add(i) = f[0]; *data.add(i + 1) = f[1];
                total = total.wrapping_add(1);
            }
            *hd.add(1) = rate; *hd.add(2) = 2; *hd.add(3) = CAP as u32;
            std::sync::atomic::fence(Ordering::SeqCst);
            *hd = total;
        }
    }

    fn run(&self) -> windows::core::Result<()> {
        unsafe {
            let en: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)?;
            let dev = en.GetDefaultAudioEndpoint(eRender, eConsole)?;
            let idp = dev.GetId()?; let id = idp.to_string().unwrap_or_default(); CoTaskMemFree(Some(idp.0 as _));
            *self.dev_id.lock().unwrap() = id.clone();
            let client: IAudioClient = dev.Activate(CLSCTX_ALL, None)?;
            let fmt = client.GetMixFormat()?;
            let wf = *fmt;
            let (ch, rate, bits) = (wf.nChannels as usize, wf.nSamplesPerSec, wf.wBitsPerSample);
            let float = wf.wFormatTag as u32 == WAVE_FORMAT_IEEE_FLOAT
                || (wf.wFormatTag as u32 == WAVE_FORMAT_EXTENSIBLE && { let sub = std::ptr::read_unaligned(std::ptr::addr_of!((*(fmt as *const WAVEFORMATEXTENSIBLE)).SubFormat)); sub == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT });
            client.Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2_000_000, 0, fmt, None)?;
            CoTaskMemFree(Some(fmt as _));
            let cap: IAudioCaptureClient = client.GetService()?;
            client.Start()?;
            crate::util::log(&format!("audio: {ch} ch, {rate} Hz, {bits} bit{}", if float { " float" } else { "" }));
            let t0 = Instant::now(); let mut made: u64 = 0; let mut check = Instant::now();
            let mut lr: Vec<f32> = Vec::with_capacity(4096);
            let get = |p: *const u8, i: usize| -> f32 {
                match (float, bits) {
                    (true, 32) => *(p as *const f32).add(i),
                    (_, 16) => *(p as *const i16).add(i) as f32 / 32768.0,
                    (_, 24) => { let b = p.add(i * 3); (((*b as i32) << 8 | (*b.add(1) as i32) << 16 | (*b.add(2) as i32) << 24) >> 8) as f32 / 8388608.0 }
                    (_, 32) => *(p as *const i32).add(i) as f32 / 2147483648.0,
                    _ => 0.0,
                }
            };
            while self.on.load(Ordering::SeqCst) {
                std::thread::sleep(Duration::from_millis(8));
                loop {
                    let n = cap.GetNextPacketSize()?; if n == 0 { break; }
                    let (mut p, mut frames, mut flags) = (std::ptr::null_mut(), 0u32, 0u32);
                    cap.GetBuffer(&mut p, &mut frames, &mut flags, None, None)?;
                    lr.clear();
                    let silent = flags & (AUDCLNT_BUFFERFLAGS_SILENT.0 as u32) != 0;
                    for f in 0..frames as usize {
                        if silent || p.is_null() { lr.extend_from_slice(&[0.0, 0.0]); continue; }
                        let s = |c: usize| get(p, f * ch + c);
                        let (l, r) = match ch {
                            1 => (s(0), s(0)),
                            2 => (s(0), s(1)),
                            // surround: front L/R + centre and sides (FL FR FC LFE BL BR SL SR)
                            _ => { let c = if ch > 2 { s(2) * 0.707 } else { 0.0 };
                                   let (bl, br) = if ch >= 6 { (s(4), s(5)) } else { (0.0, 0.0) };
                                   let (sl, sr) = if ch >= 8 { (s(6), s(7)) } else { (0.0, 0.0) };
                                   (s(0) + c + 0.5 * (bl + sl), s(1) + c + 0.5 * (br + sr)) }
                        };
                        lr.push(l); lr.push(r);
                    }
                    cap.ReleaseBuffer(frames)?;
                    made += frames as u64;
                    self.write(rate, &lr);
                }
                // nothing playing: keep the clock going with silence (never more than 30 ms behind)
                let due = (t0.elapsed().as_secs_f64() * rate as f64) as u64;
                if due > made + (rate as u64 * 3 / 100) {
                    let n = (due - made).min(rate as u64) as usize;
                    lr.clear(); lr.resize(n * 2, 0.0); self.write(rate, &lr); made += n as u64;
                }
                if check.elapsed() > Duration::from_secs(1) {          // the default output changed: follow it
                    check = Instant::now();
                    if default_output_id() != id { crate::util::log("audio: default output changed"); break; }
                }
            }
            let _ = client.Stop();
        }
        Ok(())
    }
}
