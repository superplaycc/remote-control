[CmdletBinding()]
param([string]$Executable = '', [int]$TimeoutSeconds = 20, [string]$ResultsDirectory = '', [string]$ScreenshotDirectory = '')
# Window-local navigation checks; never reads password, token or log values.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'dist/winui/RemoteControl.WinUI.exe' }
if (-not $ResultsDirectory) { $ResultsDirectory = Join-Path $root 'client/build/test-results' }
$Executable = [IO.Path]::GetFullPath($Executable)
if (-not (Test-Path -LiteralPath $Executable -PathType Leaf)) { throw 'Client executable is missing.' }
$null = New-Item -ItemType Directory -Path $ResultsDirectory -Force
$run = 'settings-navigation-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [Guid]::NewGuid().ToString('N').Substring(0,6)
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
if (-not ('RelaySettingsNavigation.Native' -as [type])) { Add-Type @"
using System;using System.Collections.Generic;using System.Runtime.InteropServices;
namespace RelaySettingsNavigation { public static class Native {
 public delegate bool EnumProc(IntPtr h,IntPtr p);
 [DllImport("user32.dll")]static extern bool EnumWindows(EnumProc fn,IntPtr p);
 [DllImport("user32.dll")]static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
 [DllImport("user32.dll")]static extern bool IsWindowVisible(IntPtr h);
 [DllImport("user32.dll")]public static extern bool PostMessage(IntPtr h,uint msg,IntPtr w,IntPtr l);
 [DllImport("user32.dll")]public static extern bool SetForegroundWindow(IntPtr h);
 [DllImport("user32.dll")]public static extern uint GetDpiForWindow(IntPtr h);
 [DllImport("user32.dll")]public static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int width,int height,uint flags);
 public static IntPtr[] Windows(int processId) {var a=new List<IntPtr>();EnumWindows((h,p)=>{uint pid;GetWindowThreadProcessId(h,out pid);if(pid==processId&&IsWindowVisible(h))a.Add(h);return true;},IntPtr.Zero);return a.ToArray();}
}}
"@ }
function Check([bool]$condition, [string]$message) { if (-not $condition) { throw $message } }
function Until([scriptblock]$test, [string]$failure) {
 $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
 do { $value = & $test; if ($value) { return $value }; Start-Sleep -Milliseconds 120 } while ([DateTime]::UtcNow -lt $deadline)
 throw $failure
}
function FindId($scope, [string]$id) { $scope.FindFirst([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::AutomationIdProperty,$id)) }
function FindName($scope, [string]$name) { $scope.FindFirst([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,$name)) }
function Visible($element) { if (-not $element) { return $false }; try { $r=$element.Current.BoundingRectangle; return (-not $element.Current.IsOffscreen -and $r.Width -gt 0 -and $r.Height -gt 0) } catch { return $false } }
function InvokeElement($element) { Check ($null -ne $element) 'Expected button is absent.'; $element.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke() }
function Category($settings,[int]$index) {
 $list=FindId $settings 'SettingsCategoryList'; Check ($null -ne $list) 'Settings category navigation is absent.'
 $items=$list.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,[System.Windows.Automation.ControlType]::ListItem))
 Check ($items.Count -eq 3) 'Settings category count is not three.'
 $items[$index].GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select()
 Start-Sleep -Milliseconds 150
 $ids=@('SettingsRelayPage','SettingsDiagnosticsPage','SettingsLogsPage')
 $page=Until { $p=FindId $settings $ids[$index];if(Visible $p){return $p} } 'Settings category page did not appear.'
 foreach($other in 0..2){if($other -ne $index){Check (-not(Visible (FindId $settings $ids[$other]))) 'Settings category pages overlap.'}}
 $page
}
function Fits($settings,$page,[string[]]$ids) {
 $r=$page.Current.BoundingRectangle; $outer=$settings.Current.BoundingRectangle
 Check ($r.Top -ge $outer.Top-2 -and $r.Bottom -le $outer.Bottom+2) 'Settings page exceeds the viewport.'
 foreach($id in $ids){
  $el=FindId $settings $id;Check (Visible $el) ('Settings control is not visible: '+$id)
  $b=$el.Current.BoundingRectangle
  Check ($b.Top -ge $r.Top-2 -and $b.Bottom -le $r.Bottom+2 -and $b.Left -ge $r.Left-2 -and $b.Right -le $r.Right+2) ('Settings control is clipped: '+$id)
 }
 foreach($scope in @($settings,$page,(FindId $settings 'SettingsScrollViewer'))){
  if($scope){$pattern=$null;if($scope.TryGetCurrentPattern([System.Windows.Automation.ScrollPattern]::Pattern,[ref]$pattern)){Check (-not $pattern.Current.VerticallyScrollable) 'Settings whole-page vertical scrolling is still required.'}}
 }
}
function Value($element) { Check ($null -ne $element -and -not $element.Current.IsPassword) 'Expected non-secret field is absent.'; $element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value }
function Screenshot($window,[string]$name) {
 if (-not $ScreenshotDirectory) { return }
 $null=New-Item -ItemType Directory -Force -Path $ScreenshotDirectory
 Add-Type -AssemblyName System.Drawing
 $null=[RelaySettingsNavigation.Native]::SetForegroundWindow([IntPtr]$window.Current.NativeWindowHandle); Start-Sleep -Milliseconds 350
 $r=$window.Current.BoundingRectangle; $b=New-Object Drawing.Bitmap ([int]$r.Width),([int]$r.Height); $g=[Drawing.Graphics]::FromImage($b)
 try { $g.CopyFromScreen([int]$r.Left,[int]$r.Top,0,0,$b.Size); $b.Save((Join-Path $ScreenshotDirectory $name)) } finally { $g.Dispose(); $b.Dispose() }
}
$timer=[Diagnostics.Stopwatch]::StartNew(); $checks=[ordered]@{}; $failure=$null; $failureType=$null
$ui=$null; $owned=$false; $main=$null; $settings=$null
try {
 $existing=@(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -eq $Executable })
 if ($existing.Count) { $ui=Get-Process -Id $existing[0].ProcessId }
 else { $ui=Start-Process -FilePath $Executable -WorkingDirectory (Split-Path -Parent $Executable) -PassThru; $owned=$true }
 $main=Until {
  if ($ui.HasExited) { throw 'Client exited before UI readiness.' }
  foreach ($h in [RelaySettingsNavigation.Native]::Windows($ui.Id)) { $w=[System.Windows.Automation.AutomationElement]::FromHandle($h); if (FindId $w 'SettingsButton') { return $w } }
 } 'Main client window unavailable.'
 $handle=$main.Current.NativeWindowHandle; $windowCount=@([RelaySettingsNavigation.Native]::Windows($ui.Id)).Count
 Check (-not (Visible (FindId $main 'SettingsView'))) 'Settings is visible on the default home page.'
 foreach($id in @('SettingsCategoryList','SettingsVideoPage','SettingsLogsPage')) { Check (-not (Visible (FindId $main $id))) 'A settings group is visible on the default home page.' }
 Check (-not (Visible (FindName $main '网络诊断'))) 'Network diagnostics are visible on the default home page.'
 $checks.initial_settings_hidden=$true
 $button=FindId $main 'SettingsButton'; $heading=FindName $main '远程控制'
 Check ((Visible $button) -and (Visible $heading)) 'Main title or settings button is not visible.'
 $b=$button.Current.BoundingRectangle; $t=$heading.Current.BoundingRectangle
 Check ($b.Left -ge $t.Right -and [Math]::Abs(($b.Top+$b.Height/2)-($t.Top+$t.Height/2)) -le [Math]::Max(8,$t.Height/2)) 'Settings button is not on the title row right side.'
 $checks.settings_button_right_of_title=$true
 $peer=FindId $main 'PeerIdBox'; $peerBefore=Value $peer
 if ($owned) { $peer.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue('765432'); $peerBefore='765432' }
 Screenshot $main 'navigation-home.png'
 InvokeElement $button
 $settings=Until { $v=FindId $main 'SettingsView'; if ((Visible $v) -and (Visible (FindId $v 'SettingsBackButton'))) { return $v } } 'In-window settings view did not appear.'
 Check ($main.Current.NativeWindowHandle -eq $handle -and @([RelaySettingsNavigation.Native]::Windows($ui.Id)).Count -eq $windowCount) 'Settings created a new native window.'
 Check ($null -eq (FindId $main 'SettingsDialog')) 'A legacy settings dialog is still present.'
 Check (-not (Visible (FindId $main 'ConnectButton')) -and -not (Visible (FindId $main 'SettingsButton'))) 'Home and settings views are visible at once.'
 $modal=$main.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,[System.Windows.Automation.ControlType]::Window))
 Check ($modal.Count -eq 0) 'A modal settings window is exposed.'
 $checks.same_window_no_popup=$true; $checks.views_mutually_exclusive=$true
 $checks.three_settings_categories=$true
 foreach($id in @('SettingsVideoPage','SettingsConnectionPage','VideoModeBox','EncoderModeBox','ShareDesktopBox','AllowInputBox','ServerUrlBox','AgentTokenBox')){
  Check ($null -eq (FindId $settings $id)) ('Built-in configuration remains exposed: '+$id)
 }
 $controls=@(
  @('StunServersBox','TurnServersBox','TurnUserBox','TurnPasswordBox'),
  @('PathValue','RttValue','BytesValue','CandidateValue','PolicyValue','MediaValue'),
  @('LogBox','ClearLogButton')
 )
 $originalBounds=$main.Current.BoundingRectangle
 $scale=[RelaySettingsNavigation.Native]::GetDpiForWindow([IntPtr]$handle)/96.0
 $testedSizes=@()
 foreach($size in @(@(800,500),@(720,450))){
  if($owned){
   $null=[RelaySettingsNavigation.Native]::SetWindowPos([IntPtr]$handle,[IntPtr]::Zero,0,0,[int]($size[0]*$scale),[int]($size[1]*$scale),0x0016)
   Start-Sleep -Milliseconds 250
  }
  foreach($index in 0..2){
   $page=Category $settings $index
   Fits $settings $page $controls[$index]
   if($ScreenshotDirectory){Screenshot $main ('settings-'+$size[0]+'x'+$size[1]+'-'+$index+'.png')}
  }
  $testedSizes+=($size[0].ToString()+'x'+$size[1])
 }
 if($owned){$null=[RelaySettingsNavigation.Native]::SetWindowPos([IntPtr]$handle,[IntPtr]::Zero,0,0,[int]$originalBounds.Width,[int]$originalBounds.Height,0x0016);Start-Sleep -Milliseconds 200}
 $checks.no_whole_page_vertical_scroll=$true; $checks.layout_sizes=$testedSizes
 $checks.built_in_video_and_server_settings=$true
 $checks.network_statistics_controls=$true; $checks.log_controls=$true
 $null=Category $settings 2
 Screenshot $main 'navigation-settings.png'
 InvokeElement (FindId $settings 'SettingsBackButton')
 $null=Until { (Visible (FindId $main 'SettingsButton')) -and (Visible (FindId $main 'ConnectButton')) } 'Home view did not return.'
 Check (-not (Visible (FindId $main 'SettingsView'))) 'Settings remains visible after return.'
 Check ((Value (FindId $main 'PeerIdBox')) -eq $peerBefore) 'Home input was reset during navigation.'
 $checks.back_returns_home=$true; $checks.home_input_preserved=$true
 InvokeElement (FindId $main 'SettingsButton')
 $settings=Until { $v=FindId $main 'SettingsView'; if(Visible $v){return $v} } 'Settings could not be reopened.'
 $list=FindId $settings 'SettingsCategoryList'
 $selection=$list.GetCurrentPattern([System.Windows.Automation.SelectionPattern]::Pattern).Current.GetSelection()
 Check ($selection.Count -eq 1 -and (Visible (FindId $settings 'SettingsLogsPage'))) 'Settings category selection state was reset.'
 $null=Category $settings 2
 $checks.settings_state_preserved=$true
 $null=Category $settings 0
 InvokeElement (FindId $settings 'SettingsBackButton')
 $null=Until { Visible (FindId $main 'SettingsButton') } 'Final return to home failed.'
 Check ($main.Current.NativeWindowHandle -eq $handle -and @([RelaySettingsNavigation.Native]::Windows($ui.Id)).Count -eq $windowCount) 'Navigation changed the native window count.'
} catch {
 $failure='In-window settings navigation check failed.'; $failureType=$_.Exception.GetType().FullName
 if ($_.Exception.Message -match '^(Client exited|Main client|Settings |A settings|Network |Main title|In-window|A legacy|Home |A modal|Connection |Log |Expected |Final |Navigation )') { $failure=$_.Exception.Message }
} finally {
 if ($main) { try { $back=FindId $main 'SettingsBackButton'; if(Visible $back){InvokeElement $back} } catch {} }
 if ($owned -and $ui -and -not $ui.HasExited) {
  foreach($h in [RelaySettingsNavigation.Native]::Windows($ui.Id)) { $null=[RelaySettingsNavigation.Native]::PostMessage($h,0x0010,[IntPtr]::Zero,[IntPtr]::Zero) }
  if(-not $ui.WaitForExit(8000)){$ui.Kill();$ui.WaitForExit()}
 }
}
$summary=[ordered]@{passed=(-not [bool]$failure);failure=$failure;exception_type=$failureType;duration_seconds=[Math]::Round($timer.Elapsed.TotalSeconds,2);checks=$checks;reused_running_client=(-not $owned);read_sensitive_values=$false}
$summaryPath=Join-Path $ResultsDirectory ($run+'-summary.json'); $summary|ConvertTo-Json -Depth 5|Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Output ('Evidence: '+$summaryPath)
if($failure){throw $failure}
Write-Output 'PASS compact settings categories at 800x500/720x450, no whole-page scrolling, single-window navigation and retained state.'
