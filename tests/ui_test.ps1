# 在真正的 Windows 上檢查畫面:滑鼠移到側邊欄項目上時,文字不能消失;再開啟的檔案要成為同一視窗的分頁;
# 左右鍵可換頁;起始畫面的最近檔案可以點開;可還原上次的分頁。
param([string]$Exe, [string]$Pdf)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class U {
  public struct P { public int X, Y; }
  public struct Box { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, ref Box r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern void keybd_event(byte k, byte s, uint f, IntPtr e);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, int d, IntPtr e);
}
'@
[void][U]::SetProcessDPIAware()
if (-not (Test-Path HKCU:\Software\PDFReader)) { New-Item HKCU:\Software\PDFReader | Out-Null }
Set-ItemProperty HKCU:\Software\PDFReader Sidebar 1 -Type DWord
$app = Start-Process $Exe "`"$Pdf`"" -PassThru
foreach ($i in 1..20) { Start-Sleep 1; $app.Refresh(); if ($app.MainWindowTitle -like '*.pdf*') { break } }
$h = $app.MainWindowHandle
[void][U]::SetForegroundWindow($h)
$k = [U]::GetDpiForWindow($h) / 96
$o = New-Object U+P; [void][U]::ClientToScreen($h, [ref]$o)
function Shot($name, $w = 400, $ht = 300) {
  $b = New-Object Drawing.Bitmap ([int]($w * $k)), ([int]($ht * $k))
  $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($o.X, $o.Y, 0, 0, $b.Size); $g.Dispose()
  $b.Save("$PWD/$name.png"); $b
}
function Ink($b, $row) {  # 該列標題範圍內的深色像素數
  $n = 0
  for ($y = [int]((44 + 28 * $row + 4) * $k); $y -lt (44 + 28 * $row + 24) * $k; $y++) {
    for ($x = [int](40 * $k); $x -lt 200 * $k; $x++) { if ($b.GetPixel($x, $y).GetBrightness() -lt 0.6) { $n++ } } }
  $n
}
function Point($x, $y) { [void][U]::SetCursorPos($o.X + $x * $k, $o.Y + $y * $k); [U]::mouse_event(1, 1, 0, 0, [IntPtr]::Zero); Start-Sleep -Milliseconds 300 }
function Press { [U]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero); [U]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero); Start-Sleep -Milliseconds 400 }
function Tap($vk, [switch]$Ctrl) {
  if ($Ctrl) { [U]::keybd_event(0x11, 0, 0, [IntPtr]::Zero) }
  [U]::keybd_event($vk, 0, 0, [IntPtr]::Zero); [U]::keybd_event($vk, 0, 2, [IntPtr]::Zero)
  if ($Ctrl) { [U]::keybd_event(0x11, 0, 2, [IntPtr]::Zero) }
  Start-Sleep -Milliseconds 400
}
Point 600 400; Press
# 兩個書籤:第 1 頁與最後一頁
Tap 0x42 -Ctrl; Tap 0x23; Tap 0x42 -Ctrl
$bad = @()
foreach ($pass in 'fresh', 'clicked') {
  if ($pass -eq 'clicked') { Point 90 114; Press; }
  Point 600 500; Start-Sleep 1
  $plain = Shot "$pass-plain"
  foreach ($row in 0..3) {
    $before = Ink $plain $row
    Point 90 (44 + 28 * $row + 14)
    $a = Ink (Shot "$pass-$row-hover") $row
    Start-Sleep -Milliseconds 1200; $c = Ink (Shot "$pass-$row-later") $row
    Write-Host "$pass row ${row}: ink $before, hover $a, later $c"
    if ($before -lt 5 -or $a -lt $before / 2 -or $c -lt $before / 2) { $bad += "$pass-$row" }
  }
}
# 分頁:同時啟動兩個程序,檔案都要進到原本的視窗
$dir = Split-Path $Pdf
$others = foreach ($n in 'second.pdf', 'third.pdf') { Copy-Item $Pdf "$dir/$n"; Start-Process $Exe "`"$dir/$n`"" -PassThru }
foreach ($p in $others) { if (-not $p.WaitForExit(15000)) { throw 'second instance opened its own window' } }
Start-Sleep 2; $app.Refresh(); $first = $app.MainWindowTitle
$null = Shot tabs
[void][U]::SetForegroundWindow($h)
Tap 0x09 -Ctrl; $app.Refresh(); $next = $app.MainWindowTitle   # 從最後一個分頁繞回第一個
Write-Host "tabs: '$first' -> '$next'"
if ($first -notmatch '^(second|third)\.pdf' -or $next -notlike '*copy.pdf*') { $bad += 'tabs' }
# 左右鍵:畫面內容要跟著換頁,再回到原處
function Page { $b = Shot page 900 700; $m = New-Object IO.MemoryStream; $b.Save($m, 'Png'); [BitConverter]::ToString([Security.Cryptography.SHA256]::HashData($m.ToArray())) }
Point 600 650; Press; Tap 0x24; Start-Sleep 1; $p1 = Page  # 先點頁面,Home 才不會被側邊欄收走
Tap 0x27; Start-Sleep 1; $p2 = Page
Tap 0x25; Start-Sleep 1; $p3 = Page
Write-Host "tabs: arrow keys changed=$($p1 -ne $p2) returned=$($p1 -eq $p3)"
if ($p1 -eq $p2 -or $p1 -ne $p3) { $bad += 'arrows' }
Stop-Process $app; $app.WaitForExit()
# 起始畫面:點第一個最近開啟的檔案
$app = Start-Process $Exe -PassThru
foreach ($i in 1..20) { Start-Sleep 1; $app.Refresh(); if ($app.MainWindowHandle -ne 0) { break } }
$h = $app.MainWindowHandle; [void][U]::SetForegroundWindow($h); $o = New-Object U+P; [void][U]::ClientToScreen($h, [ref]$o)
Start-Sleep 1; $null = Shot start 960 800
$c = New-Object U+Box; [void][U]::GetClientRect($h, [ref]$c)
$rows = (Get-ItemProperty HKCU:\Software\PDFReader).Recent.Trim().Split("`n").Count
$vh = $c.B / $k - 44
Point ($c.R / $k / 2) (44 + [Math]::Max(100, ($vh - 46 * $rows) / 2) + 23); Press; Start-Sleep 1
$app.Refresh(); Write-Host "tabs: start page opened '$($app.MainWindowTitle)' ($rows recent files)"
if ($app.MainWindowTitle -notlike '*.pdf*') { $bad += 'recent' }
[void]$app.CloseMainWindow(); [void]$app.WaitForExit(5000)
# 繼續上次的內容:關閉時記下分頁,下次不帶檔案啟動時還原
Set-ItemProperty HKCU:\Software\PDFReader Resume 1 -Type DWord
$dir2 = "$dir/second.pdf"
$app = Start-Process $Exe "`"$Pdf`" `"$dir2`"" -PassThru
Start-Sleep 4; [void]$app.CloseMainWindow(); [void]$app.WaitForExit(5000)
$app = Start-Process $Exe -PassThru
Start-Sleep 4; $app.Refresh(); $n = @((Get-ItemProperty HKCU:\Software\PDFReader).Session.Trim().Split("`n")).Count
Write-Host "tabs: resumed '$($app.MainWindowTitle)' ($n entries)"
if ($app.MainWindowTitle -notlike 'second.pdf*' -or $n -ne 3) { $bad += 'resume' }
Stop-Process $app
Remove-ItemProperty HKCU:\Software\PDFReader Resume, Session
Write-Host "IMG start.png $([Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD/start.png")))"
Write-Host "IMG tabs.png $([Convert]::ToBase64String([IO.File]::ReadAllBytes("$PWD/tabs.png")))"
if ($bad) {
  foreach ($f in Get-ChildItem *-plain.png, *-hover.png, *-later.png) { Write-Host "IMG $($f.Name) $([Convert]::ToBase64String([IO.File]::ReadAllBytes($f.FullName)))" }
  throw "failed: $bad"
}
