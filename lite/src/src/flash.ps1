param([string]$Exe, [string]$Log)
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
Note "---- start $Exe"
$p = $null
try { $p = Start-Process -FilePath $Exe -PassThru } catch { Say @{stage='error'; text=('could not open the updater: ' + $_.Exception.Message)}; exit 2 }
$name = $p.ProcessName
Say @{stage='launch'}
$clicked = $false; $seen = $false; $manual = $false; $lastV = -1; $lastS = ''; $maxV = 0; $jump = $false; $t0 = Get-Date; $gone = $null; $mainH = [IntPtr]::Zero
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
        if ($good) { Say @{stage='done'; text=$txt} } else { Say @{stage='error'; text=$txt} }
        if ($ok) { [void][MgW]::PostMessage($ok, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) }
        # IROK's updater is left open on purpose: it may still be finishing the second chip after its message, and
        # closing it early could interrupt that. You close it yourself once it's idle.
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
