[CmdletBinding()]
param([string]$Executable = '', [string]$ResultsPath = '')
# Real pointer input against a test-owned window. Never reads secrets or changes identity.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'dist/winui/RemoteControl.WinUI.exe' }
if (-not $ResultsPath) { $ResultsPath = Join-Path $root 'client/build/test-results/window-chrome.json' }
$Executable = [IO.Path]::GetFullPath($Executable)
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
if (-not ('RelayWindowChromeTest.Native' -as [type])) { Add-Type @'
using System;using System.Runtime.InteropServices;
namespace RelayWindowChromeTest { public static class Native {
 [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left,Top,Right,Bottom; }
 [StructLayout(LayoutKind.Sequential)] public struct Point { public int X,Y; }
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h,out Rect r);
 [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int w,int height,uint flags);
 [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
 [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
 [DllImport("user32.dll")] public static extern bool SetCursorPos(int x,int y);
 [DllImport("user32.dll")] public static extern bool GetCursorPos(out Point p);
 [DllImport("user32.dll")] public static extern void mouse_event(uint flags,uint dx,uint dy,uint data,UIntPtr extra);
 [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
 [DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr h,int command);
 [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
}}
'@ }
function Check([bool]$condition,[string]$message) { if(-not $condition){throw $message} }
function Until([scriptblock]$test,[string]$failure,[int]$seconds=15) {
 $deadline=[DateTime]::UtcNow.AddSeconds($seconds)
 do { $value=& $test; if($value){return $value}; Start-Sleep -Milliseconds 100 } while([DateTime]::UtcNow -lt $deadline)
 throw $failure
}
function Find($id) { $script:window.FindFirst([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::AutomationIdProperty,$id)) }
function Rect { $r=[RelayWindowChromeTest.Native+Rect]::new();Check ([RelayWindowChromeTest.Native]::GetWindowRect($script:hwnd,[ref]$r)) 'Window rectangle unavailable.'; $r }
function Foreground {
 $null=[RelayWindowChromeTest.Native]::SetForegroundWindow($script:hwnd)
 $null=Until { [RelayWindowChromeTest.Native]::GetForegroundWindow() -eq $script:hwnd } 'Test-owned window could not become foreground.' 3
}
function Click($control) {
 Check ($null -ne $control -and -not $control.Current.IsOffscreen) 'Expected clickable control unavailable.'
 Foreground; $b=$control.Current.BoundingRectangle
 $null=[RelayWindowChromeTest.Native]::SetCursorPos([int]($b.Left+$b.Width/2),[int]($b.Top+$b.Height/2))
 [RelayWindowChromeTest.Native]::mouse_event(2,0,0,0,[UIntPtr]::Zero);Start-Sleep -Milliseconds 80
 [RelayWindowChromeTest.Native]::mouse_event(4,0,0,0,[UIntPtr]::Zero);Start-Sleep -Milliseconds 200
}
function Drag([string]$name,[double]$offsetDip,[switch]$Status) {
 # Keep the owned window away from screen edges / snap zones.
 $null=[RelayWindowChromeTest.Native]::SetWindowPos($script:hwnd,[IntPtr]::Zero,180,140,0,0,0x0015)
 Foreground;Start-Sleep -Milliseconds 150
 $before=Rect; $scale=[RelayWindowChromeTest.Native]::GetDpiForWindow($script:hwnd)/96.0
 $x=[int]($before.Left+$offsetDip*$scale);$y=[int]($before.Top+20*$scale)
 if($Status){$b=(Find 'StatusText').Current.BoundingRectangle;$x=[int]($b.Left+$b.Width/2);$y=[int]($b.Top+$b.Height/2)}
 $null=[RelayWindowChromeTest.Native]::SetCursorPos($x,$y);Start-Sleep -Milliseconds 80
 [RelayWindowChromeTest.Native]::mouse_event(2,0,0,0,[UIntPtr]::Zero)
 try {
  Start-Sleep -Milliseconds 120
  foreach($step in 1..12){$null=[RelayWindowChromeTest.Native]::SetCursorPos(($x+$step*6),($y+$step*3));Start-Sleep -Milliseconds 25}
 } finally { [RelayWindowChromeTest.Native]::mouse_event(4,0,0,0,[UIntPtr]::Zero) }
 Start-Sleep -Milliseconds 200;$after=Rect
 $dx=$after.Left-$before.Left;$dy=$after.Top-$before.Top
 $script:drags.Add([pscustomobject]@{region=$name;before=@{x=$before.Left;y=$before.Top};after=@{x=$after.Left;y=$after.Top};delta_x=$dx;delta_y=$dy})
 Check ([Math]::Abs($dx-72)-le 4 -and [Math]::Abs($dy-36)-le 4) ('Real pointer drag did not move the window correctly: '+$name)
}
$timer=[Diagnostics.Stopwatch]::StartNew();$checks=[ordered]@{};$drags=[Collections.Generic.List[object]]::new();$failure=$null;$blocked=$false;$ui=$null;$window=$null;$hwnd=[IntPtr]::Zero;$engines=@()
$cursor=[RelayWindowChromeTest.Native+Point]::new();$null=[RelayWindowChromeTest.Native]::GetCursorPos([ref]$cursor)
try {
 if(@(Get-Process -Name 'RemoteControl.WinUI' -ErrorAction SilentlyContinue).Count){$blocked=$true;throw 'Another client is running; no existing process was changed.'}
 $ui=Start-Process -FilePath $Executable -WorkingDirectory (Split-Path -Parent $Executable) -PassThru
 $window=Until { $ui.Refresh();if($ui.HasExited){throw 'Owned client exited before UI readiness.'};if($ui.MainWindowHandle -ne [IntPtr]::Zero){$w=[System.Windows.Automation.AutomationElement]::FromHandle($ui.MainWindowHandle);if($w.FindFirst([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::AutomationIdProperty,'SettingsButton'))){return $w}} } 'Owned client UI unavailable.'
 $hwnd=[IntPtr]$window.Current.NativeWindowHandle;$r=Rect;$scale=[RelayWindowChromeTest.Native]::GetDpiForWindow($hwnd)/96.0
 $checks.initial_width=$r.Right-$r.Left;$checks.initial_height=$r.Bottom-$r.Top
 Check ([Math]::Abs(($r.Right-$r.Left)/$scale-800)-le 2 -and [Math]::Abs(($r.Bottom-$r.Top)/$scale-500)-le 2) 'Default main window is not 800x500 DIPs.'
 Check ([Math]::Abs(($r.Right-$r.Left)/[double]($r.Bottom-$r.Top)-1.6)-lt .01) 'Default main window is not 16:10.'
 $checks.default_ratio_16_10=$true
 $engines=@(Get-CimInstance Win32_Process -Filter ('ParentProcessId='+$ui.Id) | Where-Object {$_.Name -eq 'remote-client.exe'} | ForEach-Object {[pscustomobject]@{id=$_.ProcessId;created=$_.CreationDate}})
 Drag 'home_left_blank' 150;Drag 'home_center' 390;Drag 'home_status' 0 -Status
 $checks.home_real_pointer_drag=$true
 Click (Find 'MinimizeMainButton')
 $null=Until { [RelayWindowChromeTest.Native]::IsIconic($hwnd) } 'Custom minimize button did not minimize.' 3
 $null=[RelayWindowChromeTest.Native]::ShowWindowAsync($hwnd,9)
 $null=Until { -not [RelayWindowChromeTest.Native]::IsIconic($hwnd) } 'Restore failed.' 3
 $checks.minimize_restore=$true
 Click (Find 'SettingsButton');$null=Until { $v=Find 'SettingsBackButton';$v -and -not $v.Current.IsOffscreen } 'Settings view did not appear.' 3
 Drag 'settings_center' 390;$checks.settings_real_pointer_drag=$true
 Click (Find 'SettingsBackButton');$checks.back_button_works=$true
 Click (Find 'CloseMainButton');Check ($ui.WaitForExit(8000)) 'Custom close button did not close.';$checks.custom_close=$true
 $null=Until { @($engines | Where-Object {$e=$_;$p=Get-CimInstance Win32_Process -Filter ('ProcessId='+$e.id);$p -and $p.CreationDate -eq $e.created}).Count -eq 0 } 'Owned engine survived client close.' 5
 $checks.engine_cleanup=$true
} catch { $failure=$_.Exception.Message } finally {
 [RelayWindowChromeTest.Native]::mouse_event(4,0,0,0,[UIntPtr]::Zero)
 $null=[RelayWindowChromeTest.Native]::SetCursorPos($cursor.X,$cursor.Y)
 if($ui -and -not $ui.HasExited){$null=$ui.CloseMainWindow();if(-not $ui.WaitForExit(8000)){$ui.Kill();$ui.WaitForExit()}}
}
$summary=[ordered]@{passed=(-not [bool]$failure);blocked=$blocked;failure=$failure;duration_seconds=[Math]::Round($timer.Elapsed.TotalSeconds,3);checks=$checks;drags=@($drags.ToArray());actual_pointer_input=$true}
$null=New-Item -ItemType Directory -Path (Split-Path -Parent $ResultsPath) -Force
$summary|ConvertTo-Json -Depth 8|Set-Content -LiteralPath $ResultsPath -Encoding UTF8
Write-Output ('Evidence: '+$ResultsPath)
if($failure){throw $failure}
Write-Output 'PASS 16:10 geometry, real pointer title drags on home/settings, caption buttons and engine cleanup.'
