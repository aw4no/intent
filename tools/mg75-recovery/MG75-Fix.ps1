# MG75 Fix: gets the right half (chip U2) booting again.
# Step 1 only READS. Step 2 test-runs the right-half program from RAM (nothing is written).
# Step 3 writes ONE 4-byte marker to flash, and only if you type WRITE.

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
$resultsDir = Join-Path $root 'results'
New-Item -ItemType Directory -Force -Path $resultsDir | Out-Null
$logFile = Join-Path $resultsDir 'rescue-log.txt'
('MG75 rescue log ' + (Get-Date)) | Set-Content $logFile

function Say([string]$m, [string]$color) {
    if ($color) { Write-Host $m -ForegroundColor $color } else { Write-Host $m }
    Add-Content -Path $logFile -Value $m
}
function Fwd([string]$p) { return ($p -replace '\\', '/') }

# ---------- OpenOCD ----------
function Find-Ocd {
    $bundled = Join-Path $root 'openocd-pack'
    if (Test-Path $bundled) {
        $b = Get-ChildItem -Path $bundled -Recurse -Depth 6 -Filter 'openocd.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($b) { return $b.FullName }
    }
    $c = Get-Command openocd -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    $places = @((Join-Path $root 'openocd-pack'), (Join-Path (Split-Path -Parent $root) 'openocd-pack'),
        (Join-Path $env:USERPROFILE 'Downloads'), (Join-Path $env:USERPROFILE 'Desktop'),
        (Join-Path $env:APPDATA 'xPacks'), (Join-Path $env:LOCALAPPDATA 'xPacks'), 'C:\xpack', 'C:\Program Files\xPack')
    foreach ($pl in $places) {
        if (Test-Path $pl) {
            $f = Get-ChildItem -Path $pl -Recurse -Depth 6 -Filter 'openocd.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($f) { return $f.FullName }
        }
    }
    return $null
}

function Install-Ocd {
    Say 'OpenOCD (the tool that talks to the chip) was not found. Downloading it from the xPack project on GitHub...' 'Yellow'
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $rel = Invoke-RestMethod -Uri 'https://api.github.com/repos/xpack-dev-tools/openocd-xpack/releases/latest' -Headers @{ 'User-Agent' = 'mg75-rescue' }
        $asset = $rel.assets | Where-Object { $_.name -match '^xpack-openocd-.*-win32-x64\.zip$' } | Select-Object -First 1
        if (-not $asset) { throw 'no Windows download found in the latest release' }
        $zip = Join-Path $root $asset.name
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -UseBasicParsing
        if ($asset.digest -and ($asset.digest -like 'sha256:*')) {
            $want = $asset.digest.Substring(7).ToLower()
            $have = (Get-FileHash -Path $zip -Algorithm SHA256).Hash.ToLower()
            if ($want -ne $have) { Remove-Item $zip -Force; throw 'the download did not match its SHA-256 checksum' }
            Say 'Download matched its SHA-256 checksum.'
        } else {
            Say 'Note: GitHub gave no checksum for this download, so it could not be verified.' 'Yellow'
        }
        Expand-Archive -Path $zip -DestinationPath (Join-Path $root 'openocd-pack') -Force
        Remove-Item $zip -Force
    } catch {
        Say ('Could not download OpenOCD: ' + $_.Exception.Message) 'Red'
        return $false
    }
    return $true
}

function Run-Ocd([string]$cfg, [string[]]$cmds, [int]$timeoutSec) {
    $argStr = '-f "' + (Fwd $cfg) + '"'
    foreach ($c in $cmds) { $argStr += ' -c "' + $c + '"' }
    $o = Join-Path $env:TEMP 'mg75_ocd_out.txt'
    $e = Join-Path $env:TEMP 'mg75_ocd_err.txt'
    Remove-Item $o, $e -ErrorAction SilentlyContinue
    $p = Start-Process -FilePath $script:ocd -ArgumentList $argStr -NoNewWindow -PassThru -RedirectStandardOutput $o -RedirectStandardError $e
    $null = $p.Handle
    $done = $p.WaitForExit($timeoutSec * 1000)
    if (-not $done) { try { $p.Kill() } catch { } }
    $text = ''
    if (Test-Path $o) { $text += [string](Get-Content $o -Raw) }
    if (Test-Path $e) { $text += [string](Get-Content $e -Raw) }
    return [pscustomobject]@{ Text = $text; Done = $done }
}

