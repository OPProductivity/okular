# SPDX-License-Identifier: CC0-1.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $WorkDir,
    [switch] $PreflightOnly,
    [switch] $InstallPrerequisites,
    [switch] $Status,
    [string] $PopplerCacheDir
)

$ErrorActionPreference = 'Stop'
if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'X64') {
    throw 'The Windows Craft build targets x64 Windows.'
}

$root = [IO.Path]::GetFullPath($WorkDir)
if ($Status) {
    $journal = Join-Path $root 'build-stages.json'
    if (!(Test-Path -LiteralPath $journal)) { throw "No build stages recorded in $root yet." }
    (Get-Content -LiteralPath $journal -Raw | ConvertFrom-Json).PSObject.Properties |
        ForEach-Object {
            $stage = $_.Value
            $elapsed = if ($stage.status -eq 'running') {
                ([DateTimeOffset]::UtcNow - [DateTimeOffset]$stage.started).TotalSeconds
            } else { $stage.seconds }
            [pscustomobject]@{ Stage = $_.Name; Status = $stage.status; Attempt = $stage.attempt
                Seconds = [math]::Round($elapsed, 1); Error = $stage.error }
        } | Format-Table -AutoSize
    return
}
$source = Split-Path -Parent $PSScriptRoot
$required = @(
    'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
    'Microsoft.VisualStudio.Component.VC.ATL',
    'Microsoft.VisualStudio.Component.Windows11SDK.26100'
)
$vsInstaller = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer'

function Find-Python {
    $paths = @(Get-Command python.exe -CommandType Application -All -ErrorAction SilentlyContinue |
        Where-Object { $_.Source -notmatch '[\\/]Microsoft[\\/]WindowsApps[\\/]' } |
        ForEach-Object Source)
    $launcher = Get-Command py.exe -CommandType Application -ErrorAction SilentlyContinue
    if ($launcher -and $launcher.Source -notmatch '[\\/]Microsoft[\\/]WindowsApps[\\/]') {
        $resolved = & $launcher.Source -3.13 -c 'import sys; print(sys.executable)' 2>$null
        if ($LASTEXITCODE -eq 0) { $paths += $resolved }
    }
    $paths += Join-Path $env:LOCALAPPDATA 'Programs\Python\Python313\python.exe'
    foreach ($path in $paths | Select-Object -Unique) {
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            & $path -c 'import sys,struct; sys.exit(not (sys.version_info >= (3,13) and struct.calcsize("P") == 8))' 2>$null
            if ($LASTEXITCODE -eq 0) { return $path }
        }
    }
}

function Find-Git {
    $git = Get-Command git.exe -CommandType Application -ErrorAction SilentlyContinue
    if ($git) { return $git.Source }
    foreach ($base in @($env:ProgramFiles, (Join-Path $env:LOCALAPPDATA 'Programs'))) {
        $path = Join-Path $base 'Git\cmd\git.exe'
        if (Test-Path -LiteralPath $path -PathType Leaf) { return $path }
    }
}

function Find-VisualStudio([string[]] $Components) {
    $vswhere = Join-Path $vsInstaller 'vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $query = @('-latest', '-products', '*', '-version', '[17.0,18.0)', '-property', 'installationPath')
        if ($Components.Count) { $query += @('-requires') + $Components }
        return (& $vswhere @query | Select-Object -First 1)
    }
}

$python = Find-Python
$git = Find-Git
$visualStudio = Find-VisualStudio $required
if ($InstallPrerequisites) {
    if (!$git -or !$python) {
        $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
        if (!$winget) { throw 'Install Windows App Installer to use WinGet, or install Git and Python from the build guide.' }
        $ids = @()
        if (!$git) { $ids += 'Git.Git' }
        if (!$python) { $ids += 'Python.Python.3.13' }
        foreach ($id in $ids) {
            & $winget.Source install --id $id --exact --source winget --accept-package-agreements --accept-source-agreements
            if ($LASTEXITCODE) { throw "WinGet failed installing $id (exit $LASTEXITCODE)." }
        }
        $git = Find-Git
        $python = Find-Python
    }
    if (!$visualStudio) {
        $setupDir = "$root-setup"
        $null = New-Item -ItemType Directory -Force -Path $setupDir
        $bootstrap = Join-Path $setupDir 'vs_BuildTools.exe'
        $current = Find-VisualStudio @()
        $arguments = @('--passive', '--norestart')
        if ($current) {
            $bootstrap = Join-Path $vsInstaller 'setup.exe'
            $arguments = @('modify', '--installPath', ('"{0}"' -f $current)) + $arguments
        } else {
            Invoke-WebRequest -UseBasicParsing -Uri 'https://aka.ms/vs/17/release/vs_BuildTools.exe' -OutFile $bootstrap
            $arguments += '--wait'
        }
        $signature = Get-AuthenticodeSignature -LiteralPath $bootstrap
        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch '(^|, )CN=Microsoft Corporation(,|$)') {
            throw 'The Visual Studio installer did not pass Microsoft publisher verification.'
        }
        foreach ($component in $required) { $arguments += @('--add', $component) }
        $process = Start-Process -FilePath $bootstrap -ArgumentList $arguments -Verb RunAs -Wait -PassThru
        if ($process.ExitCode -notin 0,3010) { throw "Visual Studio setup returned $($process.ExitCode)." }
        if ($process.ExitCode -eq 3010) { Write-Warning 'Setup requested a restart. The build preflight will check whether the toolchain is ready.' }
        $visualStudio = Find-VisualStudio $required
    }
}

if (!$git -or !$python -or !$visualStudio) {
    if (!$git) { Write-Host 'Missing Git for Windows.' }
    if (!$python) { Write-Host 'Missing working x64 Python 3.13 or newer. The Microsoft Store alias is ignored.' }
    if (!$visualStudio) { Write-Host 'Missing Visual Studio 2022 x64/x86 C++ tools, v143 ATL, or Windows 11 SDK 26100.' }
    throw 'Rerun with -InstallPrerequisites or see docs/windows-craft-build.md for manual setup.'
}

$vcvars = Join-Path $visualStudio 'VC\Auxiliary\Build\vcvars64.bat'
$builder = Join-Path $source 'scripts\windows-craft-build.py'
$buildArgs = @('-B', $builder, '--work-dir', $root, '--vcvars', $vcvars)
if ($PreflightOnly) { $buildArgs += '--preflight-only' }
if ($PopplerCacheDir) { $buildArgs += @('--poppler-cache-dir', $PopplerCacheDir) }
Write-Host "Workspace $root. Build logs and build-stages.json are saved there. Rerun the same command to resume."
$previousPath = $env:PATH
try {
    $env:PATH = "$(Split-Path -Parent $git);$previousPath"
    & $python @buildArgs
    $buildStatus = $LASTEXITCODE
} finally {
    $env:PATH = $previousPath
}
exit $buildStatus
