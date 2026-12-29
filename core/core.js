// Intent core (updatable): window, tray, start with Windows, keyboard / screen / sound permissions,
// self-update from github.com/aw4no/intent, and the focused-app watcher for Auto Switch.
const { app, BrowserWindow, Tray, Menu, session, desktopCapturer, screen, nativeImage, ipcMain, net, powerMonitor, shell } = require("electron");
const path = require("path"), fs = require("fs"), crypto = require("crypto"), { spawn } = require("child_process");

module.exports = function start(ctx) {
  const VID = 0x2F81, AE64_VID = 0x1CA6;                    // IROK MG75 V2, Everglide AE64 Pro
  const SOURCE = process.env.MG75_UPDATE_SOURCE || "https://raw.githubusercontent.com/aw4no/intent/main/";   // (env: build-machine tests only)
  const CORE_FILES = ["core.js", "preload.js", "index.html", "icon.png", "tray.png", "version.json"];
  const running = ctx.version || {core: "0.0.0", page: 0};
  if (!app.requestSingleInstanceLock()) { app.quit(); return; }
  app.commandLine.appendSwitch("disable-renderer-backgrounding");
  app.commandLine.appendSwitch("disable-background-timer-throttling");
  app.commandLine.appendSwitch("disable-backgrounding-occluded-windows");
  app.setAppUserModelId("Intent");

  let win = null, tray = null, quitting = false;
  const ud = app.getPath("userData");
  const setFile = path.join(ud, "app-settings.json");
  let settings = {display: null, firstRun: true};
  try { settings = Object.assign(settings, JSON.parse(fs.readFileSync(setFile, "utf8"))); } catch (e) {}
  const saveSettings = () => { try { fs.writeFileSync(setFile, JSON.stringify(settings)); } catch (e) {} };
  const file = n => path.join(ctx.coreDir, n);
  const startHidden = process.argv.includes("--hidden");
  const upd = {state: "idle", core: running.core, page: running.page, latest: null, restart: false, firmware: null, error: "", checked: 0};

  function show() { if (!win) return; if (win.isMinimized()) win.restore(); win.show(); win.focus(); }
  function send(ch, d) { if (win && !win.isDestroyed()) win.webContents.send(ch, d); }
  function createWindow() {
    win = new BrowserWindow({
      width: 1600, height: 1000, minWidth: 900, minHeight: 600, show: false, backgroundColor: "#000000", title: "Intent",
      icon: nativeImage.createFromPath(file("icon.png")),
      webPreferences: {preload: file("preload.js"), contextIsolation: true, backgroundThrottling: false, sandbox: true, spellcheck: false},   // no spellchecker: no dictionaries in memory
    });
    win.removeMenu();
    win.loadFile(file("index.html"));
    // the lighting lives in this page: if it dies (a GPU driver reset, out of memory) or hangs, it comes back by itself
    win.webContents.on("render-process-gone", (e, d) => flEv("page-gone", {reason: d && d.reason, code: d && d.exitCode}));
    win.webContents.on("render-process-gone", (e, d) => { if (d && d.reason !== "clean-exit") setTimeout(() => revive(d.reason), 1000); });
    let hang = null;
    win.on("unresponsive", () => flEv("page-hang", {}));
    win.on("unresponsive", () => { clearTimeout(hang); hang = setTimeout(() => revive("not responding"), 15000); });
    win.on("responsive", () => clearTimeout(hang));
    win.once("ready-to-show", () => { if (!startHidden) win.show(); });
    win.on("close", e => { if (!quitting) { e.preventDefault(); win.hide(); } });
  }
  // at most 3 times in 10 minutes, so a page that can't start doesn't keep the PC busy reloading it
  const revives = [], logFile = path.join(ud, "intent-log.txt");
  const log = m => { try { fs.appendFileSync(logFile, new Date().toISOString() + " " + m + "\n"); if (fs.statSync(logFile).size > 200000) fs.renameSync(logFile, logFile + ".old"); } catch (e) {} };
  // flight recorder (1.1.112): the page's log, a file a day in <userData>/flight, kept 14 days and 60 MB at most
  const flDir = path.join(ud, "flight");
  const flDay = () => { const d = new Date(); return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`; };
  function flAppend(items) {
    try {
      if (!Array.isArray(items) || !items.length) return;
      fs.mkdirSync(flDir, {recursive: true});
      let out = "";
      for (const x of items.slice(0, 5000)) { let j; try { j = JSON.stringify(x); } catch (e) { continue; } if (j && j.length < 20000) out += j + "\n"; }
      if (out) fs.appendFileSync(path.join(flDir, `flight-${flDay()}.jsonl`), out);
    } catch (e) {}
  }
  function flPrune() {
    try {
      if (!fs.existsSync(flDir)) return;
      const names = fs.readdirSync(flDir).filter(n => /^flight-\d{4}-\d\d-\d\d\.jsonl$/.test(n)).sort();
      const cut = Date.now() - 14 * 86400000;
      const info = names.map(n => { const st = fs.statSync(path.join(flDir, n)); return {n, size: st.size, t: st.mtimeMs}; });
      const left = [];
      for (const f of info) { if (f.t < cut) { try { fs.unlinkSync(path.join(flDir, f.n)); } catch (e) {} } else left.push(f); }
      let total = left.reduce((a, f) => a + f.size, 0);
      while (total > 60e6 && left.length > 1) { const f = left.shift(); total -= f.size; try { fs.unlinkSync(path.join(flDir, f.n)); } catch (e) {} }
    } catch (e) {}
  }
  const flEv = (e, o) => flAppend([Object.assign({t: Date.now(), e, src: "app"}, o || {})]);
  // the last 3 days of the log plus the app's own log, in one file in Downloads (shown in Explorer)
  function flExport() {
    try {
      const names = fs.existsSync(flDir) ? fs.readdirSync(flDir).filter(n => /^flight-.*\.jsonl$/.test(n)).sort().slice(-3) : [];
      if (!names.length) return "";
      const parts = [JSON.stringify({e: "export", t: Date.now(), core: upd.core, page: upd.page, os: process.platform + " " + require("os").release(), files: names})];
      let size = 0; const body = [];
      for (const n of names.slice().reverse()) { const b = fs.readFileSync(path.join(flDir, n), "utf8"); if (size + b.length > 15e6) break; size += b.length; body.unshift(b.trimEnd()); }
      parts.push(...body);
      for (const f of [logFile + ".old", logFile]) { try { parts.push(JSON.stringify({e: "applog", file: path.basename(f), text: fs.readFileSync(f, "utf8").slice(-100000)})); } catch (e) {} }
      const d = new Date(), stamp = `${flDay()}-${String(d.getHours()).padStart(2, "0")}${String(d.getMinutes()).padStart(2, "0")}`;
      const out = path.join(app.getPath("downloads"), `Intent-flight-log-${stamp}.jsonl`);
      fs.writeFileSync(out, parts.join("\n") + "\n");
      try { shell.showItemInFolder(out); } catch (e) {}
      return out;
    } catch (e) { log("flight export failed: " + e.message); return ""; }
  }
  function revive(why) {
    const now = Date.now(); while (revives.length && now - revives[0] > 600000) revives.shift();
    if (revives.length >= 3 || quitting || !win || win.isDestroyed()) return;
    revives.push(now); log("page restarted: " + why); flEv("page-restart", {why});
    try { win.webContents.reload(); } catch (e) { log("reload failed: " + e.message); }
  }
  // a fault in this process is written down, not shown as an error box in the middle of a game
  process.on("uncaughtException", e => { log("error: " + (e && e.stack || e)); flEv("app-error", {msg: String(e && e.message || e).slice(0, 500)}); });
  process.on("unhandledRejection", e => log("error: " + (e && e.stack || e)));
  const displays = () => screen.getAllDisplays().map((d, i) => ({id: String(d.id), label: `Screen ${i + 1}: ${d.size.width} x ${d.size.height}${d.id === screen.getPrimaryDisplay().id ? " (main)" : ""}`}));
  function buildTray() {
    const login = app.getLoginItemSettings({args: ["--hidden"]}).openAtLogin;
    const cur = settings.display || String(screen.getPrimaryDisplay().id);
    const menu = Menu.buildFromTemplate([
      {label: "Open Intent", click: show},
      ...(upd.appNew ? [{label: `Update Intent to ${upd.latest && upd.latest.core}`, click: () => { show(); send("upd:open", "app"); }}] : []),
      ...(upd.restart ? [{label: `Restart to finish the update`, click: () => { quitting = true; app.relaunch(); app.exit(0); }}] : []),
      {type: "separator"},
      {label: "Screen the lighting follows", submenu: displays().map(d => ({label: d.label, type: "radio", checked: d.id === cur,
        click: () => { settings.display = d.id; saveSettings(); if (win) win.webContents.executeJavaScript("window.lxRecapture && lxRecapture()").catch(() => {}); buildTray(); }}))},
      {label: "Start with Windows", type: "checkbox", checked: login, click: m => { app.setLoginItemSettings({openAtLogin: m.checked, args: ["--hidden"]}); buildTray(); }},
      {label: "Check for updates", click: () => check(true)},
      {label: "Save log for Claude", click: () => { flExport(); }},
      {type: "separator"},
      {label: `Version ${upd.core}`, enabled: false},
      {label: "Quit (lighting goes back to the keyboard's own)", click: () => { quitting = true; app.quit(); }},
    ]);
    if (!tray) { tray = new Tray(nativeImage.createFromPath(file("tray.png"))); tray.setToolTip("Intent"); tray.on("click", show); tray.on("double-click", show); }
    tray.setContextMenu(menu);
  }

  // ---------------- updates ----------------
  // update.json (repo root): {core, page, notes, files: {name: sha256}, sizes: {name: bytes},
  //                           firmware: {build, file, sha256, size, notes}}
  // Checking only looks. Installing is one button each, on the page:
  //   app:      every core file is downloaded and checked against its SHA-256, the new core goes in next to the old
  //             one and is swapped in one rename, then the app restarts itself (or just reloads the page when only
  //             the page changed). If a new core ever fails to start, the launcher falls back to the bundled one.
  //   keyboard: the firmware updater is downloaded and checked, then Intent drives IROK's own updater: it opens
  //             it, presses Download, follows its progress bar and status line, answers its final message and closes
  //             it. The flashing itself is IROK's tool, untouched.
  // Progress goes to the page as "upd:progress" {kind: "app" | "fw", phase, p (0..1), text}.
  // fingerprints of the logic running now (the files on disk may be replaced by an update while it runs)
  const runningSha = {}; for (const n of ["core.js", "preload.js"]) { try { runningSha[n] = crypto.createHash("sha256").update(fs.readFileSync(file(n))).digest("hex"); } catch (e) {} }
  const vnum = v => String(v || "0").split(".").map(Number);
  const newer = (a, b) => { const x = vnum(a), y = vnum(b); for (let i = 0; i < 3; i++) if ((x[i] || 0) !== (y[i] || 0)) return (x[i] || 0) > (y[i] || 0); return false; };
  const sha = buf => crypto.createHash("sha256").update(buf).digest("hex");
  // GitHub's raw files are cached for up to 5 minutes, so right after a release the app could see the old list (no
  // update yet) or get an old file for a new checksum ("arrived damaged"). Each check asks GitHub for the newest
  // commit and reads every file of that exact commit, which is never stale. (The API allows 60 asks an hour; when
  // it refuses, the branch is used as before.)
  const DEFAULT_SOURCE = !process.env.MG75_UPDATE_SOURCE;
  let pinned = null;
  async function pin() {
    pinned = null; if (!DEFAULT_SOURCE) return;
    try {
      const r = await net.fetch("https://api.github.com/repos/aw4no/intent/commits/main", {cache: "no-store", headers: {Accept: "application/vnd.github.sha", "User-Agent": "Intent"}});
      const t = r.ok ? (await r.text()).trim() : ""; if (/^[0-9a-f]{40}$/.test(t)) pinned = t;
    } catch (e) {}
  }
  const srcBase = () => pinned ? `https://raw.githubusercontent.com/aw4no/intent/${pinned}/` : SOURCE;
  async function get(rel, onBytes) {
    let r;
    try { r = await net.fetch(srcBase() + rel + "?t=" + Date.now(), {cache: "no-store"}); }
    catch (e) { throw new Error("no connection to GitHub (offline?)"); }
    if (!r.ok) throw new Error(`${rel}: HTTP ${r.status}`);
    if (!onBytes || !r.body) return Buffer.from(await r.arrayBuffer());
    const rd = r.body.getReader(), parts = []; let n = 0;
    for (;;) { const {value, done} = await rd.read(); if (done) break; parts.push(Buffer.from(value)); n += value.length; onBytes(n); }
    return Buffer.concat(parts);
  }
  function state(s, extra) { Object.assign(upd, {state: s}, extra || {}); send("upd:state", upd); buildTray(); }
  const progress = d => send("upd:progress", d);
  const installedCore = () => { try { return JSON.parse(fs.readFileSync(path.join(ctx.userCoreDir, "version.json"), "utf8")).core; } catch (e) { return null; } };
  let checking = null, busy = null;
  function check(manual) { if (!checking && !busy) checking = doCheck(manual).finally(() => { checking = null; }); return checking || Promise.resolve(upd); }
  async function doCheck() {
    state("checking");
    try {
      await pin();
      const m = JSON.parse((await get("update.json")).toString("utf8"));
      upd.latest = m; upd.checked = Date.now();
      upd.firmware = m.firmware && m.firmware.file && m.firmware.sha256 ? {build: m.firmware.build, notes: m.firmware.notes || "", size: m.firmware.size || 0} : null;
      // every firmware you can put on the keyboard: the newest Intent, older Intent builds, IROK's original
      upd.firmwares = (Array.isArray(m.firmwares) ? m.firmwares : []).filter(f => f && f.id && f.file && f.sha256)
        .map(f => ({id: f.id, name: f.name || f.id, kind: f.kind || "intent", build: f.build || 0, notes: f.notes || "", size: f.size || 0}));
      const inst = installedCore();
      upd.appNew = !!(m.core && m.files && newer(m.core, running.core) && !(inst && !newer(m.core, inst)));
      if (inst && newer(inst, running.core) && !upd.appNew) state("ready", {restart: true});      // installed, waiting for a restart
      else state(upd.appNew ? "available" : "current");
    } catch (e) { state("error", {error: e.message}); }
    return upd;
  }
  async function installApp() {
    const m = upd.latest; if (!m || !upd.appNew) return {ok: false, error: "no app update"};
    const sizes = m.sizes || {}, total = CORE_FILES.reduce((a, n) => a + (sizes[n] || 50000), 0); let base = 0;
    progress({kind: "app", phase: "download", p: 0, text: "Downloading Intent " + m.core});
    const tmp = path.join(ud, "core-new"); fs.rmSync(tmp, {recursive: true, force: true}); fs.mkdirSync(tmp, {recursive: true});
    for (const n of CORE_FILES) {
      if (!m.files[n]) throw new Error("update.json lists no " + n);
      const b = await get("core/" + n, got => progress({kind: "app", phase: "download", p: 0.85 * Math.min(1, (base + got) / total), text: "Downloading " + n}));
      base += sizes[n] || b.length;
      if (sha(b) !== m.files[n]) throw new Error(n + " arrived damaged (checksum)");
      fs.writeFileSync(path.join(tmp, n), b);
    }
    progress({kind: "app", phase: "verify", p: 0.9, text: "Every file checked (SHA-256)"});
    const old = path.join(ud, "core-old"); fs.rmSync(old, {recursive: true, force: true});
    try {                                              // swap in one step
      if (fs.existsSync(ctx.userCoreDir)) fs.renameSync(ctx.userCoreDir, old);
      fs.renameSync(tmp, ctx.userCoreDir);
    } catch (e) {                                      // Windows can refuse to rename a folder in use: copy file by file, version.json last
      fs.mkdirSync(ctx.userCoreDir, {recursive: true});
      for (const n of CORE_FILES.filter(n => n !== "version.json").concat(["version.json"])) fs.copyFileSync(path.join(tmp, n), path.join(ctx.userCoreDir, n));
      fs.rmSync(tmp, {recursive: true, force: true});
    }
    const same = n => { try { return sha(fs.readFileSync(path.join(ctx.userCoreDir, n))) === runningSha[n]; } catch (e) { return false; } };
    const pageOnly = same("core.js") && same("preload.js");
    progress({kind: "app", phase: "install", p: 1, text: pageOnly ? "Installed: reloading" : "Installed: restarting Intent"});
    upd.appNew = false;
    setTimeout(() => {
      // only the page changed: reload it. What runs is now this version, so no "restart to finish" afterwards
      if (pageOnly) { running.core = m.core; running.page = m.page; upd.page = m.page; upd.core = m.core; state("updated", {restart: false}); if (win) win.loadFile(path.join(ctx.userCoreDir, "index.html")); }
      else { quitting = true; app.relaunch({args: process.argv.slice(1).filter(a => a !== "--hidden" && a !== "--bundled-core").concat(["--after-update"])}); app.exit(0); }
    }, 1800);
    return {ok: true, pageOnly};
  }
  // ---- flashing: drive IROK's updater. Win32 only (no UI Automation): it reads its windows directly, which is fast
  // and doesn't miss anything. Every poll (~100 ms) it looks at every window of the updater's process(es):
  //   the Download button      -> BM_CLICK (posted, so nothing waits on the flash)
  //   the progress bar         -> PBM_GETPOS / PBM_GETRANGE  (msctls_progress32)
  //   the status label         -> WM_GETTEXT ("Core Downloading", "CRC Verify", "Jump to App")
  //   a message box (#32770)   -> its text: "...succeed!" = done, anything else = error; then OK is pressed
  // When the updater ends without us seeing its last message (closed by hand, gone in a blink) the driver says
  // "exited" with what it saw; the page then decides by the keyboard itself: it reconnects and reads the build.
  // After "succeed" the driver waits until the updater has gone quiet (6 s at least, then 3 s with no CPU, progress or
  // text change), then closes it with WM_CLOSE; "stuck" = it was still busy after 2 minutes and is left open.
  // Everything is logged to flash-driver.log next to the settings.
  const FLASH_PS = String.raw`param([string]$Exe, [string]$Log)
$ErrorActionPreference = 'Continue'
Add-Type -TypeDefinition @'
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class MgW {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr p, EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsHungAppWindow(IntPtr h);
  [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr h);
  public static void Press(IntPtr b) {                       // focus-independent button press: WM_COMMAND(BN_CLICKED, id) to its parent
    int id = GetDlgCtrlID(b); IntPtr p = GetParent(b);
    if (p != IntPtr.Zero) PostMessage(p, 0x0111, (IntPtr)(id & 0xFFFF), b);
    else PostMessage(b, 0x00F5, IntPtr.Zero, IntPtr.Zero);
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, StringBuilder l, uint f, uint t, out IntPtr r);
  [DllImport("user32.dll")] static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, IntPtr l, uint f, uint t, out IntPtr r);
  public static string Cls(IntPtr h) { StringBuilder s = new StringBuilder(256); GetClassName(h, s, 256); return s.ToString(); }
  public static string Txt(IntPtr h) {
    IntPtr n; if (SendMessageTimeout(h, 0x000E, IntPtr.Zero, IntPtr.Zero, 2, 60, out n) == IntPtr.Zero) return "";
    int len = (int)n; if (len <= 0) return ""; if (len > 4000) len = 4000;
    StringBuilder s = new StringBuilder(len + 2); IntPtr r;
    SendMessageTimeout(h, 0x000D, (IntPtr)(len + 1), s, 2, 60, out r); return s.ToString();
  }
  public static int Msg(IntPtr h, uint m, int w) { IntPtr r; SendMessageTimeout(h, m, (IntPtr)w, IntPtr.Zero, 2, 60, out r); return (int)r; }
  public static List<IntPtr> Tops(HashSet<uint> pids) {
    List<IntPtr> o = new List<IntPtr>();
    EnumWindows(delegate(IntPtr h, IntPtr l) { uint p; GetWindowThreadProcessId(h, out p); if (pids.Contains(p) && IsWindowVisible(h)) o.Add(h); return true; }, IntPtr.Zero);
    return o;
  }
  public static List<IntPtr> Kids(IntPtr w) {
    List<IntPtr> o = new List<IntPtr>();
    EnumChildWindows(w, delegate(IntPtr h, IntPtr l) { o.Add(h); return true; }, IntPtr.Zero);
    return o;
  }
}
'@
function Note($s) { try { Add-Content -LiteralPath $Log -Value ((Get-Date).ToString('HH:mm:ss.fff') + ' ' + $s) } catch {} }
function Say($o) { $j = ($o | ConvertTo-Json -Compress); [Console]::Out.WriteLine($j); [Console]::Out.Flush(); Note $j }
# ---- hands-off finish (Intent 1.1.101). After "succeed" IROK's updater may still be talking to the keyboard (the USB
# chip relays the update to the second chip). It is closed only once it has gone quiet: at least $MinAfter s after the
# message, and no CPU use, progress or status change for $Quiet s in a row. Then it gets WM_CLOSE (the same as its X
# button: never killed). Still busy after $MaxWait s, or still open $CloseWait s after WM_CLOSE: left alone and the
# app asks you to close it.
$MinAfter = 6; $Quiet = 3; $MaxWait = 120; $CloseWait = 15
function Pids($nm) { $h = New-Object 'System.Collections.Generic.HashSet[uint32]'; foreach ($q in [System.Diagnostics.Process]::GetProcessesByName($nm)) { [void]$h.Add([uint32]$q.Id) }; return ,$h }
function Cpu($nm) { $t = 0.0; foreach ($q in [System.Diagnostics.Process]::GetProcessesByName($nm)) { try { $t += $q.TotalProcessorTime.TotalMilliseconds } catch {} }; return $t }
function Look($pids) {                                     # what the updater shows now: progress, status, any dialog
  $o = ''
  foreach ($w in [MgW]::Tops($pids)) {
    if ([MgW]::IsHungAppWindow($w)) { $o += '|hung'; continue }
    $cls = [MgW]::Cls($w)
    foreach ($k in [MgW]::Kids($w)) {
      $kc = [MgW]::Cls($k)
      if ($kc -match 'msctls_progress32') { $o += '|p' + [MgW]::Msg($k, 0x0408, 0) }
      elseif ($kc -match 'STATIC' -or ($cls -eq '#32770' -and $kc -eq 'Static')) { $o += '|' + [MgW]::Txt($k) }
    }
    if ($cls -eq '#32770') { $o += '|dialog' }
  }
  return $o
}
function Finish($nm, $dlg) {
  Say @{stage='finishing'; text="Letting IROK's updater finish"}
  $t1 = Get-Date; $quietFrom = $null; $lastCpu = Cpu $nm; $lastLook = $null; $said = ''
  while ($true) {
    Start-Sleep -Milliseconds 250
    $pids = Pids $nm
    if ($pids.Count -eq 0) { Say @{stage='closed'; text='The updater closed by itself'}; return }
    $cpu = Cpu $nm; $busy = ($cpu - $lastCpu) -gt 20; $lastCpu = $cpu        # > 20 ms of CPU in 250 ms: working
    $look = Look $pids
    if ($look -match '\|dialog') {                           # another message box after "succeed": read it, then OK
      foreach ($w in [MgW]::Tops($pids)) { if ([MgW]::Cls($w) -eq '#32770') {
        $kids = [MgW]::Kids($w)
        $txt = (($kids | Where-Object { [MgW]::Cls($_) -eq 'Static' } | ForEach-Object { [MgW]::Txt($_) }) -join ' ').Trim()
        Note "dialog after succeed: $txt"
        if ($txt -and $txt -notmatch 'succeed' -and $txt -ne $said) { $said = $txt; Say @{stage='after'; text=$txt} }   # logged; the keyboard itself has the final word
        $b = $kids | Where-Object { [MgW]::Cls($_) -eq 'Button' } | Select-Object -First 1
        if ($b) { [MgW]::Press($b) } } }
      $busy = $true
    }
    if ($look -ne $lastLook -or $look -match 'hung') { $busy = $true }; $lastLook = $look
    if ($busy) { $quietFrom = $null } elseif (-not $quietFrom) { $quietFrom = Get-Date }
    $since = ((Get-Date) - $t1).TotalSeconds
    if ($since -ge $MinAfter -and $quietFrom -and ((Get-Date) - $quietFrom).TotalSeconds -ge $Quiet) { break }
    if ($since -ge $MaxWait) { Say @{stage='stuck'; text="IROK's updater is still busy: close its window when it stops"}; return }
  }
  Say @{stage='closing'; text="Closing IROK's updater"}
  foreach ($w in [MgW]::Tops((Pids $nm))) { [void][MgW]::PostMessage($w, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) }   # WM_CLOSE
  $t2 = Get-Date
  while (((Get-Date) - $t2).TotalSeconds -lt $CloseWait) {
    Start-Sleep -Milliseconds 200
    $pids = Pids $nm
    if ($pids.Count -eq 0) { Say @{stage='closed'; text="IROK's updater closed"}; return }
    foreach ($w in [MgW]::Tops($pids)) { if ([MgW]::Cls($w) -eq '#32770') {   # "are you sure?" -> the first button (Yes/OK)
      $b = [MgW]::Kids($w) | Where-Object { [MgW]::Cls($_) -eq 'Button' } | Select-Object -First 1
      if ($b) { Note ('closing dialog: ' + [MgW]::Txt($w)); [MgW]::Press($b) } } }
  }
  Say @{stage='stuck'; text="IROK's updater didn't close: close its window"}
}
Note "---- start $Exe"
$p = $null
try { $p = Start-Process -FilePath $Exe -PassThru } catch { Say @{stage='error'; text=('could not open the updater: ' + $_.Exception.Message)}; exit 2 }
$name = $p.ProcessName
Say @{stage='launch'}
$clicked = $false; $seen = $false; $manual = $false; $retries = 0; $lastV = -1; $lastS = ''; $maxV = 0; $jump = $false; $t0 = Get-Date; $gone = $null; $mainH = [IntPtr]::Zero
$pids = New-Object 'System.Collections.Generic.HashSet[uint32]'; $n = 0; $kidsOf = @{}
while (((Get-Date) - $t0).TotalMinutes -lt 8) {
  try {
    # the process list costs more than the rest of a poll: every 4th poll (~0.2 s)
    if (($n % 4) -eq 0 -or $pids.Count -eq 0) { $pids.Clear(); foreach ($q in [System.Diagnostics.Process]::GetProcessesByName($name)) { [void]$pids.Add([uint32]$q.Id) }; $kidsOf = @{} }
    $n++
    if ($pids.Count -eq 0) {                                     # the updater is gone: give a moment, then report what we saw
      if (-not $gone) { $gone = Get-Date }
      if (((Get-Date) - $gone).TotalSeconds -gt 0.6) { Say @{stage='exited'; full=($maxV -ge 0.99); jump=$jump; seen=$seen}; exit 0 }
      Start-Sleep -Milliseconds 50; continue
    }
    $gone = $null
    foreach ($w in [MgW]::Tops($pids)) {
      # a window whose thread is busy writing to the keyboard would make every read wait: skip it this round
      if ([MgW]::IsHungAppWindow($w)) { continue }
      $cls = [MgW]::Cls($w)
      if ($cls -eq '#32770' -or -not $kidsOf.ContainsKey($w)) { $kidsOf[$w] = [MgW]::Kids($w) }
      $kids = $kidsOf[$w]
      if ($cls -eq '#32770') {                                   # a message box: the end of the flash, or an error
        $txt = (($kids | Where-Object { [MgW]::Cls($_) -eq 'Static' } | ForEach-Object { [MgW]::Txt($_) }) -join ' ').Trim()
        $title = [MgW]::Txt($w); Note "dialog [$title] $txt"
        if (-not $txt) { continue }
        $ok = $kids | Where-Object { [MgW]::Cls($_) -eq 'Button' } | Select-Object -First 1
        $good = $txt -match 'succeed'
        $early = -not $seen -and $txt -match 'No USB IAP device' -and $retries -lt 6
        if ($early) {                                            # not in update mode yet: OK, wait, Download again
          if ($ok) { [MgW]::Press($ok) }
          $retries++; Note "no IAP device yet: retry $retries"; Say @{stage='status'; text='Waiting for the keyboard to enter update mode'}
          Start-Sleep -Milliseconds 2000; $clicked = $false; $kidsOf = @{}; continue
        }
        if ($good) { Say @{stage='done'; text=$txt} } else { Say @{stage='error'; text=$txt} }
        if ($ok) { [MgW]::Press($ok) }
        if (-not $good) { exit 0 }                               # an error: the updater stays open, the page offers Try again
        Finish $name $w
        exit 0
      }
      foreach ($k in $kids) {
        $kc = [MgW]::Cls($k)
        if ($kc -match 'msctls_progress32') {
          $seen = $true
          $pos = [MgW]::Msg($k, 0x0408, 0); $hi = [MgW]::Msg($k, 0x0407, 0); $lo = [MgW]::Msg($k, 0x0407, 1)
          if ($hi -le $lo) { $hi = $lo + 100 }
          $v = [math]::Round(($pos - $lo) / ($hi - $lo), 3); if ($v -gt $maxV) { $maxV = $v }
          if ($v -ne $lastV) { Say @{stage='progress'; v=$v}; $lastV = $v }
        } elseif ($kc -match 'STATIC') {
          $s = [MgW]::Txt($k)
          if ($s -match 'Download|Verify|Jump' -and $s -ne $lastS) { Say @{stage='status'; text=$s}; $lastS = $s; if ($s -match 'Jump') { $jump = $true } }
        } elseif (-not $clicked -and -not $manual -and $kc -match 'BUTTON' -and [MgW]::Txt($k) -eq 'Download') {
          Start-Sleep -Milliseconds 700                          # let it finish finding the keyboard
          [void][MgW]::PostMessage($k, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero)
          $clicked = $true; $mainH = $w; $tc = Get-Date; Say @{stage='clicked'}
        }
      }
    }
    if ($clicked -and -not $seen -and ((Get-Date) - $tc).TotalSeconds -gt 15) {   # the click didn't take: hand it to the user
      $clicked = $false; $manual = $true; if ($mainH -ne [IntPtr]::Zero) { [void][MgW]::ShowWindow($mainH, 9) }; Say @{stage='manual'} }
    if (-not $clicked -and -not $manual -and ((Get-Date) - $t0).TotalSeconds -gt 25) { $manual = $true; Say @{stage='manual'} }
  } catch { Note ('poll: ' + $_.Exception.Message) }
  Start-Sleep -Milliseconds 50
}
Say @{stage='timeout'}
`;
  async function flash(id) {
    const list = (upd.latest && upd.latest.firmwares) || [];
    const fwm = id ? list.find(f => f.id === id) : upd.latest && upd.latest.firmware;
    if (!fwm || !fwm.file || !fwm.sha256) return {ok: false, error: id ? "that firmware isn't in the update list" : "no firmware in the update"};
    const fp = path.join(ud, "firmware", (fwm.kind === "stock" ? "IROK-original" : `Intent-firmware-build${fwm.build}`) + "-" + fwm.sha256.slice(0, 8) + ".exe");
    let have = false; try { have = sha(fs.readFileSync(fp)) === fwm.sha256; } catch (e) {}
    if (!have) {
      const what = fwm.kind === "stock" ? "IROK's original firmware" : `firmware build ${fwm.build}`;
      progress({kind: "fw", phase: "download", p: 0, text: `Downloading ${what}`});
      const b = await get(fwm.file, got => progress({kind: "fw", phase: "download", p: fwm.size ? Math.min(1, got / fwm.size) : 0.5, text: `Downloading ${what}`}));
      if (sha(b) !== fwm.sha256) throw new Error("the firmware download arrived damaged (checksum)");
      fs.mkdirSync(path.dirname(fp), {recursive: true}); fs.writeFileSync(fp, b);
    }
    progress({kind: "fw", phase: "verify", p: 1, text: "Firmware checked (SHA-256)"});
    if (process.env.MG75_FAKE_FLASH) return fakeFlash();
    if (process.platform !== "win32") throw new Error("flashing needs Windows");
    const ps1 = path.join(ud, "flash-driver.ps1"), log = path.join(ud, "flash-driver.log"); fs.writeFileSync(ps1, FLASH_PS);
    try { if (fs.statSync(log).size > 200000) fs.unlinkSync(log); } catch (e) {}
    return new Promise(res => {
      const pr = spawn("powershell.exe", ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", ps1, "-Exe", fp, "-Log", log], {windowsHide: true});
      let buf = "", result = null, err = "";
      const onLine = l => { let o; try { o = JSON.parse(l); } catch (e) { return; }
        if (o.stage === "progress") progress({kind: "fw", phase: "write", p: o.v, text: "Writing"});
        else if (o.stage === "status") progress({kind: "fw", phase: "status", text: o.text});
        else if (o.stage === "done") { result = {ok: true, text: o.text}; progress({kind: "fw", phase: "done", p: 1, text: o.text}); }
        else if (o.stage === "error") { result = {ok: false, error: o.text}; progress({kind: "fw", phase: "error", text: o.text}); }
        else if (o.stage === "exited" || o.stage === "timeout") {
          // we didn't see the final message: the keyboard will tell (the page reconnects and reads its build)
          result = {ok: false, unknown: true, likely: !!(o.full || o.jump), error: o.stage === "timeout" ? "the updater took too long" : "the updater closed"};
          progress({kind: "fw", phase: "check", text: "Checking the keyboard"});
        }
        else progress({kind: "fw", phase: o.stage, text: o.text || ""});
        if (o.stage === "clicked") setTimeout(() => show(), 500);
      };
      pr.stdout.on("data", d => { buf += d.toString("utf8"); let i; while ((i = buf.indexOf("\n")) >= 0) { onLine(buf.slice(0, i).replace(/\r$/, "")); buf = buf.slice(i + 1); } });
      pr.stderr.on("data", d => { err += d.toString("utf8"); });
      pr.on("error", e => res({ok: false, error: "couldn't start PowerShell (" + e.message + ")"}));
      pr.on("exit", () => {
        if (buf.trim()) onLine(buf.trim());
        if (err.trim()) try { fs.appendFileSync(log, "stderr: " + err.trim() + "\n"); } catch (e) {}
        // nothing conclusive: let the keyboard decide
        res(result || {ok: false, unknown: true, likely: false, error: "the updater closed without a final message"});
      });
    });
  }
  async function fakeFlash() {                       // build-machine tests: the same events, made up
    const step = (ms) => new Promise(r => setTimeout(r, ms));
    for (const st of ["launch", "clicked"]) { progress({kind: "fw", phase: st}); await step(300); }
    progress({kind: "fw", phase: "status", text: "Core Downloading......."});
    for (let v = 0; v <= 1.0001; v += 0.05) { progress({kind: "fw", phase: "write", p: +v.toFixed(2), text: "Writing"}); await step(60); }
    progress({kind: "fw", phase: "status", text: "CRC Verify......."}); await step(300);
    progress({kind: "fw", phase: "status", text: "Jump to App......."}); await step(300);
    progress({kind: "fw", phase: "done", p: 1, text: "Download and CRC Verify succeed!"});
    for (const [st, t] of [["finishing", "Letting IROK's updater finish"], ["closing", "Closing IROK's updater"], ["closed", "IROK's updater closed"]]) { progress({kind: "fw", phase: st, text: t}); await step(200); }
    return {ok: true};
  }
  function guarded(fn) { return async (...a) => { if (busy) return {ok: false, error: "an update is already running"}; busy = fn(...a).catch(e => { progress({kind: fn === flash ? "fw" : "app", phase: "error", text: e.message}); return {ok: false, error: e.message}; }).finally(() => { busy = null; }); return busy; }; }
  const doInstall = guarded(installApp), doFlash = guarded(flash);

  // ---------------- focused app (Auto Switch) ----------------
  // A tiny PowerShell loop asks Windows which window is in front (process name, title, fullscreen) and prints a line
  // only when it changes. No driver, no injection: the same call any taskbar tool makes.
  let focus = {exe: "", title: "", fullscreen: false}, fw = null, fwBackoff = 2000;
  const PS = `$ErrorActionPreference='SilentlyContinue'
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class MgFg {
 [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
 [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
 [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
 [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
 // the default sound output (what "system sound" means right now): Windows' own device id
 [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDevEnumCom {}
 [Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
 interface IMMDevEnum { int EnumAudioEndpoints(); [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out IMMDev dev); }
 [Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
 interface IMMDev { int Activate(); int OpenPropertyStore(); [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id); }
 public static string DefOut() {
  try { IMMDevEnum e = (IMMDevEnum)(new MMDevEnumCom()); IMMDev d; if (e.GetDefaultAudioEndpoint(0, 0, out d) != 0 || d == null) return ""; string id; d.GetId(out id); return id ?? ""; }
  catch { return ""; }
 }
}
'@
$last=''; $lastH=[IntPtr]::Zero; $name=''; $exePath=''; $aud=''; $n=0
while ($true) {
  if (($n % 3) -eq 0) { $aud=[MgFg]::DefOut() }; $n++
  $h=[MgFg]::GetForegroundWindow()
  if ($h -ne [IntPtr]::Zero) {
    if ($h -ne $lastH) { $procId=0; [void][MgFg]::GetWindowThreadProcessId($h,[ref]$procId); $name=''; $exePath=''; try { $pr=Get-Process -Id $procId; $name=$pr.ProcessName; $exePath=$pr.Path } catch {}; $lastH=$h }
    $sb=New-Object System.Text.StringBuilder 512; [void][MgFg]::GetWindowText($h,$sb,512)
    $r=New-Object MgFg+RECT; [void][MgFg]::GetWindowRect($h,[ref]$r)
    $b=[System.Windows.Forms.Screen]::FromHandle($h).Bounds
    $full=[int](($r.L -le $b.Left) -and ($r.T -le $b.Top) -and ($r.R -ge $b.Right) -and ($r.B -ge $b.Bottom))
    $line=$name + [char]9 + $sb.ToString().Replace([string][char]9,' ') + [char]9 + $full + [char]9 + $exePath + [char]9 + $aud
    if ($line -ne $last) { [Console]::Out.WriteLine($line); [Console]::Out.Flush(); $last=$line }
  }
  Start-Sleep -Milliseconds 600
}`;
  function startFocusWatch() {
    if (process.platform !== "win32" || fw) return;
    const ps1 = path.join(ud, "focus-watch.ps1");
    try { fs.writeFileSync(ps1, PS); } catch (e) { return; }
    fw = spawn("powershell.exe", ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", ps1], {windowsHide: true});
    let buf = "";
    fw.stdout.on("data", d => { buf += d.toString("utf8"); let i; while ((i = buf.indexOf("\n")) >= 0) { const l = buf.slice(0, i).replace(/\r$/, ""); buf = buf.slice(i + 1); onFocusLine(l); } });
    fw.on("error", () => { fw = null; });              // no PowerShell: Auto Switch gets no focus events
    fw.on("exit", () => { fw = null; if (!quitting) { setTimeout(startFocusWatch, fwBackoff); fwBackoff = Math.min(60000, fwBackoff * 2); } });
  }
  // each program's own icon (for Auto Switch's "the game's own theme"), read once per program
  const icons = new Map();
  async function iconOf(p) {
    if (!p) return null;
    if (icons.has(p)) return icons.get(p);
    let u = null; try { const im = await app.getFileIcon(p, {size: "large"}); u = im && !im.isEmpty() ? im.toDataURL() : null; } catch (e) {}
    icons.set(p, u); if (icons.size > 48) icons.delete(icons.keys().next().value);   // the programs used lately, not every one ever focused
    return u;
  }
  async function onFocusLine(l) {
    const [exe, title, full, exePath, audio] = l.split("\t"); if (exe === undefined) return;
    fwBackoff = 2000;
    focus = {exe: exe || "", title: title || "", fullscreen: full === "1", path: exePath || "", audio: audio || "", at: Date.now()};
    focus.icon = await iconOf(focus.path);
    send("focus:changed", focus);
  }
  if (process.env.MG75_FAKE_FOCUS) ipcMain.handle("focus:fake", (e, l) => onFocusLine(l));   // build-machine tests

  // ---------------- start ----------------
  app.on("second-instance", show);
  app.whenReady().then(() => {
    const ses = session.defaultSession;
    ses.setDevicePermissionHandler(d => d.deviceType === "hid" && d.device && (d.device.vendorId === VID || d.device.vendorId === AE64_VID));
    ses.on("select-hid-device", (event, details, callback) => {
      event.preventDefault();
      // the page's filters already say which keyboard it wants; pick its settings interface (AE64: then its updater mode)
      const list = details.deviceList || [], has = (x, page) => (x.collections || []).some(c => c.usagePage === page);
      const d = list.find(x => x.vendorId === VID && has(x, 0xFF01)) || list.find(x => x.vendorId === VID)
        || list.find(x => x.vendorId === AE64_VID && has(x, 0xFFB0)) || list.find(x => x.vendorId === AE64_VID && has(x, 0xFF80)) || list.find(x => x.vendorId === AE64_VID);
      callback(d ? d.deviceId : "");
    });
    const allowed = ["hid", "media", "display-capture", "clipboard-sanitized-write"];
    ses.setPermissionCheckHandler((wc, perm) => allowed.includes(perm));
    ses.setPermissionRequestHandler((wc, perm, cb) => cb(allowed.includes(perm)));
    ses.setDisplayMediaRequestHandler((request, callback) => {
      desktopCapturer.getSources({types: ["screen"], thumbnailSize: {width: 0, height: 0}}).then(src => {
        const want = settings.display || String(screen.getPrimaryDisplay().id);
        const s = src.find(x => String(x.display_id) === want) || src[0];
        if (!s) return callback({});
        const r = {video: s}; if (request.audioRequested && process.platform === "win32") r.audio = "loopback";
        callback(r);
      }).catch(() => callback({}));
    });
    ipcMain.handle("app:info", () => ({core: upd.core, page: upd.page, upd, focus}));
    ipcMain.handle("upd:check", () => check(true));
    ipcMain.handle("upd:install", () => doInstall());
    ipcMain.handle("upd:flash", (e, id) => doFlash(typeof id === "string" ? id : undefined));
    ipcMain.handle("app:restart", () => { quitting = true; app.relaunch(); app.exit(0); });
    ipcMain.handle("focus:now", () => focus);
    ipcMain.handle("flight:append", (e, items) => { flAppend(items); return true; });
    ipcMain.handle("flight:export", () => flExport());
    flPrune(); flEv("app-start", {core: upd.core, page: upd.page, hidden: startHidden});
    try { for (const ev of ["suspend", "resume", "lock-screen", "unlock-screen", "shutdown", "on-battery", "on-ac"]) powerMonitor.on(ev, () => flEv("power", {what: ev})); } catch (e) {}
    if (settings.firstRun) { app.setLoginItemSettings({openAtLogin: true, args: ["--hidden"]}); settings.firstRun = false; saveSettings(); }
    const relogin = path.join(ud, "relogin");                 // moved over from "MG75 Studio": start with Windows under the new name
    if (fs.existsSync(relogin)) { app.setLoginItemSettings({openAtLogin: true, args: ["--hidden"]}); try { fs.unlinkSync(relogin); } catch (e) {} }
    createWindow(); buildTray(); startFocusWatch();
    screen.on("display-added", buildTray); screen.on("display-removed", buildTray);
    // after sleep or the lock screen, Windows hands out new screen and sound captures: pick them up again
    const recapture = () => setTimeout(() => { if (win && !win.isDestroyed()) win.webContents.executeJavaScript("window.lxRecapture && lxRecapture()").catch(() => {}); }, 4000);
    try { powerMonitor.on("resume", recapture); powerMonitor.on("unlock-screen", recapture); } catch (e) {}
    // checks: 3 s after start, every hour, and whenever the window is opened and the last check is 10+ minutes old
    setTimeout(() => check(false), 3000); setInterval(() => check(false), 3600 * 1000);
    if (win) win.on("show", () => { if (Date.now() - (upd.checked || 0) > 600000) check(false); });
    if (process.env.MG75_SELFTEST) selftest();
  });
  app.on("before-quit", () => { flEv("app-quit", {}); quitting = true; if (fw) try { fw.kill(); } catch (e) {} });
  app.on("window-all-closed", () => {});

  // build-machine self test: MG75_SELFTEST=1 (and MG75_UPDATE_SOURCE for a local update server)
  async function selftest() {
    await new Promise(r => setTimeout(r, 4000));
    try {
      const r = await win.webContents.executeJavaScript(`(async () => {
        const out = {app: !!(window.mg75app && window.mg75app.isApp), studio: !!document.getElementById("lxlayers")};
        LX.layers = []; lxNew("screen"); LX.on = true; lxCapNext = 0; await lxAutoCapture(); await new Promise(r => setTimeout(r, 1500));
        out.cap = !!LX.cap; out.frame = !!(LX.cap && LX.cap.frame); out.info = await window.mg75app.info(); return out; })()`);
      console.log("SELFTEST", JSON.stringify({app: r.app, studio: r.studio, cap: r.cap, frame: r.frame, core: r.info.core}), "tray", !!tray);
      if (process.env.MG75_SELFTEST_UPDATE) {             // against a local update server (MG75_UPDATE_SOURCE)
        const ev = []; ipcMain.removeHandler("selftest:ev");
        const orig = win.webContents.send.bind(win.webContents); win.webContents.send = (ch, d) => { if (ch === "upd:progress") ev.push(d.kind + ":" + d.phase); return orig(ch, d); };
        const c = await check(true);
        console.log("SELFTEST-CHECK", JSON.stringify({state: c.state, appNew: c.appNew, latest: c.latest && c.latest.core, fw: c.firmware && c.firmware.build}));
        const fl = await doFlash();
        const fwFiles = () => { try { return fs.readdirSync(path.join(ud, "firmware")); } catch (e) { return []; } };
        console.log("SELFTEST-FLASH", JSON.stringify({ok: fl.ok, error: fl.error, file: fwFiles().some(n => n.startsWith(`Intent-firmware-build${c.firmware.build}-`))}));
        const st = await doFlash("stock");
        console.log("SELFTEST-STOCK", JSON.stringify({ok: st.ok, error: st.error, file: fwFiles().some(n => n.startsWith("IROK-original-")), offered: (upd.firmwares || []).map(f => f.id).join(",")}));
        const inst = await doInstall();
        await new Promise(r => setTimeout(r, 4000));
        const now = await win.webContents.executeJavaScript(`({url: location.href, marker: !!document.getElementById("selftest-marker"), studio: !!document.getElementById("lxlayers")})`);
        console.log("SELFTEST-INSTALL", JSON.stringify({ok: inst.ok, pageOnly: inst.pageOnly, error: inst.error, state: upd.state, core: upd.core, now, events: [...new Set(ev)].join(",")}));
        const again = await check(true);                // after a page-only update: current, never "restart to finish"
        console.log("SELFTEST-AFTER", JSON.stringify({state: again.state, restart: !!again.restart, appNew: !!again.appNew}));
      }
    } catch (e) { console.log("SELFTEST ERROR", e.message); }
    if (!process.env.MG75_SELFTEST_STAY) { quitting = true; app.exit(0); }
  }
};
