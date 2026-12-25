# Generate a portable-package inventory from the actual UCRT64 installation.
# Run once per fresh stage, after copying the app, both collectors and all DLLs.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $Stage,
    [string] $BuildDir
)
$ErrorActionPreference = 'Stop'
if (!$BuildDir) { $BuildDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'build' }
$Stage = (Get-Item -LiteralPath $Stage).FullName
$BuildDir = (Get-Item -LiteralPath $BuildDir).FullName
foreach ($name in 'licenses', 'THIRD-PARTY.md') {
    if (Test-Path -LiteralPath (Join-Path $Stage $name)) { throw "Use a new stage without $name." }
}
$bin = Split-Path -Parent (Get-Command qtpaths.exe -CommandType Application).Source
$prefix = Split-Path -Parent $bin
$msys = Split-Path -Parent $prefix
$db = Join-Path $msys 'var/lib/pacman/local'
$readelf = Join-Path $bin 'readelf.exe'
if ((Split-Path -Leaf $prefix) -ne 'ucrt64' -or !(Test-Path -LiteralPath $db -PathType Container)) {
    throw 'This inventory requires MSYS2 UCRT64 and its local pacman database.'
}
function Assert-EmbWaveSource([string]$staged, [string]$original) {
    if (!(Test-Path -LiteralPath $original -PathType Leaf)) {
        throw "Unknown staged binary with no corresponding local build or package file: $staged"
    }
    if ((Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $original -Algorithm SHA256).Hash) {
        throw "Staged binary differs from its build or MSYS2 source: $staged"
    }
}
function Get-EmbWaveField([string]$desc, [string]$field) {
    $value = [regex]::Match($desc, "(?m)^%$field%[ \t]*\r?\n([^\r\n]+)").Groups[1].Value
    if (!$value) { throw "Missing pacman field $field." }
    return $value
}
$copies = @{}
function Add-EmbWaveNotice([string]$src, [string]$dest) {
    if ($dest -match '(^|/)\.\.?(/|$)|[:\\]|^/' -or $copies.ContainsKey($dest)) {
        throw "Unsafe or duplicate notice path: $dest"
    }
    if (!(Test-Path -LiteralPath $src -PathType Leaf) -or !(Get-Item -LiteralPath $src).Length) {
        throw "Missing or empty attribution material: $src"
    }
    $copies[$dest] = $src
}

