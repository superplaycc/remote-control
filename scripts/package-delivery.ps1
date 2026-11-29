[CmdletBinding()]
param([switch]$SkipLaunchSync)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root "dist"
$client = Join-Path $dist "winui"
# Deployment credentials are compiled into the application only when explicitly
# requested; never accidentally ship the build input or unrelated secret files.
$privatePayloads = Get-ChildItem -LiteralPath $client -File -Recurse | Where-Object {
    $_.Name -eq ".env" -or $_.Extension -eq ".env" -or $_.Name -in @("private-client-defaults.json", "client-defaults.json")
}
if ($privatePayloads) { throw "Publish output contains a private credential input file. Remove it before packaging." }
foreach ($file in @("RemoteControl.WinUI.exe", "App.xbf", "MainWindow.xbf", "RemoteControl.WinUI.pri", "engine/remote-client.exe", "engine/datachannel.dll", "engine/cacert.pem")) {
    if (-not (Test-Path -LiteralPath (Join-Path $client $file))) { throw "Missing publish artifact: $file" }
}
foreach ($file in @("remote-client.exe", "datachannel.dll", "cacert.pem")) {
    $engineSource = Join-Path $root "client/build/Release/$file"
    if (-not (Test-Path -LiteralPath $engineSource -PathType Leaf)) {
        throw "Missing engine build artifact: $file; build C++ and export its CA bundle first."
    }
    if ((Get-FileHash -LiteralPath $engineSource -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath (Join-Path $client "engine/$file") -Algorithm SHA256).Hash) {
        throw "Published engine artifact is stale: $file. Publish WinUI again after building C++ and exporting its CA bundle."
    }
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression
# Keep the original user-facing launch path in sync with the publish output.
$launchDirectory = Join-Path $dist "RemoteControl-WinUI"
if (-not $SkipLaunchSync) {
$launchDirectories = @($launchDirectory)
# Also update an already extracted delivery copy; users may launch this path.
$extractedDirectory = Join-Path $dist "RemoteControl-WinUI-x64"
if (Test-Path -LiteralPath (Join-Path $extractedDirectory "RemoteControl.WinUI.exe") -PathType Leaf) {
    $launchDirectories += $extractedDirectory
}
foreach ($launchDirectory in $launchDirectories) {
$null = New-Item -ItemType Directory -Force -Path $launchDirectory
foreach ($file in (Get-ChildItem -LiteralPath $client -File -Recurse -Force)) {
    $relative = $file.FullName.Substring($client.Length + 1)
    $destination = Join-Path $launchDirectory $relative
    # Do not rewrite unchanged engine DLLs held open by a running session.
    if ((Test-Path -LiteralPath $destination -PathType Leaf) -and
        (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -eq
        (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash) { continue }
    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination)
    Copy-Item -LiteralPath $file.FullName -Destination $destination -Force
}
}
}
$clientZip = Join-Path $dist "RemoteControl-WinUI-x64.zip"
if (Test-Path -LiteralPath $clientZip) { Remove-Item -LiteralPath $clientZip }
$runtimeArchive = [IO.Compression.ZipFile]::Open($clientZip, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in (Get-ChildItem -LiteralPath $client -File -Recurse)) {
        $entry = $file.FullName.Substring($client.Length + 1).Replace("\", "/")
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($runtimeArchive, $file.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $runtimeArchive.Dispose() }

$sourceZip = Join-Path $dist "RemoteControl-Source.zip"
if (Test-Path -LiteralPath $sourceZip) { Remove-Item -LiteralPath $sourceZip }
$archive = [IO.Compression.ZipFile]::Open($sourceZip, [IO.Compression.ZipArchiveMode]::Create)
try {
    $files = @()
    foreach ($name in @("Cargo.toml", "Cargo.lock", ".env.example", ".gitignore", "README.md", "client/CMakeLists.txt")) {
        $files += Get-Item -LiteralPath (Join-Path $root $name)
    }
    foreach ($name in @("client/src", "client/tests", "server", "web", "winui", "docs", "scripts")) {
        $files += Get-ChildItem -LiteralPath (Join-Path $root $name) -File -Recurse | Where-Object {
            $_.FullName -notmatch "[\\/](bin|obj|build|target|.vs)[\\/]" -and $_.Extension -ne ".user" -and
            $_.Name -ne ".env" -and $_.Extension -ne ".env" -and $_.Name -notin @("private-client-defaults.json", "client-defaults.json")
        }
    }
    foreach ($file in $files) {
        $entry = $file.FullName.Substring($root.Length + 1).Replace("\", "/")
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $archive.Dispose() }
foreach ($path in @($clientZip, $sourceZip)) {
    $item = Get-Item -LiteralPath $path
    [pscustomobject]@{ File = $item.FullName; Bytes = $item.Length; SHA256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
}
