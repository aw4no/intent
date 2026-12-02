// Intent core (updatable): window, tray, start with Windows, keyboard / screen / sound permissions,
// self-update from github.com/aw4no/intent, and the focused-app watcher for Auto Switch.
const { app, BrowserWindow, Tray, Menu, session, desktopCapturer, screen, nativeImage, ipcMain, net } = require("electron");
const path = require("path"), fs = require("fs"), crypto = require("crypto"), { spawn } = require("child_process");

module.exports = function start(ctx) {
  const VID = 0x2F81;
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
      webPreferences: {preload: file("preload.js"), contextIsolation: true, backgroundThrottling: false, sandbox: true},
    });
    win.removeMenu();
    win.loadFile(file("index.html"));
    win.once("ready-to-show", () => { if (!startHidden) win.show(); });
    win.on("close", e => { if (!quitting) { e.preventDefault(); win.hide(); } });
  }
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
      {type: "separator"},
      {label: `Version ${upd.core}`, enabled: false},
      {label: "Quit (lighting goes back to the keyboard's own)", click: () => { quitting = true; app.quit(); }},
    ]);
    if (!tray) { tray = new Tray(nativeImage.createFromPath(file("tray.png"))); tray.setToolTip("Intent · MG75 V2"); tray.on("click", show); tray.on("double-click", show); }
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
  async function get(rel, onBytes) {
    let r;
    try { r = await net.fetch(SOURCE + rel + "?t=" + Date.now(), {cache: "no-store"}); }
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
      const m = JSON.parse((await get("update.json")).toString("utf8"));
      upd.latest = m; upd.checked = Date.now();
      upd.firmware = m.firmware && m.firmware.file && m.firmware.sha256 ? {build: m.firmware.build, notes: m.firmware.notes || "", size: m.firmware.size || 0} : null;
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
      if (pageOnly) { upd.page = m.page; upd.core = m.core; state("updated"); if (win) win.loadFile(path.join(ctx.userCoreDir, "index.html")); }
      else { quitting = true; app.relaunch({args: process.argv.slice(1).filter(a => a !== "--hidden" && a !== "--bundled-core").concat(["--after-update"])}); app.exit(0); }
    }, 1800);
    return {ok: true, pageOnly};
  }
  // ---- flashing: drive IROK's updater with Windows UI Automation (PowerShell, no extra software)
  const FLASH_PS = String.raw`param([string]$Exe)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class MgW {
 [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
 [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
}
'@
function Say($o) { [Console]::Out.WriteLine(($o | ConvertTo-Json -Compress)); [Console]::Out.Flush() }
$A = [System.Windows.Automation.AutomationElement]
$T = [System.Windows.Automation.TreeScope]
$CT = [System.Windows.Automation.ControlType]
function Cond($prop, $val) { New-Object System.Windows.Automation.PropertyCondition($prop, $val) }
try {
  $p = Start-Process -FilePath $Exe -PassThru
  Say @{stage='launch'}
  $root = $A::RootElement; $mine = Cond $A::ProcessIdProperty $p.Id
  $main = $null; $t0 = Get-Date
  while (-not $main -and ((Get-Date) - $t0).TotalSeconds -lt 40) { Start-Sleep -Milliseconds 250; if ($p.HasExited) { Say @{stage='error'; text='The updater closed by itself.'}; exit 2 }; $main = $root.FindFirst($T::Children, $mine) }
  if (-not $main) { Say @{stage='error'; text='The updater window did not open.'}; exit 2 }
  Start-Sleep -Milliseconds 900
  $btn = $null; $t0 = Get-Date
  while (-not $btn -and ((Get-Date) - $t0).TotalSeconds -lt 10) {
    $btn = $main.FindAll($T::Descendants, (Cond $A::ControlTypeProperty $CT::Button)) | Where-Object { $_.Current.Name -eq 'Download' } | Select-Object -First 1
    if (-not $btn) { Start-Sleep -Milliseconds 300 }
  }
  $mh = [IntPtr]$main.Current.NativeWindowHandle; $clicked = $false; $seen = $false
  if (-not $btn) { Say @{stage='manual'} }
  else {
    $h = [IntPtr]$btn.Current.NativeWindowHandle
    if ($h -ne [IntPtr]::Zero) { [void][MgW]::PostMessage($h, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) }
    else { ($btn.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)).Invoke() }
    Say @{stage='clicked'}; $clicked = $true
    Start-Sleep -Milliseconds 400
    if ($mh -ne [IntPtr]::Zero) { [void][MgW]::ShowWindow($mh, 6) }   # minimise: Intent shows the progress
  }
  $lastV = -1; $lastS = ''; $t0 = Get-Date
  while (-not $p.HasExited -and ((Get-Date) - $t0).TotalMinutes -lt 8) {
    if ($clicked -and -not $seen -and ((Get-Date) - $t0).TotalSeconds -gt 20) {      # the click didn't take: hand it to the user
      $clicked = $false; if ($mh -ne [IntPtr]::Zero) { [void][MgW]::ShowWindow($mh, 9) }; Say @{stage='manual'} }
    foreach ($w in $root.FindAll($T::Children, $mine)) {
      $cls = $w.Current.ClassName; $name = $w.Current.Name
      if ($cls -eq '#32770') {
        $txt = (($w.FindAll($T::Descendants, (Cond $A::ControlTypeProperty $CT::Text)) | ForEach-Object { $_.Current.Name }) -join ' ').Trim()
        $ok = $w.FindFirst($T::Descendants, (Cond $A::ControlTypeProperty $CT::Button))
        if ($txt -match 'succeed') { Say @{stage='done'; text=$txt} } else { Say @{stage='error'; text=$txt} }
        if ($ok) { $oh = [IntPtr]$ok.Current.NativeWindowHandle; if ($oh -ne [IntPtr]::Zero) { [void][MgW]::PostMessage($oh, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) } }
        Start-Sleep -Milliseconds 800
        if ($txt -match 'succeed') { try { ($main.GetCurrentPattern([System.Windows.Automation.WindowPattern]::Pattern)).Close() } catch {} ; exit 0 }
        exit 3
      }
      $pb = $w.FindFirst($T::Descendants, (Cond $A::ControlTypeProperty $CT::ProgressBar))
      if ($pb) {
        $seen = $true
        try { $rv = $pb.GetCurrentPattern([System.Windows.Automation.RangeValuePattern]::Pattern); $v = [double]$rv.Current.Value; $mx = [double]$rv.Current.Maximum; if ($mx -le 0) { $mx = 100 }
          $f = [math]::Round($v / $mx, 3); if ($f -ne $lastV) { Say @{stage='progress'; v=$f}; $lastV = $f } } catch {}
        $s = (($w.FindAll($T::Descendants, (Cond $A::ControlTypeProperty $CT::Text)) | ForEach-Object { $_.Current.Name }) -join ' ').Trim()
        if ($s -and $s -ne $lastS) { Say @{stage='status'; text=$s}; $lastS = $s }
      }
    }
    Start-Sleep -Milliseconds 120
  }
  if ($p.HasExited) { Say @{stage='exited'} } else { Say @{stage='timeout'} }
} catch { Say @{stage='error'; text=$_.Exception.Message} ; exit 1 }`;
  async function flash() {
    const fwm = upd.latest && upd.latest.firmware; if (!fwm || !fwm.file) return {ok: false, error: "no firmware in the update"};
    const fp = path.join(ud, "firmware", `Intent-firmware-build${fwm.build}.exe`);
    let have = false; try { have = sha(fs.readFileSync(fp)) === fwm.sha256; } catch (e) {}
    if (!have) {
      progress({kind: "fw", phase: "download", p: 0, text: `Downloading firmware build ${fwm.build}`});
      const b = await get(fwm.file, got => progress({kind: "fw", phase: "download", p: fwm.size ? Math.min(1, got / fwm.size) : 0.5, text: `Downloading firmware build ${fwm.build}`}));
      if (sha(b) !== fwm.sha256) throw new Error("the firmware download arrived damaged (checksum)");
      fs.mkdirSync(path.dirname(fp), {recursive: true}); fs.writeFileSync(fp, b);
    }
    progress({kind: "fw", phase: "verify", p: 1, text: "Firmware checked (SHA-256)"});
    if (process.env.MG75_FAKE_FLASH) return fakeFlash();
    if (process.platform !== "win32") throw new Error("flashing needs Windows");
    const ps1 = path.join(ud, "flash-driver.ps1"); fs.writeFileSync(ps1, FLASH_PS);
    return new Promise(res => {
      const pr = spawn("powershell.exe", ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", ps1, "-Exe", fp], {windowsHide: true});
      let buf = "", result = null;
      const onLine = l => { let o; try { o = JSON.parse(l); } catch (e) { return; }
        if (o.stage === "progress") progress({kind: "fw", phase: "write", p: o.v, text: "Writing"});
        else if (o.stage === "status") progress({kind: "fw", phase: "status", text: o.text});
        else if (o.stage === "done") { result = {ok: true, text: o.text}; progress({kind: "fw", phase: "done", p: 1, text: o.text}); }
        else if (o.stage === "error" || o.stage === "timeout") { result = {ok: false, error: o.text || "the updater took too long"}; progress({kind: "fw", phase: "error", text: result.error}); }
        else progress({kind: "fw", phase: o.stage, text: o.text || ""});
        if (o.stage === "clicked") setTimeout(() => show(), 500);
      };
      pr.stdout.on("data", d => { buf += d.toString("utf8"); let i; while ((i = buf.indexOf("\n")) >= 0) { onLine(buf.slice(0, i).replace(/\r$/, "")); buf = buf.slice(i + 1); } });
      pr.on("error", e => res({ok: false, error: "couldn't start PowerShell (" + e.message + ")"}));
      pr.on("exit", () => res(result || {ok: false, error: "the updater closed without saying it finished"}));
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
    return {ok: true};
  }
  function guarded(fn) { return async () => { if (busy) return {ok: false, error: "an update is already running"}; busy = fn().catch(e => { progress({kind: fn === flash ? "fw" : "app", phase: "error", text: e.message}); return {ok: false, error: e.message}; }).finally(() => { busy = null; }); return busy; }; }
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
}
'@
$last=''; $lastH=[IntPtr]::Zero; $name=''
while ($true) {
  $h=[MgFg]::GetForegroundWindow()
  if ($h -ne [IntPtr]::Zero) {
    if ($h -ne $lastH) { $procId=0; [void][MgFg]::GetWindowThreadProcessId($h,[ref]$procId); $name=''; try { $name=(Get-Process -Id $procId).ProcessName } catch {}; $lastH=$h }
    $sb=New-Object System.Text.StringBuilder 512; [void][MgFg]::GetWindowText($h,$sb,512)
    $r=New-Object MgFg+RECT; [void][MgFg]::GetWindowRect($h,[ref]$r)
    $b=[System.Windows.Forms.Screen]::FromHandle($h).Bounds
    $full=[int](($r.L -le $b.Left) -and ($r.T -le $b.Top) -and ($r.R -ge $b.Right) -and ($r.B -ge $b.Bottom))
    $line=$name + [char]9 + $sb.ToString().Replace([string][char]9,' ') + [char]9 + $full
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
  function onFocusLine(l) {
    const [exe, title, full] = l.split("\t"); if (exe === undefined) return;
    fwBackoff = 2000;
    focus = {exe: exe || "", title: title || "", fullscreen: full === "1", at: Date.now()};
    send("focus:changed", focus);
  }
  if (process.env.MG75_FAKE_FOCUS) ipcMain.handle("focus:fake", (e, l) => onFocusLine(l));   // build-machine tests

  // ---------------- start ----------------
  app.on("second-instance", show);
  app.whenReady().then(() => {
    const ses = session.defaultSession;
    ses.setDevicePermissionHandler(d => d.deviceType === "hid" && d.device && d.device.vendorId === VID);
    ses.on("select-hid-device", (event, details, callback) => {
      event.preventDefault();
      const list = details.deviceList || [], d = list.find(x => x.vendorId === VID && (x.collections || []).some(c => c.usagePage === 0xFF01)) || list.find(x => x.vendorId === VID);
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
    ipcMain.handle("upd:flash", () => doFlash());
    ipcMain.handle("app:restart", () => { quitting = true; app.relaunch(); app.exit(0); });
    ipcMain.handle("focus:now", () => focus);
    if (settings.firstRun) { app.setLoginItemSettings({openAtLogin: true, args: ["--hidden"]}); settings.firstRun = false; saveSettings(); }
    const relogin = path.join(ud, "relogin");                 // moved over from "MG75 Studio": start with Windows under the new name
    if (fs.existsSync(relogin)) { app.setLoginItemSettings({openAtLogin: true, args: ["--hidden"]}); try { fs.unlinkSync(relogin); } catch (e) {} }
    createWindow(); buildTray(); startFocusWatch();
    screen.on("display-added", buildTray); screen.on("display-removed", buildTray);
    setTimeout(() => check(false), 15000); setInterval(() => check(false), 3 * 3600 * 1000);
    if (process.env.MG75_SELFTEST) selftest();
  });
  app.on("before-quit", () => { quitting = true; if (fw) try { fw.kill(); } catch (e) {} });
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
        console.log("SELFTEST-FLASH", JSON.stringify({ok: fl.ok, error: fl.error, file: fs.existsSync(path.join(ud, "firmware", `Intent-firmware-build${c.firmware.build}.exe`))}));
        const inst = await doInstall();
        await new Promise(r => setTimeout(r, 4000));
        const now = await win.webContents.executeJavaScript(`({url: location.href, marker: !!document.getElementById("selftest-marker"), studio: !!document.getElementById("lxlayers")})`);
        console.log("SELFTEST-INSTALL", JSON.stringify({ok: inst.ok, pageOnly: inst.pageOnly, error: inst.error, state: upd.state, core: upd.core, now, events: [...new Set(ev)].join(",")}));
      }
    } catch (e) { console.log("SELFTEST ERROR", e.message); }
    if (!process.env.MG75_SELFTEST_STAY) { quitting = true; app.exit(0); }
  }
};
