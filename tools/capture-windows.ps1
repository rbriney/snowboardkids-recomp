# Saves a screenshot of every running game window (oldest copy first: host, join1, join2, ...), for checking what
# each copy shows during an unattended netplay test. Works while the windows overlap each other.
# Usage: powershell -ExecutionPolicy Bypass -File tools\capture-windows.ps1 -OutDir path [-Label name]
param(
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$Label = (Get-Date -Format "HHmmss")
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class SbkCapture {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hWnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
# Without this, display scaling (e.g. 125%) reports a smaller window and only part of it is captured.
[SbkCapture]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$copies = @(Get-Process SnowboardKidsRecompiled -ErrorAction SilentlyContinue |
    Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero } | Sort-Object StartTime)
for ($i = 0; $i -lt $copies.Count; $i++) {
    $role = if ($i -eq 0) { "host" } else { "join$i" }
    $rect = New-Object SbkCapture+RECT
    [SbkCapture]::GetClientRect($copies[$i].MainWindowHandle, [ref]$rect) | Out-Null
    $w = [Math]::Max(1, $rect.Right - $rect.Left); $h = [Math]::Max(1, $rect.Bottom - $rect.Top)
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    # 1 = client area only, 2 = PW_RENDERFULLCONTENT (needed for GPU-rendered windows).
    [SbkCapture]::PrintWindow($copies[$i].MainWindowHandle, $hdc, 3) | Out-Null
    $g.ReleaseHdc($hdc); $g.Dispose()
    $path = Join-Path $OutDir "$Label-$role.png"
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    Write-Host $path
}
