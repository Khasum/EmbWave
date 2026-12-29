# Build a versioned, self-contained Windows x64 ZIP in a fresh directory.
[CmdletBinding()]
param([string] $BuildDir, [string] $OutputDir)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$BuildDir) { $BuildDir = Join-Path $root 'build' }
if (!$OutputDir) { $OutputDir = Join-Path $root 'dist' }
$BuildDir = (Get-Item -LiteralPath $BuildDir).FullName
$cache = [IO.File]::ReadAllText((Join-Path $BuildDir 'CMakeCache.txt'))
if ($cache -notmatch '(?m)^CMAKE_BUILD_TYPE:STRING=Release\r?$') { throw 'A Release build is required.' }
$program = Get-Item -LiteralPath (Join-Path $BuildDir 'EmbWave.exe')
$exeBytes = [IO.File]::ReadAllBytes($program.FullName)
foreach ($encoding in [Text.Encoding]::UTF8, [Text.Encoding]::Unicode) {
    $binaryText = $encoding.GetString($exeBytes).Replace('\','/')
    if ($binaryText -match '[A-Za-z]:/Users/[^/]+/' -or
        $binaryText.Contains($root.Replace('\','/')) -or $binaryText.Contains($BuildDir.Replace('\','/'))) {
        throw 'The executable embeds a local source or user profile path. Check the compiler prefix map.'
    }
}
$ver = $program.VersionInfo.ProductVersion
if ($ver -notmatch '^\d+\.\d+\.\d+-M\d+(\.\d+)?$') { throw 'Missing EmbWave release version.' }
$bundle = "EmbWave-$ver-Windows-x64"
$OutputDir = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)).FullName
$dest = Join-Path $OutputDir $bundle
$zip = "$dest.zip"
foreach ($path in $dest, $zip, "$zip.sha256") {
    if (Test-Path -LiteralPath $path) { throw "Use a fresh -OutputDir to avoid overwriting $path" }
}
$work = Join-Path $OutputDir ('.stage-' + [guid]::NewGuid().ToString('N'))
$dest = Join-Path $work $bundle
$qtpaths = (Get-Command qtpaths.exe -CommandType Application).Source
$bin = & $qtpaths --binaries-dir
$plugins = & $qtpaths --plugin-dir
$objdump = Join-Path $bin 'objdump.exe'
if (!(Test-Path -LiteralPath $objdump)) { throw 'Use an MSYS2 MinGW shell with Qt and binutils in the same prefix.' }

$pending = [System.Collections.Generic.Queue[string]]::new()
$seen = @{}
function Copy-EmbWaveBinary([string]$source, [string]$name) {
    if ($seen.ContainsKey($name)) { return }
    $target = Join-Path $dest $name
    New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
    Copy-Item -LiteralPath $source -Destination $target -Force
    $seen[$name] = $true
    $pending.Enqueue($target)
}

foreach ($arch in 'linux-arm64','linux-x86_64') {
    $source = Join-Path $BuildDir "collectors\$arch\embwave-collector"
    if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing $source. Build the managed collector for each architecture first." }
    $elf = [System.IO.File]::ReadAllBytes($source)
    $strings = [Text.Encoding]::ASCII.GetString($elf)
    $machine = if ($arch -eq 'linux-arm64') {183} else {62}
    if ($elf.Length -lt 64 -or [BitConverter]::ToUInt32($elf,0) -ne 0x464c457f -or
            $elf[4] -ne 2 -or $elf[5] -ne 1 -or [BitConverter]::ToUInt16($elf,18) -ne $machine -or
            !$strings.Contains("embwave-collector $($program.VersionInfo.FileVersion)`0") -or
            !$strings.Contains('--managed') -or !$strings.Contains("--watch"+[char]0) -or
            !$strings.Contains('--point') -or !$strings.Contains('LOCALS ') -or !$strings.Contains('libdw.so.1') -or
            !$strings.Contains('GROUP ') -or !$strings.Contains('SLOTS ') -or
            !$strings.Contains('--watch-info') -or !$strings.Contains('EWF1') -or
            !$strings.Contains('--watch-run') -or !$strings.Contains('process_diagnostics') -or
            !$strings.Contains('monotonic_raw_ns')) { throw "Wrong architecture or incompatible collector in $source" }
    $folder = Join-Path $dest "collectors\$arch"
    New-Item -ItemType Directory -Path $folder -Force | Out-Null
    Copy-Item -LiteralPath $source -Destination (Join-Path $folder 'embwave-collector') -Force
}
Copy-EmbWaveBinary $program.FullName 'EmbWave.exe'
foreach ($plugin in 'platforms\qwindows.dll', 'styles\qmodernwindowsstyle.dll') {
    $path = Join-Path $plugins $plugin
    if ($plugin.StartsWith('platforms') -or (Test-Path -LiteralPath $path)) {
        Copy-EmbWaveBinary $path $plugin
    }
}
while ($pending.Count -gt 0) {
    $path = $pending.Dequeue()
    # Use a relative path because some objdump builds cannot decode Unicode parents.
    Push-Location -LiteralPath $dest
    try { $output = & $objdump -p (Resolve-Path -LiteralPath $path -Relative) }
    finally { Pop-Location }
    if ($LASTEXITCODE -ne 0 -or !($output -match 'file format pei-x86-64')) {
        throw "Expected an x86_64 Windows binary: $path"
    }
    foreach ($line in $output) {
        if ($line -match 'DLL Name:\s+([\w.+-]+\.dll)\s*$') {
            $name = $Matches[1]
            $file = Join-Path $bin $name
            if (Test-Path -LiteralPath $file -PathType Leaf) {
                Copy-EmbWaveBinary $file $name
            }
        }
    }
}
Set-Content -LiteralPath (Join-Path $dest 'qt.conf') -Value "[Paths]$([Environment]::NewLine)Plugins=." -Encoding ascii

& (Join-Path $PSScriptRoot 'collect-notices.ps1') -Stage $dest -BuildDir $BuildDir
foreach ($name in 'LICENSE', 'docs/user-guide.md', 'docs/compatibility.md', 'examples/watch_signals.cpp', 'examples/point_pipeline.cpp', 'examples/point_locals.cpp', 'examples/point_multi.cpp', 'examples/point_frames.cpp') {
    $file = Join-Path $dest $name
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $file))
    Copy-Item -LiteralPath (Join-Path $root $name) -Destination $file
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'verify-portable.ps1') -Destination $dest
$entries = foreach ($item in Get-ChildItem -LiteralPath $dest -File -Recurse -Force | Sort-Object FullName) {
    $hash = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $hash + '  ' + $item.FullName.Substring($dest.Length + 1).Replace('\','/')
}
[IO.File]::WriteAllLines((Join-Path $dest 'SHA256SUMS'), [string[]]$entries, [Text.UTF8Encoding]::new($false))

# Test the actual ZIP, including extraction under a non-ASCII parent with spaces.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$tempZip = Join-Path $work "$bundle.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($dest, $tempZip, [IO.Compression.CompressionLevel]::Optimal, $true)
$extracted = Join-Path $work ("verify " + [char]0x4e2d + [char]0x6587)
[IO.Compression.ZipFile]::ExtractToDirectory($tempZip, $extracted)
& (Join-Path $PSScriptRoot 'verify-portable.ps1') -Directory (Join-Path $extracted $bundle)
$sha = (Get-FileHash -LiteralPath $tempZip -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllLines("$tempZip.sha256", [string[]]@("$sha  $bundle.zip"), [Text.Encoding]::ASCII)
foreach ($path in $dest, $tempZip, "$tempZip.sha256") {
    Move-Item -LiteralPath $path -Destination $OutputDir
}
# Only remove this invocation's disposable verification directory.
$resolved = (Get-Item -LiteralPath $work).FullName
if ((Split-Path -Parent $resolved) -ne $OutputDir -or (Split-Path -Leaf $resolved) -notmatch '^\.stage-[0-9a-f]{32}$') {
    throw 'Unexpected scratch directory'
}
Remove-Item -LiteralPath $resolved -Recurse -Force
Write-Output "Verified $zip ($($seen.Count) Windows binaries). SHA256 $sha"
