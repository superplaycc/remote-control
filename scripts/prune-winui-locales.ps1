[CmdletBinding()]
param(
    [string]$BuildDirectory,
    [string]$PublishDirectory
)

$ErrorActionPreference = 'Stop'
$keep = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$null = $keep.Add('zh-CN')
$null = $keep.Add('en-us')

foreach ($candidate in @($BuildDirectory, $PublishDirectory)) {
    if ([string]::IsNullOrWhiteSpace($candidate)) { continue }
    $root = [IO.Path]::GetFullPath($candidate)
    if (-not (Test-Path -LiteralPath $root -PathType Container)) { continue }

    foreach ($directory in Get-ChildItem -LiteralPath $root -Directory -Force) {
        if ($keep.Contains($directory.Name)) { continue }

        # Only prune top-level, valid culture folders that actually contain MUI
        # language resources; leave all other runtime/project directories alone.
        try {
            $culture = [Globalization.CultureInfo]::GetCultureInfo($directory.Name)
            if ([string]::IsNullOrEmpty($culture.Name)) { continue }
        } catch { continue }

        $localizedResources = Get-ChildItem -LiteralPath $directory.FullName -Filter '*.mui' -File -Recurse -Force -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($null -ne $localizedResources) {
            Remove-Item -LiteralPath $directory.FullName -Recurse -Force
        }
    }
}
