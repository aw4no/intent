// Intent Lite: the page's view of the app. Runs before the page. Gives the page the same things the Electron app
// did, done by the Rust side: window.mg75app (updates, flashing, the focused app), navigator.hid (the keyboard) and
// getDisplayMedia (screen + system sound, no picker). Screen pictures and sound arrive in memory shared with the app
// (no copies through messages); everything else is small JSON messages.
(() => {
  if (window.__intentLite || !window.chrome || !window.chrome.webview || !window.ipc) return;
  window.__intentLite = true;
  const wv = window.chrome.webview;
  let seq = 0; const pend = new Map(), evs = {};
  const call = (op, a = {}) => new Promise((res, rej) => { const id = ++seq; pend.set(id, {res, rej}); window.ipc.postMessage(JSON.stringify(Object.assign({id, op}, a))); });
  const on = (ev, cb) => { (evs[ev] = evs[ev] || new Set()).add(cb); return () => evs[ev].delete(cb); };
  const emit = (ev, d) => { for (const cb of [...(evs[ev] || [])]) try { cb(d); } catch (e) { console.error(e); } };
  const err = (m, name) => { try { return new DOMException(m, name || "NetworkError"); } catch (e) { return new Error(m); } };
  const b64 = u => { let s = ""; for (let i = 0; i < u.length; i += 0x8000) s += String.fromCharCode.apply(null, u.subarray(i, i + 0x8000)); return btoa(s); };
  const unb64 = s => { const b = atob(s), u = new Uint8Array(b.length); for (let i = 0; i < b.length; i++) u[i] = b.charCodeAt(i); return u; };
  const bytes = d => d instanceof Uint8Array ? d : ArrayBuffer.isView(d) ? new Uint8Array(d.buffer, d.byteOffset, d.byteLength) : new Uint8Array(d);

  // ---- the Electron app's things the page saved (first start only): stored where the page doesn't have its own yet
  try {
    const imp = window.__intentImport;
    if (imp && !localStorage.getItem("intent-lite-imported")) {
      let n = 0; for (const [k, v] of Object.entries(imp)) if (localStorage.getItem(k) === null) { localStorage.setItem(k, v); n++; }
      localStorage.setItem("intent-lite-imported", String(Date.now())); setTimeout(() => call("imported", {n}).catch(() => {}), 0);
    }
  } catch (e) {}
  delete window.__intentImport;

  // ---- messages from the app
  let vbuf = null, vgen = -1, abuf = null;
  const onMsg = m => {
    if (!m) return;
    if (m.id !== undefined && !m.ev) { const p = pend.get(m.id); if (!p) return; pend.delete(m.id); m.ok ? p.res(m.res) : p.rej(err(m.err || "failed", m.name)); return; }
    if (m.ev === "batch") { for (const x of m.d) onMsg(x); return; }
    if (m.ev === "hid:in") return hidIn(m);
    if (m.ev === "hid:change") return hidChange(m);
    if (m.ev === "hid:lost") { const d = devs.get(m.dev); if (d) d.opened = false; return; }
    if (m.ev === "v") return videoFrame(m);
    emit(m.ev, m.d);
  };
  wv.addEventListener("message", e => onMsg(e.data));
  wv.addEventListener("sharedbufferreceived", e => {
    const meta = e.additionalData || {}, buf = e.getBuffer();
    if (meta.kind === "video") { vbuf = buf; vgen = meta.gen; } else if (meta.kind === "audio") { abuf = buf; aLast = -1; }
  });

  window.mg75app = {
    isApp: true, lite: true, platform: "win32",
    info: () => call("app:info"), checkUpdates: () => call("upd:check"), installApp: () => call("upd:install"),
    flashKeyboard: id => call("upd:flash", {fw: typeof id === "string" ? id : null}),
    onProgress: cb => on("upd:progress", cb), onOpen: cb => on("upd:open", cb), restart: () => call("app:restart"),
    onUpdate: cb => on("upd:state", cb), onFocus: cb => on("focus:changed", cb), focusNow: () => call("focus:now"),
  };

  // ---- navigator.hid
  class HIDDevice extends EventTarget {
    constructor(j) { super(); this._id = j.id; this.vendorId = j.vendorId; this.productId = j.productId; this.productName = j.productName || "";
      this.collections = (j.collections || []).map(c => ({usagePage: c.usagePage, usage: c.usage, type: 1, children: [], inputReports: [], outputReports: [], featureReports: []}));
      this.opened = false; this.oninputreport = null; }
    async open() { if (this.opened) return; await call("hid:open", {dev: this._id}); this.opened = true; }
    async close() { this.opened = false; await call("hid:close", {dev: this._id}).catch(() => {}); }
    async forget() { await this.close(); }
    async sendReport(r, data) {
      if (!this.opened) throw err("The device must be opened first.", "InvalidStateError");
      await call("hid:send", {dev: this._id, r: r & 255, d: b64(bytes(data))});
    }
    async sendFeatureReport() { throw err("Feature reports aren't used by Intent.", "NotSupportedError"); }
    async receiveFeatureReport() { throw err("Feature reports aren't used by Intent.", "NotSupportedError"); }
  }
  const devs = new Map(), dev = j => { let d = devs.get(j.id); if (!d) { d = new HIDDevice(j); devs.set(j.id, d); } return d; };
  const hid = new EventTarget(); hid.onconnect = null; hid.ondisconnect = null;
  function hidIn(m) {
    const d = devs.get(m.dev); if (!d) return;
    const u = unb64(m.d), e = new Event("inputreport"); e.device = d; e.reportId = m.r; e.data = new DataView(u.buffer);
    d.dispatchEvent(e); if (typeof d.oninputreport === "function") d.oninputreport(e);
  }
  function hidChange(m) {
    for (const id of m.removed || []) { const d = devs.get(id); if (!d) continue; d.opened = false; devs.delete(id);
      const e = new Event("disconnect"); e.device = d; hid.dispatchEvent(e); if (typeof hid.ondisconnect === "function") hid.ondisconnect(e); }
    for (const j of m.added || []) { const d = dev(j);
      const e = new Event("connect"); e.device = d; hid.dispatchEvent(e); if (typeof hid.onconnect === "function") hid.onconnect(e); }
  }
  hid.getDevices = async () => (await call("hid:list", {filters: []})).map(dev);
  // the Electron app's choice: the keyboard's settings interface first (AE64: its settings, then its updater mode)
  hid.requestDevice = async (o = {}) => {
    const l = await call("hid:list", {filters: o.filters || []}), has = (x, p) => (x.collections || []).some(c => c.usagePage === p);
    const d = l.find(x => x.vendorId === 0x2F81 && has(x, 0xFF01)) || l.find(x => x.vendorId === 0x2F81)
      || l.find(x => x.vendorId === 0x1CA6 && has(x, 0xFFB0)) || l.find(x => x.vendorId === 0x1CA6 && has(x, 0xFF80)) || l[0];
    return d ? [dev(d)] : [];
  };
  try { Object.defineProperty(Navigator.prototype, "hid", {get: () => hid, configurable: true}); } catch (e) {}
  try { Object.defineProperty(navigator, "hid", {value: hid, configurable: true}); } catch (e) {}

  // ---- screen + system sound (no picker): tracks fed from the shared memory
  const live = {v: new Set(), a: new Set()};
  let want = {w: 256, h: 144, fps: 10};
  const sync = () => call("cap", {video: live.v.size > 0, audio: live.a.size > 0, w: want.w, h: want.h, fps: want.fps}).catch(() => {});
  const num = (c, k, d) => { const x = c && c[k]; return typeof x === "number" ? x : x && (x.max || x.ideal || x.exact) || d; };
  function track(kind) {
    const g = new MediaStreamTrackGenerator({kind}), w = g.writable.getWriter(), set = kind === "video" ? live.v : live.a, me = {g, w};
    const stop0 = g.stop.bind(g);
    g.stop = () => { if (set.delete(me)) sync(); try { w.close().catch(() => {}); } catch (e) {} stop0(); };
    if (kind === "video") g.applyConstraints = async c => { want = {w: num(c, "width", want.w), h: num(c, "height", want.h), fps: num(c, "frameRate", want.fps)}; sync(); };
    set.add(me); return g;
  }
  function videoFrame(m) {
    if (!vbuf || m.g !== vgen || !live.v.size) return;
    const slotBytes = m.w * m.h * 4;
    if (64 + (m.s + 1) * slotBytes > vbuf.byteLength) return;
    let f; try { f = new VideoFrame(new Uint8Array(vbuf, 64 + m.s * slotBytes, slotBytes), {format: "BGRX", codedWidth: m.w, codedHeight: m.h, timestamp: Math.round(performance.now() * 1000)}); } catch (e) { return; }
    for (const t of live.v) { if (t.g.readyState === "ended") { live.v.delete(t); continue; } t.w.write(f.clone()).catch(() => {}); }
    f.close();
  }
  // sound: always in 10 ms chunks of one size. Chromium treats a chunk of a new size as a format change, and many of
  // those in a row crash its audio track; what's left over waits for the next round.
  let aLast = -1, aTs = 0;
  setInterval(() => {
    if (!abuf || !live.a.size) return;
    const h = new Uint32Array(abuf, 0, 4), total = h[0], rate = h[1] || 48000, cap = h[3] || 48000, ch = Math.round(rate / 100);
    if (aLast < 0) { aLast = total; aTs = performance.now() * 1000; return; }
    let n = (total - aLast) >>> 0;
    if (n > cap / 2) { aLast = (total - ch * 2) >>> 0; n = ch * 2; }          // fell behind (or the app restarted): skip ahead
    const ring = new Float32Array(abuf, 64, cap * 2);
    for (; n >= ch; n -= ch) {
      const out = new Float32Array(ch * 2);
      for (let i = 0; i < ch; i++) { const j = ((aLast + i) % cap) * 2; out[i * 2] = ring[j]; out[i * 2 + 1] = ring[j + 1]; }
      aLast = (aLast + ch) >>> 0;
      let a; try { a = new AudioData({format: "f32", sampleRate: rate, numberOfFrames: ch, numberOfChannels: 2, timestamp: Math.round(aTs), data: out}); } catch (e) { return; }
      aTs += ch / rate * 1e6;
      for (const t of live.a) { if (t.g.readyState === "ended") { live.a.delete(t); continue; } t.w.write(a.clone()).catch(() => {}); }
      a.close();
    }
  }, 10);
  if (navigator.mediaDevices) navigator.mediaDevices.getDisplayMedia = async (o = {}) => {
    const tracks = [];
    if (o.video !== false) { want = {w: num(o.video, "width", 256), h: num(o.video, "height", 144), fps: num(o.video, "frameRate", 10)}; tracks.push(track("video")); }
    if (o.audio || o.systemAudio === "include") tracks.push(track("audio"));
    await sync();
    return new MediaStream(tracks);
  };
  call("hello").catch(() => {});                  // a new page: no tracks yet; the app hands over its shared memory again
})();
