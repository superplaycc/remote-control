[CmdletBinding()]
param([switch]$Quiet)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.IO.Compression.FileSystem
$installRoot = if ($env:REMOTE_CONTROL_INSTALL_DIR) { $env:REMOTE_CONTROL_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs/RemoteControl' }
$zipPath = Join-Path $PSScriptRoot 'payload.zip'
$uninstallerSource = Join-Path $PSScriptRoot 'uninstall.ps1'
$stage = Join-Path $env:TEMP ('RemoteControl-setup-' + [guid]::NewGuid().ToString('N'))
$manifestPath = Join-Path $installRoot '.install-manifest.json'
$shortcutDirectory = if ($env:REMOTE_CONTROL_START_MENU_DIR) { $env:REMOTE_CONTROL_START_MENU_DIR } else { Join-Path $env:APPDATA 'Microsoft/Windows/Start Menu/Programs' }
$shortcutPath = Join-Path $shortcutDirectory 'RemoteControl.lnk'
$uninstallKey = if ($env:REMOTE_CONTROL_UNINSTALL_KEY) { $env:REMOTE_CONTROL_UNINSTALL_KEY } else { 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\RemoteControl' }
function Show-Notice([string]$Text, [string]$Title = 'RemoteControl Setup', [string]$Icon = 'Information') {
    if (-not $Quiet) { [void][System.Windows.Forms.MessageBox]::Show($Text, $Title, [System.Windows.Forms.MessageBoxButtons]::OK, [System.Windows.Forms.MessageBoxIcon]::$Icon) }
}
function Get-SafePath([string]$Root, [string]$RelativePath) {
    if ([string]::IsNullOrWhiteSpace($RelativePath) -or [IO.Path]::IsPathRooted($RelativePath)) { throw 'Invalid package path.' }
    $prefix = [IO.Path]::GetFullPath($Root).TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    $path = [IO.Path]::GetFullPath((Join-Path $prefix $RelativePath))
    if (-not $path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid package path.' }
    return $path
}
try {
    if (-not (Test-Path -LiteralPath $zipPath -PathType Leaf) -or -not (Test-Path -LiteralPath $uninstallerSource -PathType Leaf)) { throw 'Installer payload is incomplete.' }
    if (-not $Quiet) {
        $answer = [System.Windows.Forms.MessageBox]::Show(('Install RemoteControl for this Windows user? Location: ' + $installRoot), 'RemoteControl Setup', [System.Windows.Forms.MessageBoxButtons]::YesNo, [System.Windows.Forms.MessageBoxIcon]::Question)
        if ($answer -ne [System.Windows.Forms.DialogResult]::Yes) { exit 0 }
    }
    if (@(Get-Process -Name 'RemoteControl.WinUI' -ErrorAction SilentlyContinue).Count -gt 0) { Show-Notice 'Close the running RemoteControl client, then run setup again.' 'RemoteControl Setup' 'Warning'; exit 2 }
    $null = New-Item -ItemType Directory -Path $stage -Force
    $archive = [IO.Compression.ZipFile]::OpenRead($zipPath)
    try {
        $names = @()
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName.Replace('/', '\')
            if ([IO.Path]::IsPathRooted($name) -or ($name -split '\\' | Where-Object { $_ -eq '..' })) { throw 'Package contains an invalid path.' }
            if (-not $entry.FullName.EndsWith('/')) { $names += $entry.FullName }
        }
        if ($names -notcontains 'RemoteControl.WinUI.exe') { throw 'Package is missing the client executable.' }
        [IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $stage)
    } finally { $archive.Dispose() }
    $sourceFiles = @(Get-ChildItem -LiteralPath $stage -File -Recurse -Force)
    if ($sourceFiles.Count -eq 0) { throw 'Package contains no client files.' }
    $ownedFiles = @()
    foreach ($file in $sourceFiles) { $ownedFiles += $file.FullName.Substring($stage.Length + 1) }
    $ownedFiles += 'uninstall.ps1'
    $null = New-Item -ItemType Directory -Path $installRoot -Force
    foreach ($file in $sourceFiles) {
        $relative = $file.FullName.Substring($stage.Length + 1)
        $destination = Get-SafePath $installRoot $relative
        $null = New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force
        Copy-Item -LiteralPath $file.FullName -Destination $destination -Force
    }
    Copy-Item -LiteralPath $uninstallerSource -Destination (Join-Path $installRoot 'uninstall.ps1') -Force
    if (Test-Path -LiteralPath $manifestPath -PathType Leaf) {
        $oldManifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
        foreach ($oldFile in @($oldManifest.files)) {
            if ($ownedFiles -contains [string]$oldFile) { continue }
            $oldPath = Get-SafePath $installRoot ([string]$oldFile)
            if (Test-Path -LiteralPath $oldPath -PathType Leaf) { Remove-Item -LiteralPath $oldPath -Force }
        }
    }
    [pscustomobject]@{ formatVersion = 1; files = @($ownedFiles | Sort-Object -Unique) } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $shortcutPath) -Force
    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($shortcutPath)
    $shortcut.TargetPath = Join-Path $installRoot 'RemoteControl.WinUI.exe'
    $shortcut.WorkingDirectory = $installRoot
    $shortcut.IconLocation = (Join-Path $installRoot 'RemoteControl.WinUI.exe') + ',0'
    $shortcut.Save()
    $version = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $installRoot 'RemoteControl.WinUI.exe')).FileVersion
    if ([string]::IsNullOrWhiteSpace($version)) { $version = '1.0.0' }
    $null = New-Item -Path $uninstallKey -Force
    Set-ItemProperty -Path $uninstallKey -Name DisplayName -Value 'RemoteControl'
    Set-ItemProperty -Path $uninstallKey -Name DisplayVersion -Value $version
    Set-ItemProperty -Path $uninstallKey -Name Publisher -Value 'RemoteControl'
    Set-ItemProperty -Path $uninstallKey -Name DisplayIcon -Value (Join-Path $installRoot 'RemoteControl.WinUI.exe')
    Set-ItemProperty -Path $uninstallKey -Name UninstallString -Value ('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "' + (Join-Path $installRoot 'uninstall.ps1') + '"')
    Set-ItemProperty -Path $uninstallKey -Name NoModify -Value 1 -Type DWord
    Set-ItemProperty -Path $uninstallKey -Name NoRepair -Value 1 -Type DWord
    Show-Notice 'Installation completed. Start RemoteControl from the Start menu.'
    exit 0
} catch {
    Show-Notice ('Installation failed: ' + $_.Exception.Message) 'RemoteControl Setup' 'Error'
    exit 1
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
