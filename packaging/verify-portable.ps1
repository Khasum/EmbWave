# Verify a freshly extracted EmbWave portable folder. Windows PowerShell 5.1+.
[CmdletBinding()]
param([string] $Directory, [switch] $NoLaunch)
$ErrorActionPreference = 'Stop'
if (!$Directory) { $Directory = $PSScriptRoot }
$root = (Get-Item -LiteralPath $Directory).FullName.TrimEnd('\')
$manifest = Join-Path $root 'SHA256SUMS'
$expected = @{}
foreach ($line in [IO.File]::ReadAllLines($manifest)) {
    if ($line -cnotmatch '^([0-9a-f]{64})  ([^\\:]+)$') { throw 'Invalid SHA256SUMS record.' }
    $name = $Matches[2]
    $sha = $Matches[1]
    if ($expected.ContainsKey($name) -or $name -match '(^|/)(\.{0,2})(/|$)' -or $name -eq 'SHA256SUMS') {
        throw "Invalid or duplicate file name: $name"
    }
    $expected[$name] = $sha
}
$required = @('EmbWave.exe','platforms/qwindows.dll','qt.conf','verify-portable.ps1',
              'collectors/linux-arm64/embwave-collector','collectors/linux-x86_64/embwave-collector',
              'LICENSE','THIRD-PARTY.md','licenses/protobuf/LICENSE','licenses/qt6-base/LGPL-3.0-only.txt',
              'docs/user-guide.md','docs/compatibility.md','examples/watch_signals.cpp','examples/point_pipeline.cpp',
              'examples/point_locals.cpp','examples/point_multi.cpp', 'examples/point_frames.cpp')
foreach ($file in $required) {
    if (!$expected.ContainsKey($file)) { throw "Missing mandatory file in manifest: $file" }
}

# Compare the directory contents first. Do not open arbitrary paths from a manifest.
$count = $expected.Count
foreach ($item in Get-ChildItem -LiteralPath $root -Recurse -Force) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected link: $item" }
    if ($item.PSIsContainer -or $item.FullName -eq $manifest) { continue }
    $relative = $item.FullName.Substring($root.Length + 1).Replace('\','/')
    if (!$expected.ContainsKey($relative)) { throw "Unlisted file: $relative" }
    if ((Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash -ne $expected[$relative]) {
        throw "Checksum mismatch: $relative"
    }
    $expected.Remove($relative)
}
if ($expected.Count) { throw "Missing files: $($expected.Keys -join ', ')" }
Write-Output "Verified all $count listed files."
if ($NoLaunch) { return }

# Use a child-only environment. No Qt SDK, user-specified plugin paths or
# compiler runtime search path. Keep the working directory outside the bundle.
$start = New-Object Diagnostics.ProcessStartInfo
$start.FileName = Join-Path $root 'EmbWave.exe'
$start.Arguments = '--check-package'
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
$start.WorkingDirectory = [Environment]::SystemDirectory
$vars = $start.EnvironmentVariables
foreach ($key in @($vars.Keys)) {
    if ($key -match '^(QT_|QML|EMBWAVE_|OPENSSL_)') { $vars.Remove($key) }
}
$vars['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
$proc = [Diagnostics.Process]::Start($start)
try {
    if (!$proc.WaitForExit(30000)) {
        $proc.Kill()
        throw 'Application check timed out.'
    }
    if ($proc.ExitCode) {
        throw "Desktop check failed ($($proc.ExitCode)). Check Qt platform (2), views (3), or documents (4)."
    }
} finally { $proc.Dispose() }
Write-Output 'Windows platform, overview, processes, dashboard and offline documents passed.'
