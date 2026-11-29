[CmdletBinding()]
param([switch]$Quiet)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
function Show-Notice([string]$Text, [string]$Title = 'RemoteControl Uninstall', [string]$Icon = 'Information') {
    if (-not $Quiet) { [void][System.Windows.Forms.MessageBox]::Show($Text, $Title, [System.Windows.Forms.MessageBoxButtons]::OK, [System.Windows.Forms.MessageBoxIcon]::$Icon) }
}
function Get-SafePath([string]$Root, [string]$RelativePath) {
    if ([string]::IsNullOrWhiteSpace($RelativePath) -or [IO.Path]::IsPathRooted($RelativePath)) { throw 'Invalid install manifest path.' }
    $prefix = [IO.Path]::GetFullPath($Root).TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    $path = [IO.Path]::GetFullPath((Join-Path $prefix $RelativePath))
    if (-not $path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid install manifest path.' }
    return $path
}
$installRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$manifestPath = Join-Path $installRoot '.install-manifest.json'
$shortcutDirectory = if ($env:REMOTE_CONTROL_START_MENU_DIR) { $env:REMOTE_CONTROL_START_MENU_DIR } else { Join-Path $env:APPDATA 'Microsoft/Windows/Start Menu/Programs' }
$shortcutPath = Join-Path $shortcutDirectory 'RemoteControl.lnk'
$uninstallKey = if ($env:REMOTE_CONTROL_UNINSTALL_KEY) { $env:REMOTE_CONTROL_UNINSTALL_KEY } else { 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\RemoteControl' }
try {
    if (-not $Quiet) {
        $answer = [System.Windows.Forms.MessageBox]::Show('Uninstall RemoteControl? Files not installed by this package will be kept.', 'RemoteControl Uninstall', [System.Windows.Forms.MessageBoxButtons]::YesNo, [System.Windows.Forms.MessageBoxIcon]::Question)
        if ($answer -ne [System.Windows.Forms.DialogResult]::Yes) { exit 0 }
    }
    if (@(Get-Process -Name 'RemoteControl.WinUI' -ErrorAction SilentlyContinue).Count -gt 0) { Show-Notice 'Close the running RemoteControl client, then uninstall again.' 'RemoteControl Uninstall' 'Warning'; exit 2 }
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) { throw 'Install manifest is missing; cleanup stopped to preserve unrelated files.' }
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    foreach ($relative in @($manifest.files)) {
        $path = Get-SafePath $installRoot ([string]$relative)
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
    }
    Remove-Item -LiteralPath $manifestPath -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $shortcutPath -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $uninstallKey -Recurse -Force -ErrorAction SilentlyContinue
    Get-ChildItem -LiteralPath $installRoot -Directory -Recurse -Force -ErrorAction SilentlyContinue | Sort-Object { $_.FullName.Length } -Descending | ForEach-Object {
        if (-not (Get-ChildItem -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue | Select-Object -First 1)) { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue }
    }
    if (-not (Get-ChildItem -LiteralPath $installRoot -Force -ErrorAction SilentlyContinue | Select-Object -First 1)) { Remove-Item -LiteralPath $installRoot -Force -ErrorAction SilentlyContinue }
    Show-Notice 'RemoteControl was uninstalled.'
    exit 0
} catch {
    Show-Notice ('Uninstall failed: ' + $_.Exception.Message) 'RemoteControl Uninstall' 'Error'
    exit 1
}
