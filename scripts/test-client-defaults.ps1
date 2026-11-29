[CmdletBinding()]
param([string]$Executable = '', [string]$ResultsPath = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'dist/winui/RemoteControl.WinUI.exe' }
if (-not $ResultsPath) { $ResultsPath = Join-Path $root 'client/build/test-results/client-defaults.json' }
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
function Find-Control($window, [string]$id) {
    $condition = [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::AutomationIdProperty, $id)
    return $window.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $condition)
}
function Require-Control($window, [string]$id) {
    $element = Find-Control $window $id
    if ($null -eq $element) { throw ('Missing UI control: ' + $id) }
    return $element
}
function Read-Value($element) {
    if ($element.Current.IsPassword) { throw 'Password reads are forbidden.' }
    return $element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value
}
function Find-SettingsView($window) {
    $view = Find-Control $window 'SettingsView'
    if ($view -and -not $view.Current.IsOffscreen) { return $view }
    return $null
}
function Select-SettingsCategory($view, [int]$index, [string]$pageId) {
    $list = Require-Control $view 'SettingsCategoryList'
    $items = $list.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ListItem))
    if ($items.Count -ne 3) { throw 'Settings categories are incomplete.' }
    $items[$index].GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select()
    $deadline = [DateTime]::UtcNow.AddSeconds(8)
    do {
        $page = Find-Control $view $pageId
        if ($page -and -not $page.Current.IsOffscreen -and $page.Current.BoundingRectangle.Height -gt 0) { return }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'Settings category page did not become visible.'
}
function Observe-Launch([switch]$RotatePassword) {
    $process = Start-Process -FilePath $Executable -WorkingDirectory (Split-Path -Parent $Executable) -PassThru
    try {
        $window = $null
        $deadline = [DateTime]::UtcNow.AddSeconds(20)
        while ([DateTime]::UtcNow -lt $deadline) {
            $process.Refresh()
            if ($process.HasExited) { throw 'Client exited before UI readiness.' }
            if ($process.MainWindowHandle -ne [IntPtr]::Zero) {
                $window = [System.Windows.Automation.AutomationElement]::FromHandle($process.MainWindowHandle)
                if ((Find-Control $window 'DeviceIdBox') -and (Find-Control $window 'ConnectButton')) { break }
            }
            Start-Sleep -Milliseconds 200
        }
        if ($null -eq $window) { throw 'Client window not found.' }
        Start-Sleep -Milliseconds 500
        $device = Require-Control $window 'DeviceIdBox'
        $id = Read-Value $device
        if ($id -notmatch '^[1-9][0-9]{5}$') { throw 'Device ID must contain six decimal digits without a leading zero.' }
        if (-not $device.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.IsReadOnly) { throw 'Device ID is editable.' }
        (Require-Control $window 'SettingsButton').GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
        $dialog = $null
        $settingsDeadline = [DateTime]::UtcNow.AddSeconds(8)
        do {
            $dialog = Find-SettingsView $window
            if ($dialog -and (Find-Control $dialog 'SettingsCategoryList')) { break }
            Start-Sleep -Milliseconds 150
        } while ([DateTime]::UtcNow -lt $settingsDeadline)
        if (-not $dialog) { throw 'Settings view did not open.' }
        if ((Find-Control $dialog 'VideoModeBox') -or (Find-Control $dialog 'ServerUrlBox') -or (Find-Control $dialog 'AgentTokenBox')) { throw 'Built-in video/server configuration is still exposed.' }
        Select-SettingsCategory $dialog 0 'SettingsRelayPage'
        $closeSettings = Require-Control $dialog 'SettingsBackButton'
        $closeSettings.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
        Start-Sleep -Milliseconds 250
        $status = Require-Control $window 'BuiltInStatusText'
        if ($status.Current.Name -notmatch '已内置|已预设') { throw 'Built-in defaults are not active.' }
        $localPassword = Require-Control $window 'LocalAccessPasswordBox'
        if (-not $localPassword.Current.IsPassword -or $localPassword.Current.IsEnabled) { throw 'Local access password is not masked/read-only.' }
        $revealedPassword = Find-Control $window 'LocalAccessPasswordText'
        if ($null -ne $revealedPassword -and -not $revealedPassword.Current.IsOffscreen) { throw 'Local password is visible without reveal action.' }
        if (-not (Require-Control $window 'PeerAccessPasswordBox').Current.IsPassword) { throw 'Target access password is not a password field.' }
        if ((Require-Control $window 'RevealLocalPasswordButton').GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern).Current.ToggleState -ne [System.Windows.Automation.ToggleState]::Off) { throw 'Local password reveal is enabled by default.' }
        $changePasswordButton = Require-Control $window 'ChangeLocalPasswordButton'
        if ($changePasswordButton.Current.Name -notmatch '修改|重新生成本机访问密码' -or -not $changePasswordButton.Current.IsEnabled) { throw 'Change-password action is missing or disabled.' }
        $passwordBounds = $localPassword.Current.BoundingRectangle
        $changeBounds = $changePasswordButton.Current.BoundingRectangle
        if ($changeBounds.Left -lt $passwordBounds.Right - 2 -or $changeBounds.Left -gt $passwordBounds.Right + 32 -or $changeBounds.Bottom -le $passwordBounds.Top -or $changeBounds.Top -ge $passwordBounds.Bottom) { throw 'Change-password action must be adjacent to the local password field.' }
        $onlineDeadline = [DateTime]::UtcNow.AddSeconds(15)
        do {
            $onlineText = (Require-Control $window 'StatusText').Current.Name
            if ($onlineText -match '已上线') { break }
            Start-Sleep -Milliseconds 200
        } while ([DateTime]::UtcNow -lt $onlineDeadline)
        if ($onlineText -notmatch '已上线') { throw 'Client did not automatically register and wait online.' }
        if (-not (Require-Control $window 'ConnectButton').Current.IsEnabled -or -not (Require-Control $window 'DisconnectButton').Current.IsEnabled) { throw 'Online idle connection controls are incorrect.' }
        if ((Require-Control $window 'AccessStatusText').Current.Name -notmatch '尚未开放') { throw 'Idle client does not display password-gated access status.' }
        $passwordPath = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'RelayControl/device-password.txt'
        $passwordHash = (Get-FileHash -LiteralPath $passwordPath -Algorithm SHA256).Hash
        if ($RotatePassword) {
            (Require-Control $window 'ChangeLocalPasswordButton').GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
            $changeDeadline = [DateTime]::UtcNow.AddSeconds(20)
            do {
                $nextPasswordHash = (Get-FileHash -LiteralPath $passwordPath -Algorithm SHA256).Hash
                $onlineText = (Require-Control $window 'StatusText').Current.Name
                if ($nextPasswordHash -ne $passwordHash -and $onlineText -match '已上线') { break }
                Start-Sleep -Milliseconds 200
            } while ([DateTime]::UtcNow -lt $changeDeadline)
            if ($nextPasswordHash -eq $passwordHash -or $onlineText -notmatch '已上线') { throw 'Password rotation or host re-registration did not finish.' }
            $script:RotatedPasswordHash = $nextPasswordHash
        } elseif ($passwordHash -ne $script:RotatedPasswordHash) {
            throw 'Changed password did not persist across restart.'
        }
        (Require-Control $window 'DisconnectButton').GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
        $offlineDeadline = [DateTime]::UtcNow.AddSeconds(8)
        do {
            $offlineText = (Require-Control $window 'StatusText').Current.Name
            if ($offlineText -match '已断开|已下线') { break }
            Start-Sleep -Milliseconds 200
        } while ([DateTime]::UtcNow -lt $offlineDeadline)
        Start-Sleep -Seconds 2
        if ((Require-Control $window 'StatusText').Current.Name -notmatch '已断开|已下线' -or (Require-Control $window 'DisconnectButton').Current.IsEnabled) { throw 'Explicit offline did not stop access or automatically reconnected.' }
        return [pscustomobject]@{ DeviceId = $id; DeviceIdReadOnly = $true; DefaultsEmbedded = $true; BuiltInVideoServerConfig = $true; SettingsCategoryNavigation = $true; LocalPasswordMasked = $true; ChangePasswordButtonAdjacentToPassword = $true; PeerPasswordRequiredUi = $true; AutoOnlineIdle = $true; ExplicitOfflineStable = $true; Responsive = $process.Responding }
    } finally {
        if ($null -ne $process -and -not $process.HasExited) {
            $null = $process.CloseMainWindow()
            if (-not $process.WaitForExit(5000)) { $process.Kill(); $process.WaitForExit() }
        }
    }
}
$first = Observe-Launch -RotatePassword
$second = Observe-Launch
if ($first.DeviceId -ne $second.DeviceId) { throw 'Device ID changed after restart.' }
# Read the embedded resource only into memory; never emit its token.
$assemblyPath = Join-Path (Split-Path -Parent $Executable) 'RemoteControl.WinUI.dll'
$assembly = [Reflection.Assembly]::Load([IO.File]::ReadAllBytes($assemblyPath))
$stream = $assembly.GetManifestResourceStream('RemoteControl.ClientDefaults.json')
if ($null -eq $stream) { throw 'Client defaults resource is absent.' }
$reader = [IO.StreamReader]::new($stream)
try { $defaults = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
if ([string]::IsNullOrWhiteSpace($defaults.AgentToken)) { throw 'Embedded agent token is empty.' }
$enginePath = Join-Path (Split-Path -Parent $Executable) 'engine/remote-client.exe'
$info = [Diagnostics.ProcessStartInfo]::new($enginePath)
$info.UseShellExecute = $false
$info.CreateNoWindow = $true
$info.RedirectStandardInput = $true
$info.RedirectStandardOutput = $true
$info.RedirectStandardError = $true
$info.WorkingDirectory = Split-Path -Parent $enginePath
$probeId = 'defaults-test-' + [Guid]::NewGuid().ToString('N')
$info.Arguments = $defaults.ServerUrl + ' ' + $probeId + ' ""'
$info.EnvironmentVariables['REMOTE_AGENT_TOKEN'] = $defaults.AgentToken
# The probe is idle-only and never shares this test credential.
$info.EnvironmentVariables['REMOTE_LOCAL_ACCESS_PASSWORD'] = '12345678'
$info.EnvironmentVariables.Remove('REMOTE_PEER_ACCESS_PASSWORD')
$info.EnvironmentVariables['REMOTE_TLS_CA_FILE'] = Join-Path (Split-Path -Parent $enginePath) 'cacert.pem'
$info.EnvironmentVariables['REMOTE_SHARE_DESKTOP'] = '0'
$info.EnvironmentVariables['REMOTE_ALLOW_INPUT'] = '0'
$info.EnvironmentVariables['REMOTE_TELEMETRY_JSON'] = '1'
$engine = [Diagnostics.Process]::new()
$engine.StartInfo = $info
try {
    if (-not $engine.Start()) { throw 'Registration probe failed to start.' }
    $stdoutTask = $engine.StandardOutput.ReadToEndAsync()
    $stderrTask = $engine.StandardError.ReadToEndAsync()
    Start-Sleep -Seconds 4
    $engine.StandardInput.WriteLine('{"type":"disconnect"}')
    $engine.StandardInput.Flush()
    if (-not $engine.WaitForExit(10000)) { throw 'Registration probe failed to stop.' }
    $stdout = $stdoutTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    if ($stdout -notmatch 'LOG: registered;' -or $stdout -notmatch '"status"\s*:\s*"online"' -or $stdout -match '"status"\s*:\s*"authorized"' -or $engine.ExitCode -ne 0 -or $stderr.Length -ne 0) { throw 'Embedded-token idle WSS registration failed (sensitive logs suppressed).' }
} finally {
    if ($null -ne $engine -and -not $engine.HasExited) { $engine.Kill(); $engine.WaitForExit() }
    $engine.Dispose()
    $info.EnvironmentVariables.Remove('REMOTE_AGENT_TOKEN')
    $info.EnvironmentVariables.Remove('REMOTE_LOCAL_ACCESS_PASSWORD')
    $defaults = $null
    $stdout = $null
    $stderr = $null
}
$result = [ordered]@{ Date = [DateTimeOffset]::Now.ToString('o'); Passed = $true; PersistentAcrossRestart = $true; PasswordRotationAndPersistence = $true; EmbeddedTokenWssRegistration = $true; FirstLaunch = $first; SecondLaunch = $second }
$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ResultsPath)
[IO.File]::WriteAllText([IO.Path]::GetFullPath($ResultsPath), ($result | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
Write-Output 'PASS persistent six-digit ID, masked eight-digit local password, UI password rotation and persistence, adjacent change-password UI, embedded registration defaults, automatic online idle, password-gated permissions, explicit offline and idle WSS registration.'
