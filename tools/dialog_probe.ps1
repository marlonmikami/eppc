param([string]$Exe, [int]$Seconds = 120, [string]$Click = "")
# Start a program and answer its windows without a person: every visible top-level window
# of the process is reported once (title and texts); a button whose text is in -Click
# (comma-separated, e.g. "No,Launch Game") is clicked; a dialog box with none of them gets
# WM_CLOSE. For testing the launcher's messages.
Add-Type @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class W {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc f, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    public static string Cls(IntPtr h) { var c = new StringBuilder(64); GetClassName(h, c, 64); return c.ToString(); }
    public static string Txt(IntPtr h) { var s = new StringBuilder(4096); GetWindowText(h, s, 4096); return s.ToString(); }
    public static List<IntPtr> Tops(uint pid) {
        var r = new List<IntPtr>();
        EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
            if (p == pid && IsWindowVisible(h)) r.Add(h); return true; }, IntPtr.Zero);
        return r;
    }
    public static List<IntPtr> Kids(IntPtr d) {
        var r = new List<IntPtr>();
        EnumChildWindows(d, (h, l) => { r.Add(h); return true; }, IntPtr.Zero);
        return r;
    }
}
"@
$want = @($Click.Split(",") | Where-Object { $_ } | ForEach-Object { $_.Trim() })
$p = Start-Process -FilePath $Exe -PassThru
$t0 = Get-Date
$seen = @{}
function Stamp { "{0,6:N1}s" -f ((Get-Date) - $t0).TotalSeconds }
while (-not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt $Seconds) {
    foreach ($d in [W]::Tops([uint32]$p.Id)) {
        $kids = [W]::Kids($d) | Where-Object { [W]::IsWindowVisible($_) }
        $texts = ($kids | ForEach-Object { [W]::Txt($_).Replace("`n", " ") } | Where-Object { $_ }) -join " | "
        $key = "$d|$texts"
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = 1
        "$(Stamp) window [$([W]::Txt($d))] ($([W]::Cls($d))): $texts"
        $btn = $kids | Where-Object { [W]::Cls($_) -eq "Button" -and $want -contains ([W]::Txt($_).Replace("&", "")) } | Select-Object -First 1
        if ($btn) {
            "$(Stamp)   click: $([W]::Txt($btn))"
            [void][W]::PostMessage($btn, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero)   # BM_CLICK
        } elseif ([W]::Cls($d) -eq "#32770") {
            "$(Stamp)   close"
            [void][W]::PostMessage($d, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)     # WM_CLOSE
        }
    }
    Start-Sleep -Milliseconds 250
}
if (-not $p.HasExited) { "still running after $Seconds s: stopping it"; Stop-Process -Id $p.Id -Force }
else { "exited with {0} after {1:N1}s" -f $p.ExitCode, ((Get-Date) - $t0).TotalSeconds }
