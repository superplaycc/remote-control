[CmdletBinding()]
param([string]$OutputPath = "")
$ErrorActionPreference = "Stop"
if (-not $OutputPath) {
    $OutputPath = Join-Path (Split-Path -Parent $PSScriptRoot) "client/build/Release/cacert.pem"
}
$OutputPath = [IO.Path]::GetFullPath($OutputPath)
$blocked = @{}
foreach ($location in @("LocalMachine", "CurrentUser")) {
    $store = New-Object System.Security.Cryptography.X509Certificates.X509Store("Disallowed", $location)
    try {
        $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly)
        foreach ($certificate in $store.Certificates) { $blocked[$certificate.Thumbprint] = $true }
    } finally { $store.Close() }
}
$roots = @{}
$now = Get-Date
foreach ($location in @("LocalMachine", "CurrentUser")) {
    $store = New-Object System.Security.Cryptography.X509Certificates.X509Store("Root", $location)
    try {
        $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly)
        foreach ($certificate in $store.Certificates) {
            if (-not $blocked.ContainsKey($certificate.Thumbprint) -and $certificate.NotBefore -le $now -and $certificate.NotAfter -gt $now) {
                # Cert exports only the public certificate, never a private key.
                $roots[$certificate.Thumbprint] = $certificate.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)
            }
        }
    } finally { $store.Close() }
}
if ($roots.Count -eq 0) { throw "No current trusted root certificates found." }
$pem = New-Object Text.StringBuilder
foreach ($thumbprint in ($roots.Keys | Sort-Object)) {
    $null = $pem.AppendLine("-----BEGIN CERTIFICATE-----")
    $base64 = [Convert]::ToBase64String($roots[$thumbprint])
    for ($offset = 0; $offset -lt $base64.Length; $offset += 64) {
        $null = $pem.AppendLine($base64.Substring($offset, [Math]::Min(64, $base64.Length - $offset)))
    }
    $null = $pem.AppendLine("-----END CERTIFICATE-----")
}
$null = New-Item -ItemType Directory -Force -Path ([IO.Path]::GetDirectoryName($OutputPath))
[IO.File]::WriteAllText($OutputPath, $pem.ToString(), (New-Object Text.UTF8Encoding($false)))
[pscustomobject]@{ File = $OutputPath; TrustedPublicRoots = $roots.Count; SHA256 = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash }
