<#
.SYNOPSIS
Captures the window of a running beam-app without disturbing the owner.

.DESCRIPTION
Moves the window to the second monitor and captures it with PrintWindow. It sends
no input, does not bring the window to the front and does not capture the screen.

.EXAMPLE
./tools/test-window.ps1 -Id 1234 -Out shot.png
#>
param(
    [Parameter(Mandatory)][int]$Id,
    [Parameter(Mandatory)][string]$Out,
    [int]$W = 0,       # window size; 0 keeps the current one
    [int]$H = 0
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class TestWindow {
    public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
}
"@

$process = Get-Process -Id $Id
$window = $process.MainWindowHandle
if ($window -eq [IntPtr]::Zero) { throw 'beam-app has no window' }

# SWP_NOZORDER | SWP_NOACTIVATE, plus SWP_NOSIZE when no size is given.
$second = [System.Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1
if ($second) {
    $area = $second.WorkingArea
    [TestWindow]::SetWindowPos($window, [IntPtr]::Zero, $area.X + 40, $area.Y + 40, $W, $H,
        $(if ($W -gt 0) { 0x0014 } else { 0x0015 })) | Out-Null
}
Start-Sleep -Milliseconds 500
$rect = New-Object TestWindow+RECT
[TestWindow]::GetWindowRect($window, [ref]$rect) | Out-Null
$bitmap = New-Object System.Drawing.Bitmap ($rect.R - $rect.L), ($rect.B - $rect.T)
$graphics = [System.Drawing.Graphics]::FromImage($bitmap)
$dc = $graphics.GetHdc()
[TestWindow]::PrintWindow($window, $dc, 2) | Out-Null  # PW_RENDERFULLCONTENT
$graphics.ReleaseHdc($dc)
$bitmap.Save([IO.Path]::GetFullPath($Out))
"saved $($bitmap.Width)x$($bitmap.Height) at $($rect.L),$($rect.T)"
