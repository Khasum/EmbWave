# Create a Windows Sandbox configuration. Never execute the package on the host.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateNotNullOrEmpty()][string]$Directory
)
$ErrorActionPreference = 'Stop'
$package = Get-Item -LiteralPath $Directory -Force
if ($package -isnot [IO.DirectoryInfo] -or !$package.Parent -or
    $package.FullName -notmatch '^[A-Za-z]:\\' -or $package.FullName.Contains('%')) {
    throw 'Choose a local, extracted package directory with no environment variables.'
}
$root = $package.FullName.TrimEnd('\')
foreach ($protected in @($env:USERPROFILE, [Environment]::GetFolderPath('DesktopDirectory'),
                          $env:SystemRoot, $env:TEMP, $PSScriptRoot)) {
    if ($protected -and ($protected.TrimEnd('\') + '\').StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Do not share a host profile, desktop, system, temp or project directory.'
    }
}
if (!(Test-Path -LiteralPath (Join-Path $root 'SHA256SUMS') -PathType Leaf)) {
    throw 'Choose the unpacked directory containing SHA256SUMS.'
}
# Reject junctions and links without walking their targets.
function Assert-EmbWaveSandboxTree([IO.DirectoryInfo]$Folder) {
    foreach ($item in $Folder.EnumerateFileSystemInfos()) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Link in package: $($item.Name)" }
        if ($item -is [IO.DirectoryInfo]) { Assert-EmbWaveSandboxTree $item }
    }
}
if ($package.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Use a package directory without links.' }
Assert-EmbWaveSandboxTree $package
# Only the repository copy runs on the host. Never share unlisted host files.
& (Join-Path $PSScriptRoot 'verify-portable.ps1') -Directory $root -NoLaunch | Write-Verbose

[xml]$config = @'
<Configuration>
  <Networking>Disable</Networking>
  <ClipboardRedirection>Disable</ClipboardRedirection>
  <PrinterRedirection>Disable</PrinterRedirection>
  <AudioInput>Disable</AudioInput>
  <VideoInput>Disable</VideoInput>
  <MappedFolders>
    <MappedFolder>
      <HostFolder>package</HostFolder>
      <SandboxFolder>C:\EmbWave</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -NoExit -File C:\EmbWave\verify-portable.ps1</Command>
  </LogonCommand>
</Configuration>
'@
$config.Configuration.MappedFolders.MappedFolder.HostFolder = $root
$file = Join-Path ([IO.Path]::GetTempPath()) ('EmbWave-' + [guid]::NewGuid().ToString('N') + '.wsb')
$config.Save($file)
Write-Output $file
