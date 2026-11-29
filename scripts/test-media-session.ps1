[CmdletBinding()]
param(
    [int]$TimeoutSeconds = 20,
    [int]$MinimumFrames = 10,
    [ValidateRange(16, 7680)][int]$Width = 640,
    [ValidateRange(16, 4320)][int]$Height = 360,
    [ValidateRange(1, 240)][int]$Fps = 30,
    [ValidateSet('auto', 'software', 'hardware')][string]$EncoderMode = 'auto',
    [ValidateRange(2.5, 300)][double]$MinimumSessionSeconds = 2.5,
    [ValidateRange(100000, 100000000)][int]$BitrateBps = 2000000,
    [switch]$UnexpectedServerClose,
    [string]$ResultsDirectory = '',
    [string]$ServerExecutable = ''
)

# Windows PowerShell 5.1-compatible local WebRTC media integration test.
# It launches an explicitly visible-session host capture and a viewer, but sends
# no keyboard, mouse, or wheel actions. Tokens exist only in child environments.
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$enginePath = Join-Path $projectRoot 'client\build\Release\remote-client.exe'
$serverPath = Join-Path $projectRoot 'target\release\relay-control.exe'
if ($ServerExecutable) { $serverPath = (Resolve-Path -LiteralPath $ServerExecutable).Path }
if (-not (Test-Path -LiteralPath $enginePath)) { throw "Build the C++ engine first: $enginePath" }
if (-not (Test-Path -LiteralPath $serverPath)) { throw "Build the Rust server first: $serverPath" }
if ($TimeoutSeconds -lt 5 -or $MinimumFrames -lt 1) { throw 'Use TimeoutSeconds >= 5 and MinimumFrames >= 1.' }
if ($MinimumSessionSeconds -gt $TimeoutSeconds) { throw 'MinimumSessionSeconds must not exceed TimeoutSeconds.' }
if ($Width % 2 -ne 0 -or $Height % 2 -ne 0) { throw 'Use even Width and Height for NV12/H.264.' }
if (-not $ResultsDirectory) { $ResultsDirectory = Join-Path $projectRoot 'client\build\test-results' }
$null = New-Item -ItemType Directory -Force -Path $ResultsDirectory
$ResultsDirectory = (Resolve-Path -LiteralPath $ResultsDirectory).Path
$runName = 'media-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 6)

if (-not ('RelayIntegration.FrameCollector' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.IO.Pipes;
using System.Threading;
using System.Threading.Tasks;
namespace RelayIntegration {
    public sealed class FrameCollector : IDisposable {
        private readonly NamedPipeServerStream pipe;
        private readonly int expectedWidth;
        private readonly int expectedHeight;
        private Task worker;
        private int frameCount;
        private volatile bool stopping;
        public volatile string Error;
        public volatile bool NonEmpty;
        public int Width;
        public int Height;
        public int Count { get { return Volatile.Read(ref frameCount); } }
        public FrameCollector(string name, int width, int height) {
            expectedWidth = width; expectedHeight = height;
            pipe = new NamedPipeServerStream(name, PipeDirection.In, 1,
                PipeTransmissionMode.Byte, PipeOptions.Asynchronous, 65536, 0);
        }
        public void Start() { worker = Task.Run((Action)Collect); }
        private static void ReadExactly(Stream stream, byte[] buffer, int count) {
            int position = 0;
            while (position < count) {
                int amount = stream.Read(buffer, position, count - position);
                if (amount == 0) throw new EndOfStreamException("Video pipe closed");
                position += amount;
            }
        }
        private void Collect() {
            try {
                pipe.WaitForConnection();
                byte[] header = new byte[16];
                byte[] pixels = null;
                while (!stopping) {
                    ReadExactly(pipe, header, 16);
                    uint magic = BitConverter.ToUInt32(header, 0);
                    int width = BitConverter.ToInt32(header, 4);
                    int height = BitConverter.ToInt32(header, 8);
                    int stride = BitConverter.ToInt32(header, 12);
                    if (magic != 0x31475242 || width != expectedWidth || height != expectedHeight ||
                        stride < width * 4 || stride > width * 4 + 4096)
                        throw new InvalidDataException("Unexpected BGRA frame header: " + width + "x" + height + " stride=" + stride);
                    int length = checked(stride * height);
                    if (pixels == null || pixels.Length != length) pixels = new byte[length];
                    ReadExactly(pipe, pixels, length);
                    for (int n = 0; n < pixels.Length && !NonEmpty; ++n)
                        if (pixels[n] != 0) NonEmpty = true;
                    Width = width; Height = height;
                    Interlocked.Increment(ref frameCount);
                }
            } catch (Exception error) {
                if (!stopping) Error = error.GetType().Name + ": " + error.Message;
            }
        }
        public void Dispose() {
            stopping = true;
            pipe.Dispose();
            if (worker != null) { try { worker.Wait(1000); } catch (AggregateException) { } }
        }
    }
}
'@
}

function New-EphemeralToken {
    $bytes = New-Object byte[] 32
    $random = [System.Security.Cryptography.RandomNumberGenerator]::Create()
    try { $random.GetBytes($bytes); [Convert]::ToBase64String($bytes) } finally { $random.Dispose() }
}

function Start-TestProcess([string]$Name, [string]$Executable, [string]$Arguments, [hashtable]$Environment) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $Executable
    $start.Arguments = $Arguments
    $start.WorkingDirectory = $projectRoot
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    # Remove inherited session options so the test does not contact configured TURNs.
    foreach ($key in @($start.EnvironmentVariables.Keys)) {
        if ([string]$key -like 'REMOTE_*') { $start.EnvironmentVariables.Remove([string]$key) }
    }
    foreach ($key in $Environment.Keys) { $start.EnvironmentVariables[[string]$key] = [string]$Environment[$key] }
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $start
    if (-not $process.Start()) { throw "Could not start $Name" }
    [pscustomobject]@{ Name = $Name; Process = $process;
        StdoutTask = $process.StandardOutput.ReadToEndAsync(); StderrTask = $process.StandardError.ReadToEndAsync();
        StdoutPath = Join-Path $ResultsDirectory ($runName + '-' + $Name + '.stdout.log');
        StderrPath = Join-Path $ResultsDirectory ($runName + '-' + $Name + '.stderr.log');
        ExitCode = $null; Killed = $false; Stdout = ''; Stderr = '' }
}

