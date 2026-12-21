# Build a local, self-contained Windows demo from a single MSYS2 MinGW prefix.
# Run after a Release build. Keep the generated dist directory out of Git.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dest = Join-Path $root 'dist\EmbWave-M1'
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

Copy-EmbWaveBinary (Join-Path $root 'build\EmbWave.exe') 'EmbWave.exe'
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
    if ($LASTEXITCODE -ne 0) { throw "Failed to inspect $path" }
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

# Launch the actual Windows platform backend without a visible window or user preferences.
$previous = @{}
try {
    foreach ($item in 'PATH', 'QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QT_QPA_PLATFORM') {
        $previous[$item] = [Environment]::GetEnvironmentVariable($item, 'Process')
        [Environment]::SetEnvironmentVariable($item, $null, 'Process')
    }
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $proc = Start-Process -FilePath (Join-Path $dest 'EmbWave.exe') -WorkingDirectory $dest -ArgumentList '--smoke-test' -WindowStyle Hidden -PassThru
    if (!$proc.WaitForExit(15000)) {
        $proc.Kill()
        throw 'Smoke test timed out.'
    }
    if ($proc.ExitCode -ne 0) { throw "Smoke test failed ($($proc.ExitCode))" }
}
finally {
    foreach ($item in $previous.Keys) {
        [Environment]::SetEnvironmentVariable($item, $previous[$item], 'Process')
    }
}
Write-Output "Verified $dest ($($seen.Count) binaries)"