# ---------- configs (the same read-only setup as the manual kit) ----------
$cfgTail = @'
adapter speed 480
reset_config none
source [find target/swj-dp.tcl]
set _CHIPNAME mg75
swj_newdap $_CHIPNAME cpu -expected-id 0
dap create $_CHIPNAME.dap -chain-position $_CHIPNAME.cpu
target create $_CHIPNAME.cpu cortex_m -dap $_CHIPNAME.dap
$_CHIPNAME.cpu configure -work-area-phys 0x20000000 -work-area-size 0x4000 -work-area-backup 1
'@
# Different OpenOCD builds name the ST-Link SWD transport differently, so we write one config per name and use the first that works.
$candidates = @()
foreach ($t in @('swd', 'dapdirect_swd', 'hla_swd')) {
    $pth = Join-Path $root ('rescue-stlink-' + $t + '.cfg')
    ("source [find interface/stlink.cfg]`ntransport select " + $t + "`n" + $cfgTail) | Set-Content -Path $pth -Encoding ASCII
    $candidates += ,@(('ST-Link (' + $t + ')'), $pth)
}
$pHla = Join-Path $root 'rescue-stlink-oldmode.cfg'
("source [find interface/stlink-hla.cfg]`ntransport select hla_swd`n" + $cfgTail) | Set-Content -Path $pHla -Encoding ASCII
$candidates += ,@('ST-Link (older mode)', $pHla)
$cfgDap = Join-Path $root 'rescue-dap.cfg'
("source [find interface/cmsis-dap.cfg]`ntransport select swd`n" + $cfgTail) | Set-Content -Path $cfgDap -Encoding ASCII
$candidates += ,@('CMSIS-DAP / DAPLink', $cfgDap)

function Classify([string]$text) {
    if ($text -match 'SWD DPIDR' -or $text -match 'processor detected') { return 'connected' }
    if ($text -match "doesn't support|Unknown command|invalid command name|syntax error") { return 'badconfig' }
    if ($text -match 'No ST-LINK detected|open failed|unable to find|unable to open|No CMSIS-DAP|could not find or open|LIBUSB_ERROR|No device found') { return 'noadapter' }
    return 'nochip'
}

function FirstErrors([string]$text) {
    $lines = $text -split "`r?`n" | Where-Object { $_ -match 'Error|Warn' } | Select-Object -First 4
    return ($lines -join "`n")
}

# ---------- start ----------
Clear-Host
Say '=== MG75 fix for the right half (chip U2) ===' 'Cyan'
Say 'Wire the debugger EXACTLY like before, to header P2 (the right chip), holes counted from the square pad:'
Say '   SWDIO -> P2 hole 5'
Say '   SWCLK -> P2 hole 4'
Say '   GND   -> P2 hole 2'
Say 'Nothing on hole 1, 3 or 6. Keyboard plugged into the PC, debugger plugged into the PC.' 'Yellow'
Say ''
[void](Read-Host 'Wired up? Press Enter to continue')
Say ''
$script:ocd = Find-Ocd
if (-not $script:ocd) {
    $okInstall = Install-Ocd
    if ($okInstall) { $script:ocd = Find-Ocd }
}
while (-not $script:ocd) {
    Say 'Could not find or download OpenOCD.' 'Yellow'
    $typed = Read-Host 'Drag openocd.exe (or the folder you unzipped OpenOCD into) onto this window and press Enter, or type Q to quit'
    $typed = $typed.Trim().Trim('"')
    if ($typed -match '^[Qq]$') { break }
    if (Test-Path $typed -PathType Leaf) { $script:ocd = $typed }
    elseif (Test-Path $typed -PathType Container) {
        $f = Get-ChildItem -Path $typed -Recurse -Depth 6 -Filter 'openocd.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($f) { $script:ocd = $f.FullName }
    }
}
if (-not $script:ocd) { Say 'OpenOCD still not found.' 'Red'; Read-Host 'Press Enter to close'; exit 1 }
Say ('Using OpenOCD: ' + $script:ocd)

