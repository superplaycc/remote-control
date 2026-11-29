[CmdletBinding()]
param(
    [string]$PayloadPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist/RemoteControl-WinUI-transfer-progress-20261128'),
    [string]$OutputPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist/install.exe'),
    [string]$CompilerPath
)

$ErrorActionPreference = 'Stop'

$payload = (Resolve-Path -LiteralPath $PayloadPath).Path
$output = [IO.Path]::GetFullPath($OutputPath)
foreach ($required in @('RemoteControl.WinUI.exe', 'engine/remote-client.exe', 'engine/datachannel.dll', 'Assets/RemoteControl.ico')) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $required) -PathType Leaf)) {
        throw "Missing published client file: $required"
    }
}

$privateInputs = @(Get-ChildItem -LiteralPath $payload -File -Recurse -Force | Where-Object {
    $_.Name -eq '.env' -or $_.Extension -eq '.env' -or $_.Name -in @('private-client-defaults.json', 'client-defaults.json')
})
if ($privateInputs.Count -gt 0) { throw 'Private build-input files were found in the publish directory; packaging stopped.' }

if (-not $CompilerPath) {
    $programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
    $compilerCandidates = @(
        (Join-Path $env:LOCALAPPDATA 'Programs/Inno Setup 6/ISCC.exe'),
        (Join-Path $programFilesX86 'Inno Setup 6/ISCC.exe'),
        (Join-Path $env:ProgramFiles 'Inno Setup 6/ISCC.exe')
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) }
    $CompilerPath = $compilerCandidates | Select-Object -First 1
}
if (-not $CompilerPath -or -not (Test-Path -LiteralPath $CompilerPath -PathType Leaf)) {
    throw 'Inno Setup Compiler (ISCC.exe) was not found. Install Inno Setup 6 or pass -CompilerPath.'
}

$issPath = Join-Path $PSScriptRoot 'installer/RemoteControl.iss'
if (-not (Test-Path -LiteralPath $issPath -PathType Leaf)) { throw "Installer definition is missing: $issPath" }

$work = Join-Path $env:TEMP ('RemoteControl-Inno-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $work -Force
$stagedOutput = Join-Path $work 'install.exe'
$temporaryDestination = $output + '.new'
try {
    & $CompilerPath "/DPayloadDir=$payload" "/DOutputDir=$work" $issPath
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup Compiler failed with exit code $LASTEXITCODE." }
    if (-not (Test-Path -LiteralPath $stagedOutput -PathType Leaf)) { throw 'ISCC completed without producing install.exe.' }
    if ((Get-Item -LiteralPath $stagedOutput).Length -lt 1MB) { throw 'The generated installer is unexpectedly small.' }

    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $output) -Force
    Copy-Item -LiteralPath $stagedOutput -Destination $temporaryDestination -Force
    Move-Item -LiteralPath $temporaryDestination -Destination $output -Force

    $item = Get-Item -LiteralPath $output
    [pscustomobject]@{
        File   = $item.FullName
        Bytes  = $item.Length
        SHA256 = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash
        Format = 'Inno Setup GUI installer (x64)'
    }
} finally {
    if (Test-Path -LiteralPath $temporaryDestination) { Remove-Item -LiteralPath $temporaryDestination -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
}
