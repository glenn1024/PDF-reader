# 在真正的 Windows 上檢查畫面:滑鼠移到側邊欄項目上時,文字不能消失。
param([string]$Exe, [string]$Pdf)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class U {
  public struct P { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, int d, IntPtr e);
}
'@
[void][U]::SetProcessDPIAware()
New-Item HKCU:\Software\PDFReader -Force | Out-Null
Set-ItemProperty HKCU:\Software\PDFReader Sidebar 1 -Type DWord
$app = Start-Process $Exe "`"$Pdf`"" -PassThru
foreach ($i in 1..20) { Start-Sleep 1; $app.Refresh(); if ($app.MainWindowTitle -like '*.pdf*') { break } }
$h = $app.MainWindowHandle
[void][U]::SetForegroundWindow($h)
$k = [U]::GetDpiForWindow($h) / 96
$o = New-Object U+P; [void][U]::ClientToScreen($h, [ref]$o)
function Shot($name) {
  $b = New-Object Drawing.Bitmap ([int](400 * $k)), ([int](300 * $k))
  $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($o.X, $o.Y, 0, 0, $b.Size); $g.Dispose()
  $b.Save("$PWD/$name.png"); $b
}
function Ink($b, $row) {  # 該列標題範圍內的深色像素數
  $n = 0
  for ($y = [int]((44 + 28 * $row + 4) * $k); $y -lt (44 + 28 * $row + 24) * $k; $y++) {
    for ($x = [int](40 * $k); $x -lt 200 * $k; $x++) { if ($b.GetPixel($x, $y).GetBrightness() -lt 0.6) { $n++ } } }
  $n
}
[void][U]::SetCursorPos($o.X + 600 * $k, $o.Y + 500 * $k); Start-Sleep 1
$plain = Shot plain
$bad = @()
foreach ($row in 0..5) {
  $before = Ink $plain $row
  if ($before -lt 5) { continue }
  [void][U]::SetCursorPos($o.X + 90 * $k, $o.Y + (44 + 28 * $row + 14) * $k)
  [U]::mouse_event(1, 1, 0, 0, [IntPtr]::Zero)
  Start-Sleep -Milliseconds 300; $a = Ink (Shot "hover$row") $row
  Start-Sleep -Milliseconds 1200; $c = Ink (Shot "hover$row-later") $row
  Write-Host "row ${row}: ink $before, hover $a, later $c"
  if ($a -lt $before / 2 -or $c -lt $before / 2) { $bad += $row }
}
[void]$app.CloseMainWindow(); [void]$app.WaitForExit(5000)
if ($bad) {
  foreach ($f in 'plain', "hover$($bad[0])", "hover$($bad[0])-later") { Write-Host "IMG $f $([Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD/$f.png")))" }
  throw "text disappears on hover in rows: $bad"
}