# ---------- find the debugger and connect ----------
$adapterCfg = $null
foreach ($cand in $candidates) {
    $r = Run-Ocd $cand[1] @('init', 'shutdown') 25
    Add-Content $logFile ("--- adapter test: " + $cand[0] + " ---`n" + $r.Text)
    $c = Classify $r.Text
    if ($c -eq 'connected') { $adapterCfg = $cand[1]; Say ('Connected to the chip with: ' + $cand[0]) 'Green'; break }
    if ($c -eq 'nochip' -and -not $adapterCfg) { $fe = FirstErrors $r.Text; if ($fe) { Say $fe } }
}
if (-not $adapterCfg) {
    Say 'Could not reach the chip. Check the 3 wires and that the keyboard is plugged in, then run this again.' 'Red'
    Say 'If it keeps failing, send me results\rescue-log.txt.' 'Yellow'
    Read-Host 'Press Enter to close'
    exit 1
}

function Get-Word([string]$text, [string]$addr) {
    $m = [regex]::Match($text, '(?im)^' + [regex]::Escape($addr) + ':\s+([0-9a-f]{8})(?:\s+([0-9a-f]{8}))?')
    if ($m.Success) { return @($m.Groups[1].Value.ToLower(), $m.Groups[2].Value.ToLower()) }
    return $null
}

# ---------- step 1: read and check (no writes) ----------
Say ''
Say 'Step 1: checking this really is the right-half chip in the state I expect (read-only)...' 'Cyan'
$chk = Run-Ocd $adapterCfg @('init', 'halt', 'mdw 0x08000000 1', 'mdw 0x08006000 1', 'mdw 0x08008000 2', 'resume', 'shutdown') 40
Add-Content $logFile ("--- step 1 check ---`n" + $chk.Text)
$bootSp = Get-Word $chk.Text '0x08000000'
$flag   = Get-Word $chk.Text '0x08006000'
$app    = Get-Word $chk.Text '0x08008000'
if (-not $bootSp -or -not $flag -or -not $app) {
    Say 'Could not read the chip memory. Nothing was changed. Send me results\rescue-log.txt.' 'Red'
    Read-Host 'Press Enter to close'; exit 1
}
Say ('  bootloader first word: 0x' + $bootSp[0] + '   (expected 20007008)')
Say ('  marker at 0x08006000:  0x' + $flag[0] + '   (expected ffffffff = blank)')
Say ('  right-half program:    0x' + $app[0] + ' 0x' + $app[1] + '   (expected 20007208 08008231)')
if ($flag[0] -eq '41544b38') {
    Say 'The marker is already written. Unplug and replug the keyboard USB, then test the right half.' 'Green'
    Read-Host 'Press Enter to close'; exit 0
}
if ($bootSp[0] -ne '20007008' -or $flag[0] -ne 'ffffffff' -or $app[0] -ne '20007208' -or $app[1] -ne '08008231') {
    Say 'This does not match what I saw in your dump (wrong chip, or it changed). I will NOT write anything.' 'Red'
    Say 'Send me results\rescue-log.txt.' 'Yellow'
    Read-Host 'Press Enter to close'; exit 1
}
Say 'Everything matches your dump.' 'Green'

# ---------- step 2 (optional) ----------
Say ''
$skip = Read-Host 'Step 2 is the hand-started test you already did. Press Enter to skip it and go to the write, or type T to run it again'
if ($skip -match '^[Tt]') {
Say ''
Say 'Step 2: starting the right-half program by hand (nothing is written to flash).' 'Cyan'
Say 'It runs until you unplug the keyboard USB. Watch whether the right half of the keyboard works now.'
$run = Run-Ocd $adapterCfg @('init', 'reset halt', 'mww 0xE000ED08 0x08008000', 'reg msp 0x20007208', 'reg pc 0x08008230', 'resume', 'shutdown') 40
Add-Content $logFile ("--- step 2 test run ---`n" + $run.Text)
if ($run.Text -match 'Error') { Say ('OpenOCD reported: ' + (FirstErrors $run.Text)) 'Yellow' }
Say 'Keep the keyboard plugged in and test the right-half keys now.'
$ans = Read-Host 'Does the right half work now? Type Y or N'
Add-Content $logFile ("user answer after test run: " + $ans)
if ($ans -notmatch '^[Yy]') {
    Say 'OK. Nothing was written. Send me results\rescue-log.txt and tell me what happened (any keys? lights?).' 'Yellow'
    Read-Host 'Press Enter to close'; exit 0
}

}