function Stop-TestProcess($Entry, [bool]$Graceful) {
    if (-not $Entry) { return }
    $process = $Entry.Process
    try {
        if (-not $process.HasExited -and $Graceful) {
            try {
                $process.StandardInput.WriteLine('{"type":"input","kind":"release_all"}')
                $process.StandardInput.WriteLine('{"type":"disconnect"}')
                $process.StandardInput.Flush()
            } catch [System.IO.IOException] { }
            $null = $process.WaitForExit(5000)
        }
        if (-not $process.HasExited) { $Entry.Killed = $true; $process.Kill() }
        $process.WaitForExit()
        $Entry.ExitCode = $process.ExitCode
        $Entry.Stdout = $Entry.StdoutTask.GetAwaiter().GetResult()
        $Entry.Stderr = $Entry.StderrTask.GetAwaiter().GetResult()
        [IO.File]::WriteAllText($Entry.StdoutPath, $Entry.Stdout, (New-Object Text.UTF8Encoding($false)))
        [IO.File]::WriteAllText($Entry.StderrPath, $Entry.Stderr, (New-Object Text.UTF8Encoding($false)))
    } finally { $process.Dispose() }
}

$listener = New-Object System.Net.Sockets.TcpListener([Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = ([Net.IPEndPoint]$listener.LocalEndpoint).Port
$listener.Stop()
$pipeName = 'relay-test-' + [Guid]::NewGuid().ToString('N')
$collector = New-Object RelayIntegration.FrameCollector -ArgumentList $pipeName, $Width, $Height
$collector.Start()
$server = $null; $hostClient = $null; $viewer = $null
$failure = $null; $frameCount = 0; $nonEmpty = $false; $collectorError = $null
$agentToken = New-EphemeralToken
$adminToken = New-EphemeralToken
$hostPassword = New-EphemeralToken
$viewerPassword = New-EphemeralToken
$timer = [Diagnostics.Stopwatch]::StartNew()
try {
    $server = Start-TestProcess 'server' $serverPath '' @{
        BIND_ADDR = '127.0.0.1:' + $port; AGENT_TOKEN = $agentToken; ADMIN_TOKEN = $adminToken }
    $ready = $false
    for ($attempt = 0; $attempt -lt 50; $attempt++) {
        if ($server.Process.HasExited) { throw 'Signaling server exited during startup.' }
        try {
            $response = Invoke-WebRequest -UseBasicParsing -Uri ("http://127.0.0.1:{0}/api/health" -f $port) -TimeoutSec 1
            if ($response.StatusCode -eq 200) { $ready = $true; break }
        } catch { Start-Sleep -Milliseconds 100 }
    }
    if (-not $ready) { throw 'Signaling server did not become ready.' }
    $common = @{ REMOTE_AGENT_TOKEN = $agentToken; REMOTE_VIDEO_WIDTH = [string]$Width; REMOTE_VIDEO_HEIGHT = [string]$Height; REMOTE_VIDEO_ENCODER = $EncoderMode;
        REMOTE_VIDEO_FPS = [string]$Fps; REMOTE_VIDEO_BITRATE = [string]$BitrateBps; REMOTE_STUN_SERVERS = 'stun:127.0.0.1:9' }
    $hostEnvironment = $common.Clone(); $hostEnvironment.REMOTE_SHARE_DESKTOP = '1'; $hostEnvironment.REMOTE_ALLOW_INPUT = '1'
    $hostEnvironment.REMOTE_LOCAL_ACCESS_PASSWORD = $hostPassword
    $viewerEnvironment = $common.Clone(); $viewerEnvironment.REMOTE_SHARE_DESKTOP = '0';
    $viewerEnvironment.REMOTE_ALLOW_INPUT = '0'; $viewerEnvironment.REMOTE_VIDEO_PIPE = $pipeName
    $viewerEnvironment.REMOTE_LOCAL_ACCESS_PASSWORD = $viewerPassword
    $viewerEnvironment.REMOTE_PEER_ACCESS_PASSWORD = $hostPassword
    $url = "ws://127.0.0.1:{0}/ws" -f $port
    $hostClient = Start-TestProcess 'host' $enginePath ($url + ' test-a ""') $hostEnvironment
    # Do not race viewer authentication against host registration.
    $hostOnline = $false
    for ($attempt = 0; $attempt -lt 50; $attempt++) {
        if ($hostClient.Process.HasExited) { throw 'Host exited before registration.' }
        $devices = Invoke-RestMethod -Uri ("http://127.0.0.1:{0}/api/devices" -f $port) -Headers @{ Authorization = 'Bearer ' + $adminToken } -TimeoutSec 1
        if (@($devices.devices | Where-Object { $_.id -eq 'test-a' }).Count) { $hostOnline = $true; break }
        Start-Sleep -Milliseconds 50
    }
    if (-not $hostOnline) { throw 'Host did not register before viewer authentication.' }
    $viewer = Start-TestProcess 'viewer' $enginePath ($url + ' test-b test-a') $viewerEnvironment
    $mediaTimer = [Diagnostics.Stopwatch]::StartNew()
    while ($mediaTimer.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
        if ($collector.Error) { throw $collector.Error }
        if ($hostClient.Process.HasExited) { throw 'Host engine exited before media validation.' }
        if ($viewer.Process.HasExited) { throw 'Viewer engine exited before media validation.' }
        # Keep the session open for two telemetry intervals even on a fast PC.
        if ($collector.Count -ge $MinimumFrames -and $collector.NonEmpty -and $mediaTimer.Elapsed.TotalSeconds -ge $MinimumSessionSeconds) { break }
        Start-Sleep -Milliseconds 100
    }
    if ($collector.Count -lt $MinimumFrames) { throw "Received only $($collector.Count) / $MinimumFrames frames within $TimeoutSeconds seconds." }
    if (-not $collector.NonEmpty) { throw 'All decoded frame buffers were empty.' }
    if ($UnexpectedServerClose) {
        # Leave stdin open and idle: both engines must cancel their blocking
        # input reads when the signaling connection disappears.
        $server.Process.Kill()
        $server.Process.WaitForExit()
        foreach ($entry in @($hostClient, $viewer)) {
            if (-not $entry.Process.WaitForExit(5000)) { throw ($entry.Name + ' blocked on idle stdin after signaling closed.') }
        }
    }
} catch {
    $failure = $_.Exception.Message
} finally {
    # Explicit disconnects exercise release-on-close; no test input was injected.
    try { Stop-TestProcess $viewer $true } catch { if (-not $failure) { $failure = 'Viewer shutdown: ' + $_.Exception.Message } }
    try { Stop-TestProcess $hostClient $true } catch { if (-not $failure) { $failure = 'Host shutdown: ' + $_.Exception.Message } }
    $frameCount = $collector.Count; $nonEmpty = $collector.NonEmpty; $collectorError = $collector.Error
    $collector.Dispose()
    try { Stop-TestProcess $server $false } catch { if (-not $failure) { $failure = 'Server shutdown: ' + $_.Exception.Message } }
    $agentToken = $null; $adminToken = $null; $hostPassword = $null; $viewerPassword = $null
}

$hostDirect = $false; $viewerDirect = $false
$telemetrySamples = @()
foreach ($entry in @($hostClient, $viewer)) {
    if (-not $entry) { continue }
    $direct = $false
    foreach ($line in ($entry.Stdout -split '\r?\n')) {
        if (-not $line.StartsWith('{')) { continue }
        try {
            $message = $line | ConvertFrom-Json
            if ($message.type -eq 'telemetry' -and $message.path -eq 'direct') {
                $direct = $true
                $telemetrySamples += [pscustomobject]@{ Role = $entry.Name; Sample = $message }
            }
        } catch { }
    }
    if ($entry.Name -eq 'host') { $hostDirect = $direct } else { $viewerDirect = $direct }
    if (($entry.Killed -or $entry.ExitCode -ne 0) -and -not $failure) {
        $failure = $entry.Name + ' did not exit cleanly (exit=' + $entry.ExitCode + ', killed=' + $entry.Killed + ').'
    }
}
if ((-not $hostDirect -or -not $viewerDirect) -and -not $failure) { $failure = 'Both peers must report a direct ICE path in telemetry.' }
$actualEncoder = ''; $fallbackReason = ''
if ($hostClient) {
    foreach ($line in ($hostClient.Stdout -split '\r?\n')) {
        if (-not $line.StartsWith('{')) { continue }
        try {
            $message = $line | ConvertFrom-Json
            if ($message.type -eq 'telemetry' -and $message.encoder) {
                $actualEncoder = [string]$message.encoder; $fallbackReason = [string]$message.encoder_fallback
            }
        } catch { }
    }
}
if ($EncoderMode -eq 'hardware' -and $actualEncoder -notlike 'Hardware:*' -and -not $failure) { $failure = 'Hardware mode did not report a hardware encoder: ' + $actualEncoder }
if ($hostClient -and $actualEncoder -like 'Hardware:*' -and -not $failure -and
    ($hostClient.Stderr -match 'encoder drain incomplete|encoder drain failed|completed=0')) {
    $failure = 'Hardware encoder did not complete asynchronous drain/shutdown; inspect host stderr.'
}
function Get-MediaAverage([string]$Role, [string]$Field, [bool]$PositiveOnly = $false) {
    $values = @($telemetrySamples | Where-Object { $_.Role -eq $Role } | ForEach-Object {
        $value = $_.Sample.$Field
        if ($null -ne $value -and (-not $PositiveOnly -or [double]$value -gt 0)) { [double]$value }
    })
    if ($values.Count) { return [Math]::Round(($values | Measure-Object -Average).Average, 3) }
    return $null
}
$summary = [ordered]@{ passed = (-not [bool]$failure); frames = $frameCount; expected_frames = $MinimumFrames;
    encoder_mode = $EncoderMode; encoder = $actualEncoder; encoder_fallback = $fallbackReason;
    width = $Width; height = $Height; requested_fps = $Fps; nonempty = $nonEmpty;
    host_direct = $hostDirect; viewer_direct = $viewerDirect;
    host_encode_fps_avg = (Get-MediaAverage 'host' 'encode_fps' $true);
    viewer_decode_fps_avg = (Get-MediaAverage 'viewer' 'decode_fps' $true);
    viewer_decode_ms_sample_avg = (Get-MediaAverage 'viewer' 'decode_ms');
    viewer_queue_ms_sample_avg = (Get-MediaAverage 'viewer' 'decode_queue_ms');
    viewer_control_rtt_ms_sample_avg = (Get-MediaAverage 'viewer' 'control_rtt_ms');
    bitrate_bps = $BitrateBps; unexpected_server_close = [bool]$UnexpectedServerClose;
    host_exit = $(if ($hostClient) { $hostClient.ExitCode } else { $null });
    viewer_exit = $(if ($viewer) { $viewer.ExitCode } else { $null });
    duration_seconds = [Math]::Round($timer.Elapsed.TotalSeconds, 2); failure = $failure;
    pipe_error = $collectorError; logs = $ResultsDirectory }
$summaryPath = Join-Path $ResultsDirectory ($runName + '-summary.json')
$summary | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath $summaryPath
if ($failure) {
    Write-Output ("FAIL: {0}; decoded frames={1}; logs={2}" -f $failure, $frameCount, $ResultsDirectory)
    foreach ($entry in @($hostClient, $viewer)) {
        if ($entry) {
            $diagnostics = ($entry.Stderr + "`n" + $entry.Stdout) -split '\r?\n' | Where-Object { $_ -match '(?i)error|failed|exception|capture|encoder|decoder' } | Select-Object -Last 8
            foreach ($line in $diagnostics) { Write-Output ($entry.Name + ': ' + $line) }
        }
    }
    throw $failure
}
Write-Output ("PASS: {0} decoded {1}x{2} BGRA frames at requested {3} FPS, direct ICE on both peers, clean client exit 0; duration={4}s" -f $frameCount, $Width, $Height, $Fps, $summary.duration_seconds)
Write-Output ("Evidence: {0}" -f $summaryPath)
