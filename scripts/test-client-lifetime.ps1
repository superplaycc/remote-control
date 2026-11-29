[CmdletBinding()]
param([string]$Executable = '', [string]$ResultsPath = '')
# This test reads only status/error text. It never reads identity, passwords,
# registration tokens, logs, or modifies the persistent device credentials.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'dist/winui/RemoteControl.WinUI.exe' }
if (-not $ResultsPath) { $ResultsPath = Join-Path $root 'client/build/test-results/client-lifetime.json' }
$Executable = [IO.Path]::GetFullPath($Executable)
if (-not (Test-Path -LiteralPath $Executable -PathType Leaf)) { throw 'Client executable is missing.' }
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

function Check([bool]$Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
function Until([scriptblock]$Test, [string]$Message, [int]$Seconds = 15) {
    $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
    do {
        $value = & $Test
        if ($value) { return $value }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw $Message
}
function Find-Control($Window, [string]$Id) {
    $Window.FindFirst([System.Windows.Automation.TreeScope]::Descendants,
        [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::AutomationIdProperty, $Id))
}
function Read-Status($Window, [string]$Id) {
    if ($Id -notin @('StatusText', 'ErrorText')) { throw 'Only public status/error controls may be read.' }
    $control = Find-Control $Window $Id
    if ($control) { return $control.Current.Name }
    return ''
}
function Start-OwnedClient {
    $p = Start-Process -FilePath $Executable -WorkingDirectory (Split-Path -Parent $Executable) -PassThru
    $script:owned.Add($p)
    return $p
}
function Wait-Online($Process) {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $window = Until {
        $Process.Refresh()
        if ($Process.HasExited) { throw 'Owned client exited before UI readiness.' }
        if ($Process.MainWindowHandle -ne [IntPtr]::Zero) {
            $w = [System.Windows.Automation.AutomationElement]::FromHandle($Process.MainWindowHandle)
            if (Find-Control $w 'StatusText') { return $w }
        }
    } 'Owned client window did not become ready.' 15
    $remaining = [Math]::Max(1, 15 - [int][Math]::Floor($watch.Elapsed.TotalSeconds))
    $null = Until {
        $Process.Refresh()
        if ($Process.HasExited) { throw 'Owned client exited while waiting for registration.' }
        (Read-Status $window 'StatusText') -match '已上线'
    } 'Client did not register to the embedded public server within 15 seconds.' $remaining
    return [pscustomobject]@{ Window = $window; Seconds = [Math]::Round($watch.Elapsed.TotalSeconds, 3) }
}
function Engine-Children([int]$Parent) {
    @(Get-CimInstance Win32_Process -Filter ("ParentProcessId = " + $Parent) | Where-Object { $_.Name -eq 'remote-client.exe' })
}
function Remember-Engines($Process) {
    $children = @(Engine-Children $Process.Id)
    Check ($children.Count -gt 0) 'Online UI has no owned engine process.'
    foreach ($child in $children) {
        $script:engines.Add([pscustomobject]@{ Id = [int]$child.ProcessId; Created = $child.CreationDate })
    }
    return $children
}
function Engine-IsAlive($Entry) {
    $p = Get-CimInstance Win32_Process -Filter ("ProcessId = " + $Entry.Id)
    return ($null -ne $p -and $p.CreationDate -eq $Entry.Created -and $p.Name -eq 'remote-client.exe')
}
function Wait-EnginesExit($Children) {
    $entries = @($Children | ForEach-Object { [pscustomobject]@{ Id = [int]$_.ProcessId; Created = $_.CreationDate } })
    $null = Until {
        @($entries | Where-Object { Engine-IsAlive $_ }).Count -eq 0
    } 'Owned engine survived the UI exit and may retain its device registration.' 8
}

$owned = [Collections.Generic.List[Diagnostics.Process]]::new()
$engines = [Collections.Generic.List[object]]::new()
$checks = [ordered]@{}
$timer = [Diagnostics.Stopwatch]::StartNew()
$failure = $null
$blocked = $false
try {
    # Every client extraction shares one user identity; do not close any
    # existing client copy or steal its session to make this test pass.
    if (@(Get-Process -Name 'RemoteControl.WinUI' -ErrorAction SilentlyContinue).Count -gt 0) {
        $blocked = $true
        throw 'Another client UI is already running; close it before the lifetime test. No existing processes were changed.'
    }
    $first = Start-OwnedClient
    $online = Wait-Online $first
    $checks.public_auto_online = $true
    $checks.initial_online_seconds = $online.Seconds
    $firstEngines = @(Remember-Engines $first)

    $second = Start-OwnedClient
    Check ($second.WaitForExit(5000)) 'Duplicate client did not exit within five seconds.'
    Check ($second.ExitCode -eq 0) 'Duplicate client did not exit cleanly.'
    $first.Refresh()
    Check (-not $first.HasExited) 'Duplicate launch terminated the original UI.'
    Check ((Read-Status $online.Window 'StatusText') -match '已上线') 'Original UI lost its online state after duplicate launch.'
    Check (@(Engine-Children $first.Id).Count -eq $firstEngines.Count) 'Duplicate launch changed the original engine count.'
    $checks.single_instance_duplicate_exit = $true
    $checks.original_stays_online = $true

    Check ($first.CloseMainWindow()) 'Could not request a normal close of the owned UI.'
    Check ($first.WaitForExit(8000)) 'Normal UI close did not finish.'
    Wait-EnginesExit $firstEngines
    $checks.normal_close_reaps_engine = $true

    $next = Start-OwnedClient
    $nextOnline = Wait-Online $next
    $checks.restart_after_normal_close = $true
    $nextEngines = @(Remember-Engines $next)
    # Force only the UI itself, not its process tree: the product lifetime
    # job/stdin EOF implementation must reap the child, not the test runner.
    $next.Kill()
    Check ($next.WaitForExit(8000)) 'Forced UI termination did not finish.'
    Wait-EnginesExit $nextEngines
    $checks.forced_close_reaps_engine = $true

    $last = Start-OwnedClient
    $lastOnline = Wait-Online $last
    $null = Remember-Engines $last
    $checks.restart_after_forced_close = $true
} catch {
    $failure = $_.Exception.Message
} finally {
    foreach ($p in $owned) {
        try {
            $p.Refresh()
            if (-not $p.HasExited) {
                $null = $p.CloseMainWindow()
                if (-not $p.WaitForExit(8000)) { $p.Kill(); $null = $p.WaitForExit(8000) }
            }
        } catch { if (-not $failure) { $failure = 'Owned UI cleanup failed.' } }
    }
    try {
        $null = Until { @($engines | Where-Object { Engine-IsAlive $_ }).Count -eq 0 } 'Owned engine survived final cleanup.' 8
    } catch { if (-not $failure) { $failure = 'Owned engine survived final cleanup.' } }
    foreach ($entry in $engines) {
        if (Engine-IsAlive $entry) {
            if (-not $failure) { $failure = 'Owned engine survived final cleanup.' }
            Stop-Process -Id $entry.Id -Force -ErrorAction SilentlyContinue
        }
    }
    $result = [ordered]@{
        passed = ($null -eq $failure); blocked = $blocked; failure = $failure
        duration_seconds = [Math]::Round($timer.Elapsed.TotalSeconds, 3); checks = $checks
    }
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent ([IO.Path]::GetFullPath($ResultsPath))) -Force
    $result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ResultsPath -Encoding UTF8
    $result | ConvertTo-Json -Depth 8
    foreach ($p in $owned) { $p.Dispose() }
}
if ($failure) { throw $failure }
