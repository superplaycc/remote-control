[CmdletBinding()]
param(
    [string]$CredentialsFile,
    [string]$ServerUrl = "wss://myaion.cn:18443/ws",
    [string]$DotNetPath,
    [string]$PublishDirectory
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $DotNetPath) {
    $dotnetCommand = Get-Command dotnet -ErrorAction SilentlyContinue
    if ($dotnetCommand) { $DotNetPath = $dotnetCommand.Source }
    else { $DotNetPath = Join-Path $env:ProgramFiles "dotnet/dotnet.exe" }
}
if (-not $PublishDirectory) { $PublishDirectory = Join-Path $root "dist/winui" }
else { $PublishDirectory = [IO.Path]::GetFullPath($PublishDirectory) }
if (-not (Test-Path -LiteralPath $DotNetPath)) { throw "dotnet SDK not found; specify -DotNetPath" }
if (-not $CredentialsFile) { $CredentialsFile = Join-Path $root "client/build/deployment-private/47.83.153.151.env" }
$uri = [Uri]$ServerUrl
if (-not $uri.IsAbsoluteUri -or $uri.Scheme -ne "wss") { throw "ServerUrl must use wss://" }
$agentToken = $null
foreach ($line in [IO.File]::ReadAllLines((Resolve-Path -LiteralPath $CredentialsFile))) {
    if ($line -match '^AGENT_TOKEN=(.+)$') { $agentToken = $matches[1].Trim() }
}
if ([string]::IsNullOrWhiteSpace($agentToken)) { throw "AGENT_TOKEN missing from credentials file" }
$privateDirectory = Join-Path $root "client/build/deployment-private"
$null = New-Item -ItemType Directory -Force -Path $privateDirectory
# Restrict generated secret-bearing build input to this Windows account.
$account = [Security.Principal.WindowsIdentity]::GetCurrent().Name
& icacls.exe $privateDirectory /inheritance:r /grant:r "${account}:(OI)(CI)F" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Could not restrict private build directory" }
$defaultsFile = Join-Path $privateDirectory "client-defaults.json"
try {
    $json = @{ ServerUrl = $ServerUrl; AgentToken = $agentToken } | ConvertTo-Json -Compress
    [IO.File]::WriteAllText($defaultsFile, $json, (New-Object Text.UTF8Encoding($false)))
    $agentToken = $null; $json = $null
    & $DotNetPath publish (Join-Path $root "winui/RemoteControl.WinUI.csproj") -c Release -r win-x64 -p:Platform=x64 "-p:ClientDefaultsFile=$defaultsFile" -o $PublishDirectory --nologo
    if ($LASTEXITCODE -ne 0) { throw "WinUI publish failed" }
    Write-Output "Published client with embedded server/device credentials; administrator credential was not embedded."
} finally {
    $agentToken = $null; $json = $null
    if (Test-Path -LiteralPath $defaultsFile) { Remove-Item -LiteralPath $defaultsFile -Force }
}
