# MG75 Rescue: ONE-CLICK, READ-ONLY.
# Finds your debugger, tries to reach the right-half chip (U2) through P2, and saves what it reads.
# It never erases, unlocks or writes anything to the keyboard.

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
Say '=== MG75 rescue (read-only) ===' 'Cyan'
Say 'Before you start, check:'
Say '  - The keyboard is plugged into the PC.'
Say '  - The debugger has ONLY 3 wires connected: GND, SWDIO and SWCLK. Leave 3V3, 5V, SWO, NRST, TXD and RXD empty.'
Say '  - All three wires are on scraped copper rings of the header (P1 or P2). NEVER put a wire on hole 1 (the square pad): it is probably the 3.3 V supply.' 'Yellow'
Say 'This tool only reads. It never erases, unlocks or writes the chip.' 'Green'
Say ''

$which = Read-Host 'Which header are you wired to? Type 1 for P1 (left chip U1) or 2 for P2 (right chip U2)'
if ($which -eq '1') { $tag = 'U1'; $hdr = 'P1' } else { $tag = 'U2'; $hdr = 'P2' }
Say ('Reading chip ' + $tag)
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

# Triples of P2 holes to try: (SWDIO, SWCLK, GND). Holes are numbered 1 to 6 from the P2 label side.
# HOLE 1 IS NEVER USED: it appears to be the 3.3 V supply (a GND wire on it made the keyboard power-cycle).
# First: SWD on holes 5 and 6 (the traces from those holes run toward the chip's SWD corner) with GND on holes 2, 3, 4.
# Then every other combination of holes 2 to 6, so nothing is skipped.
$pairs = New-Object System.Collections.ArrayList
$seen = @{}
function Add-Triple([int]$x, [int]$y, [int]$z) {
    $k = "$x-$y-$z"
    if ($x -ne 1 -and $y -ne 1 -and $z -ne 1 -and $x -ne $y -and $x -ne $z -and $y -ne $z -and -not $seen.ContainsKey($k)) { $seen[$k] = 1; [void]$pairs.Add(@($x, $y, $z)) }
}
Add-Triple 5 4 2   # the wiring that worked on P2: SWDIO hole 5, SWCLK hole 4, GND hole 2
foreach ($sp in @(@(6, 5), @(5, 6))) { foreach ($z in @(2, 3, 4)) { Add-Triple $sp[0] $sp[1] $z } }
foreach ($z in @(2, 3, 4)) { foreach ($x in 2..6) { foreach ($y in 2..6) { Add-Triple $x $y $z } } }
foreach ($z in 2..6) { foreach ($x in 2..6) { foreach ($y in 2..6) { Add-Triple $x $y $z } } }

