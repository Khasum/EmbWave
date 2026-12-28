# Verify local packaging output and negative cases on a disposable extraction.
[CmdletBinding()]
param([Parameter(Mandatory)][string] $Zip)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$file = Get-Item -LiteralPath $Zip
$checksum = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
if ([IO.File]::ReadAllText($file.FullName + '.sha256').TrimEnd() -cne "$checksum  $($file.Name)") {
    throw 'ZIP checksum mismatch.'
}
$validator = Join-Path (Split-Path -Parent $PSScriptRoot) 'packaging/verify-portable.ps1'
$parent = [IO.Path]::GetTempPath().TrimEnd('\')
$work = Join-Path $parent ('EmbWave-test-' + [guid]::NewGuid().ToString('N'))
$base = Join-Path $work $file.BaseName
function Assert-EmbWaveRejection([string]$expected) {
    try { & $validator -Directory $base -NoLaunch | Out-Null }
    catch {
        if (!$_.Exception.Message.StartsWith($expected)) { throw }
        Write-Output "PASS: $expected"
        return
    }
    throw "Expected rejection: $expected"
}
try {
    [IO.Compression.ZipFile]::ExtractToDirectory($file.FullName, $work)
    if (@(Get-ChildItem -LiteralPath $work -Force).Count -ne 1) { throw 'Expected a single top-level folder.' }
    & $validator -Directory $base
    $guide = Join-Path $base 'docs/user-guide.md'
    $original = [IO.File]::ReadAllBytes($guide)
    [IO.File]::AppendAllText($guide,'edited')
    Assert-EmbWaveRejection 'Checksum mismatch: docs/user-guide.md'
    [IO.File]::WriteAllBytes($guide,$original)
    $extra = Join-Path $base 'extra.ini'
    [IO.File]::WriteAllText($extra,'unexpected')
    Assert-EmbWaveRejection 'Unlisted file: extra.ini'
    Remove-Item -LiteralPath $extra
    $list = Join-Path $base 'SHA256SUMS'
    $lines = [IO.File]::ReadAllLines($list)
    [IO.File]::WriteAllLines($list, [string[]]($lines + $lines[0]))
    Assert-EmbWaveRejection 'Invalid or duplicate file name'
    [IO.File]::WriteAllLines($list, [string[]]($lines + (('0' * 64) + '  ../escape')))
    Assert-EmbWaveRejection 'Invalid or duplicate file name'
    [IO.File]::WriteAllLines($list, [string[]]($lines -notmatch '  platforms/qwindows.dll$'))
    Assert-EmbWaveRejection 'Missing mandatory file in manifest: platforms/qwindows.dll'
    [IO.File]::WriteAllLines($list, [string[]]($lines -notmatch '  examples/point_pipeline.cpp$'))
    Assert-EmbWaveRejection 'Missing mandatory file in manifest: examples/point_pipeline.cpp'
    [IO.File]::WriteAllLines($list, [string[]]($lines -notmatch '  examples/point_locals.cpp$'))
    Assert-EmbWaveRejection 'Missing mandatory file in manifest: examples/point_locals.cpp'
    [IO.File]::WriteAllLines($list, [string[]]($lines -notmatch '  examples/point_multi.cpp$'))
    Assert-EmbWaveRejection 'Missing mandatory file in manifest: examples/point_multi.cpp'
    [IO.File]::WriteAllLines($list, [string[]]($lines -notmatch '  examples/point_frames.cpp$'))
    Assert-EmbWaveRejection 'Missing mandatory file in manifest: examples/point_frames.cpp'
    [IO.File]::WriteAllLines($list, $lines)
    Remove-Item -LiteralPath (Join-Path $base 'collectors/linux-arm64/embwave-collector')
    Assert-EmbWaveRejection 'Missing files: collectors/linux-arm64/embwave-collector'
} finally {
    if (Test-Path -LiteralPath $work) {
        $item = Get-Item -LiteralPath $work
        if ($item.Parent.FullName -ne $parent -or $item.Name -notmatch '^EmbWave-test-[0-9a-f]{32}$' -or
            $item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected test directory.' }
        Remove-Item -LiteralPath $item.FullName -Recurse -Force
    }
}