# ---------- step 3: write the 4-byte marker ----------
Say ''
Say 'Step 3: make it permanent.' 'Cyan'
Say 'This writes ONE 4-byte value (the "program is valid" marker, ASCII 8KTA) at 0x08006000, which is blank right now.'
Say 'It writes 8 bytes: the marker plus one blank word next to it (the chip programs 8 bytes at a time). It does not erase anything and does not touch the bootloader or the program. It is the value the bootloader checks before starting the program.'
$w = Read-Host 'Type WRITE to do it, or press Enter to stop here'
if ($w -ne 'WRITE') { Say 'Stopped. Nothing was written.' 'Yellow'; Read-Host 'Press Enter to close'; exit 0 }

$tclText = @'
proc rd {a} { if {[catch {set x [read_memory $a 32 1]} e]} { return -1 }; return [expr {[lindex $x 0] & 0xFFFFFFFF}] }
proc regs {label} {
  set o "$label:"
  foreach off {0x00 0x04 0x08 0x0C 0x10} { append o [format " +%s=%08x" $off [rd [expr {0x40022000 + $off}]]] }
  echo $o
}
proc tryw {a v} { if {[catch {mww $a $v} e]} { echo "  FAIL mww $a $v"; return 0 }; echo "  ok   mww $a $v"; return 1 }
proc busywait {} { for {set n 0} {$n < 200} {incr n} { set st [rd 0x40022008]; if {$st == -1} { return -1 }; if {!($st & 2)} { return $st }; sleep 5 }; return -2 }
proc finish {} {
  echo {=== readback ===}
  echo [format "0x08006000: %08x" [rd 0x08006000]]
  echo [format "0x08008000: %08x %08x" [rd 0x08008000] [rd 0x08008004]]
  echo [format "0x08000000: %08x" [rd 0x08000000]]
  catch {resume}
  shutdown
}
init
reset halt
regs {controller before}
tryw 0x40022010 0x45670123
tryw 0x40022010 0xCDEF89AB
regs {controller after unlock}
if {[rd 0x40022004] == -1 || ([rd 0x40022004] & 1)} { echo {ABORT: controller did not unlock, nothing written}; finish }
tryw 0x40022008 0x0001003D
set st [busywait]
echo [format "status before program: %08x" $st]
if {$st == -1 || $st == -2 || ($st & 0x1003C)} { echo {ABORT: controller reports an error or stays busy, nothing written}; tryw 0x40022004 0x1; finish }
tryw 0x40022004 0x00000002
regs {controller in program mode}
if {[catch {write_memory 0x08006000 32 {0x41544B38 0xFFFFFFFF}} e]} { echo "FAIL write_memory: $e" } else { echo {  ok   wrote marker + blank word} }
set st [busywait]
echo [format "status after program: %08x" $st]
tryw 0x40022004 0x00000000
tryw 0x40022004 0x00000001
regs {controller end}
finish
'@
$tclPath = Join-Path $resultsDir 'write-marker.tcl'
$tclText | Set-Content -Path $tclPath -Encoding ASCII
$wr = Run-Ocd $adapterCfg @('source {' + (Fwd $tclPath) + '}') 90
Add-Content $logFile ("--- step 3 write ---`n" + $wr.Text)
$rf = $wr.Text.Substring([Math]::Max(0, $wr.Text.IndexOf('=== readback ===')))
$f2 = Get-Word $rf '0x08006000'
$a2 = Get-Word $rf '0x08008000'
if ($f2 -and $f2[0] -eq '41544b38' -and $a2 -and $a2[0] -eq '20007208') {
    Say 'Written and verified: marker 0x41544b38 is in place, program and bootloader unchanged.' 'Green'
    Say 'Now unplug the keyboard USB, wait 3 seconds, plug it back in WITHOUT the debugger wires moving, and test the right half.' 'Green'
} else {
    Say 'The write did not read back as expected. Send me results\rescue-log.txt before doing anything else.' 'Red'
}
Say 'Done. You can remove the debugger wires after the keyboard works on its own.'
Read-Host 'Press Enter to close'