# Resolve the owner of each staged binary. Do not infer package names from SONAMEs.
$wanted = @{}
foreach ($item in Get-ChildItem -LiteralPath $Stage -File -Recurse -Force) {
    $rel = $item.FullName.Substring($Stage.Length + 1).Replace('\','/')
    if ($rel -eq 'EmbWave.exe' -or $rel -match '^collectors/linux-(arm64|x86_64)/embwave-collector$') { continue }
    if ($rel -match '^[\w.+-]+\.dll$') { $key = "ucrt64/bin/$rel" }
    elseif ($rel -match '^(platforms|styles)/[\w.+-]+\.dll$') { $key = "ucrt64/share/qt6/plugins/$rel" }
    else {
        $stream = $item.OpenRead()
        try { $magic = $stream.ReadByte() * 256 + $stream.ReadByte() }
        finally { $stream.Dispose() }
        if ($rel -match '\.(dll|exe|so(\..*)?|sys|pyd|a|lib)$' -or $magic -in 0x4d5a,0x7f45) {
            throw "Unexpected binary in the portable package: $rel"
        }
        continue
    }
    Assert-EmbWaveSource $item.FullName (Join-Path $msys $key)
    $wanted[$key] = $rel
}
Assert-EmbWaveSource (Join-Path $Stage 'EmbWave.exe') (Join-Path $BuildDir 'EmbWave.exe')
$packages = @{}
$packagePrefix = 'mingw-w64-ucrt-x86_64-'
foreach ($dir in Get-ChildItem -LiteralPath $db -Directory -Filter "$packagePrefix*") {
    $files = [IO.File]::ReadAllLines((Join-Path $dir.FullName 'files'))
    $members = @($files.Where({ $wanted.ContainsKey($_) }))
    $desc = [IO.File]::ReadAllText((Join-Path $dir.FullName 'desc'))
    $name = (Get-EmbWaveField $desc 'NAME').Substring($packagePrefix.Length)
    if (!$members.Count -and $name -notin 'crt','headers') { continue }
    $version = Get-EmbWaveField $desc 'VERSION'
    $base = Get-EmbWaveField $desc 'BASE'
    $url = Get-EmbWaveField $desc 'URL'
    $license = (Get-EmbWaveField $desc 'LICENSE') -replace '^spdx:',''
    $artifacts = foreach ($member in $members) {
        $wanted[$member]
        $wanted.Remove($member)
    }
    if ($name -eq 'crt') { $artifacts = 'MinGW-w64 startup and runtime support' }
    if ($name -eq 'headers') { $artifacts = 'MinGW-w64 headers used for the native build' }
    if ($name -eq 'qt6-base') { $artifacts = @($artifacts) + 'libQt6EntryPoint.a (static)' }
    $root = "ucrt64/share/licenses/$name/"
    # Include nested files, in particular gettext-runtime/intl/COPYING.LIB.
    $notices = @($files.Where({ $_.StartsWith($root) -and !$_.EndsWith('/') }))
    if ($name -eq 'icu') {
        $notices = @($files.Where({ $_ -match '^ucrt64/share/icu/[^/]+/LICENSE$' }))
        $root = 'ucrt64/share/icu/'
    }
    if (!$notices.Count) { throw "No license files for $name $version. Review this package." }
    foreach ($notice in $notices) {
        Add-EmbWaveNotice (Join-Path $msys $notice) "$name/$($notice.Substring($root.Length))"
    }
    if ($name -eq 'qt6-base') {
        $spdx = @($files.Where({ $_ -match '^ucrt64/share/qt6/sbom/qtbase-[\d.]+\.spdx$' }))
        if ($spdx.Count -ne 1) { throw 'Qt Base SPDX inventory missing or ambiguous.' }
        Add-EmbWaveNotice (Join-Path $msys $spdx[0]) 'qt6-base/qtbase.spdx'
    }
    $source = "https://repo.msys2.org/mingw/sources/$base-$version.src.tar.zst"
    $packages[$name] = "| [$name]($url) | $version | $(($artifacts | Sort-Object) -join ', ') | $license | [Notices](licenses/$name/) / [Source]($source) |"
}
if ($wanted.Count) { throw "Missing pacman owner: $($wanted.Values -join ', ')" }
foreach ($required in 'qt6-base','libssh2','gcc-libs','crt','headers','gettext-runtime','icu','freetype') {
    if (!$packages.ContainsKey($required)) { throw "Missing expected package: $required" }
}
foreach ($notice in 'qt6-base/LGPL-3.0-only.txt','qt6-base/GPL-3.0-only.txt','qt6-base/BSD-3-Clause.txt',
                   'gcc-libs/COPYING.RUNTIME','gcc-libs/COPYING3','gettext-runtime/intl/COPYING.LIB','freetype/FTL.TXT') {
    if (!$copies.ContainsKey($notice)) { throw "Missing expected license: $notice" }
}

# The pinned Protobuf Lite runtime is linked statically and has no staged DLL.
$cache = [IO.File]::ReadAllText((Join-Path $BuildDir 'CMakeCache.txt'))
$protobuf = [regex]::Match($cache, '(?m)^protobuf_SOURCE_DIR:STATIC=([^\r\n]+)').Groups[1].Value
$link = Select-String -LiteralPath (Join-Path $BuildDir 'build.ninja') -Pattern '^build EmbWave\.exe:' -CaseSensitive
if (!$protobuf -or !$link -or $link.Line -notmatch 'protobuf-build/libprotobuf-lite\.a\b' -or
    $link.Line -notmatch 'libQt6EntryPoint\.a\b') {
    throw 'Expected a Ninja build with bundled static Protobuf Lite and Qt6EntryPoint. Review the link inputs.'
}
$header = [IO.File]::ReadAllText((Join-Path $protobuf 'src/google/protobuf/stubs/common.h'))
if ($header -notmatch '(?m)^#define GOOGLE_PROTOBUF_VERSION 3021012\b') {
    throw 'Recheck the license inventory for this Protobuf version. Expected v21.12.'
}
foreach ($file in 'LICENSE','third_party/utf8_range/LICENSE') {
    Add-EmbWaveNotice (Join-Path $protobuf $file) "protobuf/$file"
}

$lines = [Collections.Generic.List[string]]::new()
$lines.Add('# EmbWave third-party notices')
$lines.Add('')
$lines.Add('This inventory describes the staged Windows x64 build. Project licensing does not replace the licenses of its dependencies. The version column includes the MSYS2 package release. License metadata covers entire packages and may include alternatives, tools or modules that are not distributed here.')
$lines.Add('')
$lines.Add('## Windows dependencies')
$lines.Add('')
$lines.Add('| Upstream | UCRT64 package version | Files or build inputs | Package license metadata | Materials |')
$lines.Add('| --- | --- | --- | --- | --- |')
foreach ($key in ($packages.Keys | Sort-Object)) { $lines.Add($packages[$key]) }
$lines.Add('| [Protobuf Lite](https://github.com/protocolbuffers/protobuf/tree/v21.12) | 3.21.12 | EmbWave.exe (static) | BSD-3-Clause | [License](licenses/protobuf/LICENSE) |')
$lines.Add('')
$lines.Add('The Protobuf source archive also contains [utf8_range](licenses/protobuf/third_party/utf8_range/LICENSE) (MIT). Its notice is provided for completeness.')
$lines.Add('')
$lines.Add('Qt is copyright (C) The Qt Company Ltd. and other contributors. Qt Core, GUI, Widgets, Network and Windows plugins are dynamic components under [LGPL v3](licenses/qt6-base/LGPL-3.0-only.txt) with [GPL v3](licenses/qt6-base/GPL-3.0-only.txt). Compatible replacement DLLs may be substituted. The Qt EntryPoint startup object is included under [BSD-3-Clause](licenses/qt6-base/BSD-3-Clause.txt). See the supplied [Qt Base SPDX document](licenses/qt6-base/qtbase.spdx) for upstream component attributions.')
$lines.Add('')
$lines.Add('For libstdc++ and libgcc see the [GCC Runtime Library Exception](licenses/gcc-libs/COPYING.RUNTIME). For libintl see [LGPL](licenses/gettext-runtime/intl/COPYING.LIB). See [ICU](licenses/icu/) for the Unicode license and additional notices.')
$lines.Add('')
$ft = [IO.File]::ReadAllText((Join-Path $prefix 'include/freetype2/freetype/freetype.h'))
$years = [regex]::Match($ft, 'Copyright \(C\) (\d{4}-\d{4})').Groups[1].Value
if (!$years) { throw 'Review the FreeType attribution year.' }
$lines.Add("Portions of this software are copyright (C) $years The FreeType Project (https://freetype.org). All rights reserved. See the [FreeType Project License](licenses/freetype/FTL.TXT).")
$lines.Add('')
$lines.Add('The MSYS2 package prefix is mingw-w64-ucrt-x86_64-. Source links use the installed package base and version from pacman. Packaging runs offline. Before redistribution, verify access to the corresponding library sources, patches and build recipes for these exact binaries. Windows system libraries and the Windows Universal CRT are supplied by the operating system.')
$lines.Add('')
$lines.Add('## Linux target dependencies')
$lines.Add('')
$lines.Add('These libraries are supplied by the device. The package contains the two EmbWave collectors, not copies of the Linux shared libraries. The table reports the ELF interpreter, direct DT_NEEDED entries and highest imported version per symbol family.')
$lines.Add('')
$lines.Add('| Target | Interpreter | Shared libraries | Imported versions |')
$lines.Add('| --- | --- | --- | --- |')
$oldLocale = $env:LC_ALL
Push-Location -LiteralPath $Stage
try {
    $env:LC_ALL = 'C'
    foreach ($arch in 'arm64','x86_64') {
        $elf = (& $readelf -W -l -d -V "collectors/linux-$arch/embwave-collector") -join "`n"
        if ($LASTEXITCODE) { throw "Cannot read $arch ELF." }
        $loader = [regex]::Match($elf, 'interpreter: ([^]]+)\]').Groups[1].Value
        $needed = [regex]::Matches($elf, '\(NEEDED\)[^\[]+\[([^]]+)\]') | ForEach-Object { $_.Groups[1].Value }
        if (!$loader -or !$needed) { throw "Unexpected ELF or readelf locale for $arch." }
        $abi = foreach ($family in 'GLIBC','GLIBCXX','CXXABI','GCC') {
            $max = [regex]::Matches($elf, "Name: $($family)_([\d.]+)") |
                ForEach-Object { [version]$_.Groups[1].Value } | Sort-Object -Descending | Select-Object -First 1
            if (!$max) { throw "Missing expected $family version in $arch ELF." }
            "$($family)_$max"
        }
        $lines.Add("| linux-$arch | $loader | $($needed -join ', ') | $($abi -join ', ') |")
    }
}
finally {
    $env:LC_ALL = $oldLocale
    Pop-Location
}

foreach ($dest in ($copies.Keys | Sort-Object)) {
    $path = Join-Path $Stage "licenses/$dest"
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $path))
    [IO.File]::Copy($copies[$dest], $path)
}
[IO.File]::WriteAllLines((Join-Path $Stage 'THIRD-PARTY.md'), $lines, [Text.UTF8Encoding]::new($false))
Write-Output "Collected $($copies.Count) third-party files from $($packages.Count) MSYS2 packages and bundled Protobuf sources."
