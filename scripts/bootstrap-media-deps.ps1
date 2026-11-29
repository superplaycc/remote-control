[CmdletBinding()]
param(
    [string]$BuildDirectory = '',
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
if (-not $BuildDirectory) { $BuildDirectory = Join-Path $PSScriptRoot '../client/build' }
$buildRoot = [IO.Path]::GetFullPath($BuildDirectory)
$specs = @(
    @{ Name='libdatachannel SDK 0.22.6'; File='libdatachannel.0.22.6.nupkg'; Url='https://api.nuget.org/v3-flatcontainer/libdatachannel/0.22.6/libdatachannel.0.22.6.nupkg'; Hash='743966BB8D8680DF69DD7921B79D58DC2D72866349B68CFB0BA498CFC65466CF'; Target='nuget-libdatachannel'; Marker='include/rtc/rtc.hpp'; Kind='zip' },
    @{ Name='libdatachannel v0.23.2'; File='libdatachannel-v0.23.2-final.tar.gz'; Url='https://codeload.github.com/paullouisageneau/libdatachannel/tar.gz/refs/tags/v0.23.2'; Hash='B9606EFC5B2B173F2D22D0BE3F6BA4F12AF78C00CA02CDE5932F3FF902980EB9'; Target='_deps/manual/libdatachannel-0.23.2'; Marker='include/rtc/h264rtppacketizer.hpp'; Kind='tar'; Root='libdatachannel-0.23.2' },
    @{ Name='libjuice b509b6c1f90e4a1d4753e6bde62ffbeb4d10c6bb'; File='libjuice-b509b6c1.tar.gz'; Url='https://codeload.github.com/paullouisageneau/libjuice/tar.gz/b509b6c1f90e4a1d4753e6bde62ffbeb4d10c6bb'; Hash='770EB342B98E029B74DE95A3078499184093A1E382E8CBA12EAAB3CBC91A85BD'; Target='_deps/manual/libdatachannel-0.23.2/deps/libjuice'; Marker='CMakeLists.txt'; Kind='tar'; Root='libjuice-b509b6c1f90e4a1d4753e6bde62ffbeb4d10c6bb' },
    @{ Name='libsrtp ee1a77c9f9dc02c42bda9901038c500c5efe4cfa'; File='libsrtp-ee1a77c9.tar.gz'; Url='https://codeload.github.com/cisco/libsrtp/tar.gz/ee1a77c9f9dc02c42bda9901038c500c5efe4cfa'; Hash='635CF337DDB9A774B5C7FA453C175F3E666BF436BD3767352C0F46676B659DDA'; Target='_deps/manual/libdatachannel-0.23.2/deps/libsrtp'; Marker='CMakeLists.txt'; Kind='tar'; Root='libsrtp-ee1a77c9f9dc02c42bda9901038c500c5efe4cfa' }
)

if (-not $VerifyOnly) { [void][IO.Directory]::CreateDirectory($buildRoot) }
foreach ($spec in $specs) {
    $archive = Join-Path $buildRoot $spec.File
    $target = Join-Path $buildRoot $spec.Target
    if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) {
        if ($VerifyOnly) { throw "Missing archive: $archive" }
        $partial = $archive + '.download'
        Write-Host ("Downloading {0}" -f $spec.Name)
        & curl.exe --fail --location --retry 3 --connect-timeout 30 --output $partial $spec.Url
        if ($LASTEXITCODE -ne 0) { throw "Download failed: $($spec.Name) (curl $LASTEXITCODE)" }
        $actualHash = (Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash
        if ($actualHash -ne $spec.Hash) { throw "SHA256 mismatch for $partial : $actualHash" }
        Move-Item -LiteralPath $partial -Destination $archive
    }
    $actualHash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
    if ($actualHash -ne $spec.Hash) { throw "SHA256 mismatch for $archive : $actualHash" }
    $marker = Join-Path $target $spec.Marker
    if (-not (Test-Path -LiteralPath $marker -PathType Leaf)) {
        if ($VerifyOnly) { throw "Missing extracted dependency: $marker" }
        if ((Test-Path -LiteralPath $target) -and @(Get-ChildItem -LiteralPath $target -Force).Count -gt 0) {
            throw "Incomplete nonempty dependency directory: $target. Preserve or relocate it before retrying."
        }
        $stage = Join-Path $buildRoot ('bootstrap-stage-' + [Guid]::NewGuid().ToString('N'))
        [void][IO.Directory]::CreateDirectory($stage)
        if ($spec.Kind -eq 'zip') {
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            [IO.Compression.ZipFile]::ExtractToDirectory($archive, $stage)
            $unpacked = $stage
        } else {
            & tar.exe -xzf $archive -C $stage
            if ($LASTEXITCODE -ne 0) { throw "Extraction failed: $archive (tar $LASTEXITCODE)" }
            $unpacked = Join-Path $stage $spec.Root
        }
        if (-not (Test-Path -LiteralPath (Join-Path $unpacked $spec.Marker))) { throw "Archive layout mismatch: $archive" }
        [void][IO.Directory]::CreateDirectory($target)
        Get-ChildItem -LiteralPath $unpacked -Force | Copy-Item -Destination $target -Recurse
        # Keep staging on disk for inspection; never delete a caller-provided directory.
    }
    Write-Host ("Verified {0}: {1}" -f $spec.Name, $spec.Hash)
}
foreach ($relativeFile in @(
    'nuget-libdatachannel/include/nlohmann/json.hpp',
    'nuget-libdatachannel/include/plog/Log.h',
    'nuget-libdatachannel/include/usrsctp.h',
    'nuget-libdatachannel/include/openssl/ssl.h',
    'nuget-libdatachannel/lib/windows/x64/release/usrsctp.lib',
    'nuget-libdatachannel/lib/windows/x64/release/libcrypto.lib',
    'nuget-libdatachannel/lib/windows/x64/release/libssl.lib',
    'nuget-libdatachannel/bin/windows/x64/release/libcrypto-3-x64.dll',
    'nuget-libdatachannel/bin/windows/x64/release/libssl-3-x64.dll'
)) {
    if (-not (Test-Path -LiteralPath (Join-Path $buildRoot $relativeFile) -PathType Leaf)) { throw "Missing SDK file: $relativeFile" }
}
Write-Host 'Media dependencies ready. Build the source datachannel target; the SDK datachannel.dll has no media helper exports.'