$adapterCfg = $null
$adapterName = ''
$connected = $false
$i = 0
while ($i -lt $pairs.Count -and -not $connected) {
    $sw = $pairs[$i][0]; $sc = $pairs[$i][1]; $gd = $pairs[$i][2]
    Say ''
    if ($i -eq 0) {
        Say ("Attempt 1: SWDIO on $hdr hole $sw, SWCLK on $hdr hole $sc, GND on $hdr hole $gd.") 'Cyan'
        $ans = Read-Host 'Wired up and both devices plugged in? Press Enter to start (or type Q to quit)'
    } else {
        Say ("Attempt " + ($i + 1) + " of " + $pairs.Count + ": SWDIO on $hdr hole $sw, SWCLK on $hdr hole $sc, GND on $hdr hole $gd.") 'Cyan'
        Say 'Unplug the DEBUGGER from the PC first, move the three wires, check each one only touches its own hole, then plug the debugger in again.'
        $ans = Read-Host 'Press Enter to try (or type Q to quit)'
    }
    if ($ans -match '^[Qq]') { break }

    # find which kind of debugger it is, once
    if (-not $adapterCfg) {
        foreach ($cand in $candidates) {
            $r = Run-Ocd $cand[1] @('init', 'shutdown') 25
            Add-Content $logFile ("--- adapter test: " + $cand[0] + " ---`n" + $r.Text)
            $c = Classify $r.Text
            if ($c -ne 'noadapter' -and $c -ne 'badconfig') { $adapterCfg = $cand[1]; $adapterName = $cand[0]; break }
        }
        if (-not $adapterCfg) {
            Say 'The debugger was not detected as ST-Link or CMSIS-DAP. Check that it is plugged in and shows up in Device Manager.' 'Red'
            Say 'If Windows shows it with a warning sign, it needs a driver (Zadig / WinUSB, or the ST-Link driver). Tell me what Device Manager calls it.' 'Yellow'
            continue
        }
        Say ('Debugger found: ' + $adapterName) 'Green'
    }

    $r = Run-Ocd $adapterCfg @('init', 'shutdown') 25
    Add-Content $logFile ("--- attempt " + ($i + 1) + " (SWDIO hole $sw, SWCLK hole $sc, GND hole $gd) ---`n" + $r.Text)
    $c = Classify $r.Text
    if ($c -eq 'connected') {
        $connected = $true
        Say 'Connected to the chip!' 'Green'
    } else {
        Say 'No answer from the chip with this wiring.' 'Yellow'
        $fe = FirstErrors $r.Text
        if ($fe) { Say $fe }
        $i++
    }
}

if (-not $connected) {
    Say ''
    Say 'Did not reach the chip. Send me the file results\rescue-log.txt (inside this folder).' 'Yellow'
    Read-Host 'Press Enter to close'
    exit 0
}

# ---------- connected: read only ----------
Say ''
Say 'Reading chip information (read-only)...' 'Cyan'
$idCmds = @('init', 'echo {=== ids ===}', 'mdw 0xE000ED00', 'mdw 0xE0042000', 'mdw 0x1FFFF7E0', 'mdw 0x1FFFF7E8 3',
    'echo {=== option bytes ===}', 'mdw 0x1FFFF800 4', 'echo {=== flash controller ===}', 'mdw 0x40022000 8',
    'echo {=== where the CPU is ===}', 'halt', 'reg pc', 'reg lr', 'reg sp', 'reg xpsr',
    'echo {=== vector table ===}', 'mdw 0x08000000 8', 'mdw 0x08006000 8', 'resume', 'shutdown')
$r = Run-Ocd $adapterCfg $idCmds 60
$r.Text | Set-Content (Join-Path $resultsDir ('identify-' + $tag + '.txt'))
Say ('Saved identify-' + $tag + '.txt')

Say 'Copying the chip flash to files (read-only, about a minute)...' 'Cyan'
$lo = Fwd (Join-Path $resultsDir ('flash-' + $tag + '.bin'))
$hi = Fwd (Join-Path $resultsDir ('flash-' + $tag + '-hi.bin'))
$bkCmds = @('init', ('dump_image {' + $lo + '} 0x08000000 0x40000'), ('dump_image {' + $hi + '} 0x08040000 0x40000'), 'shutdown')
$r = Run-Ocd $adapterCfg $bkCmds 240
$r.Text | Set-Content (Join-Path $resultsDir ('backup-' + $tag + '.txt'))
foreach ($f in @(('flash-' + $tag + '.bin'), ('flash-' + $tag + '-hi.bin'))) {
    $pth = Join-Path $resultsDir $f
    if (Test-Path $pth) { Say ($f + ': ' + (Get-Item $pth).Length + ' bytes') } else { Say ($f + ': not saved (see backup-' + $tag + '.txt)') 'Yellow' }
}

$zipOut = Join-Path $root ('send-me-' + $tag + '.zip')
Compress-Archive -Path (Join-Path $resultsDir '*') -DestinationPath $zipOut -Force
Say ''
Say ('Done. Send me the file send-me-' + $tag + '.zip from this folder.') 'Green'
Invoke-Item $root
Read-Host 'Press Enter to close'
