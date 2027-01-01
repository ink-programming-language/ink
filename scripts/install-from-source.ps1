[CmdletBinding()]
param(
    [string]$Version = "",
    [string]$Prefix = "",
    [string]$InkHome = "",
    [string]$BuildDir = "",
    [ValidateSet("Release", "RelWithDebInfo", "Debug", "MinSizeRel")]
    [string]$Config = "Release",
    [ValidateSet("shipping", "development", "debug")]
    [string]$BuildMode = "shipping",
    [string]$Generator = "",
    [string]$Arch = "x64",
    [int]$Jobs = 0,
    [switch]$DisableLld,
    [switch]$EnableClangImport,
    [switch]$NoPath,
    [switch]$SkipSubmodules,
    [switch]$SkipVerify,
    [switch]$CleanBuild,
    [switch]$Uninstall,
    [switch]$Help
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host @"
Ink Toolchain One-Click Source Installer (Windows)

Usage:
  .\scripts\install-from-source.ps1 [OPTIONS]

Options:
  -Version <VER>         Toolchain version label (default: read from config.def, e.g. 0.0.2)
  -Prefix <DIR>          Custom install directory (default: %INK_HOME%\toolchains\<ver>-<triple>)
  -InkHome <DIR>         Override INK_HOME directory (default: %INK_HOME% or %USERPROFILE%\.ink)
  -BuildDir <DIR>        CMake build directory (default: <repo>\build-install)
  -Config <CFG>          CMake build config: Release|RelWithDebInfo|Debug|MinSizeRel (default: Release)
  -BuildMode <MODE>      Ink build mode: shipping|development|debug (default: shipping)
  -Generator <GEN>       CMake generator (default: auto-detect Visual Studio 17 2022 or Ninja)
  -Arch <ARCH>           Visual Studio architecture (default: x64)
  -Jobs <N>              Parallel build job count (default: logical processor count)
  -DisableLld            Build without bundled LLD worker (ink-lld-worker)
  -EnableClangImport     Enable libclang header import in ink-ffi
  -NoPath                Do not modify user PATH or INK_HOME environment variables
  -SkipSubmodules        Do not run 'git submodule update --init --recursive'
  -SkipVerify            Skip post-install compile-and-run smoke test
  -CleanBuild            Delete existing BuildDir before configuring
  -Uninstall             Uninstall this version and clean up user PATH
  -Help                  Show this help message
"@
    exit 0
}

function Write-Step {
    param([string]$Message)
    Write-Host "==> $Message" -ForegroundColor Cyan
}

function Get-DefaultInkVersion {
    param([string]$RepoRoot)
    $ConfigDef = Join-Path $RepoRoot "src\include\ink\core\config\config.def"
    if (Test-Path -LiteralPath $ConfigDef) {
        $Content = Get-Content -LiteralPath $ConfigDef -Raw
        if ($Content -match 'INK_CONFIG\(\s*InkVersion\s*,\s*"INK_VERSION"\s*,\s*"([^"]+)"\s*\)') {
            return $Matches[1]
        }
    }
    return "0.0.2"
}

function Normalize-PathEntry {
    param([string]$PathText)
    if ([string]::IsNullOrWhiteSpace($PathText)) {
        return ""
    }
    $Trimmed = $PathText.Trim().Trim('"')
    if ($Trimmed.Length -gt 3) {
        $Trimmed = $Trimmed.TrimEnd('\', '/')
    }
    return $Trimmed
}

function Broadcast-EnvironmentChange {
    $Signature = @"
using System;
using System.Runtime.InteropServices;
public static class InkNativeEnv {
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeoutW(
        IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam,
        uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@
    if (-not ("InkNativeEnv" -as [type])) {
        Add-Type -TypeDefinition $Signature -ErrorAction SilentlyContinue | Out-Null
    }
    if ("InkNativeEnv" -as [type]) {
        $Result = [UIntPtr]::Zero
        [void][InkNativeEnv]::SendMessageTimeoutW([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, "Environment", 0x0002, 5000, [ref]$Result)
    }
}

function Update-UserPath {
    param(
        [string]$BinDir,
        [switch]$Remove
    )
    $NormalizedTarget = Normalize-PathEntry $BinDir
    if ([string]::IsNullOrEmpty($NormalizedTarget)) {
        return
    }
    $EnvKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("Environment", $true)
    if ($null -eq $EnvKey) {
        throw "Failed to open HKCU:\Environment registry key."
    }
    try {
        $RawPath = $EnvKey.GetValue("Path", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $Entries = New-Object System.Collections.Generic.List[string]
        $Found = $false
        if (-not [string]::IsNullOrEmpty($RawPath)) {
            foreach ($Part in ($RawPath -split ';')) {
                $Clean = $Part.Trim()
                if ([string]::IsNullOrEmpty($Clean)) {
                    continue
                }
                if ((Normalize-PathEntry $Clean).Equals($NormalizedTarget, [System.StringComparison]::OrdinalIgnoreCase)) {
                    $Found = $true
                    if (-not $Remove) {
                        $Entries.Add($Clean)
                    }
                }
                else {
                    $Entries.Add($Clean)
                }
            }
        }
        if ($Remove) {
            if ($Found) {
                $NewPath = ($Entries -join ';')
                $EnvKey.SetValue("Path", $NewPath, [Microsoft.Win32.RegistryValueKind]::ExpandString)
            }
        }
        else {
            if (-not $Found) {
                $Entries.Add($NormalizedTarget)
                $NewPath = ($Entries -join ';')
                $EnvKey.SetValue("Path", $NewPath, [Microsoft.Win32.RegistryValueKind]::ExpandString)
            }
        }
    }
    finally {
        $EnvKey.Close()
    }

    # Update current session PATH as well
    $CurrentParts = @($env:PATH -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if ($Remove) {
        $env:PATH = (@($CurrentParts | Where-Object { -not (Normalize-PathEntry $_).Equals($NormalizedTarget, [System.StringComparison]::OrdinalIgnoreCase) }) -join ';')
    }
    elseif (-not ($CurrentParts | Where-Object { (Normalize-PathEntry $_).Equals($NormalizedTarget, [System.StringComparison]::OrdinalIgnoreCase) })) {
        $env:PATH = "$NormalizedTarget;$env:PATH"
    }
}

function Set-UserInkHomeIfNeeded {
    param(
        [string]$HomeDir,
        [bool]$Force
    )
    $EnvKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("Environment", $true)
    if ($null -eq $EnvKey) {
        throw "Failed to open HKCU:\Environment registry key."
    }
    try {
        $Existing = $EnvKey.GetValue("INK_HOME", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        if ($Force -or [string]::IsNullOrWhiteSpace($Existing)) {
            $EnvKey.SetValue("INK_HOME", $HomeDir, [Microsoft.Win32.RegistryValueKind]::String)
        }
    }
    finally {
        $EnvKey.Close()
    }
    if ($Force -or [string]::IsNullOrWhiteSpace($env:INK_HOME)) {
        $env:INK_HOME = $HomeDir
    }
}

function Require-Command {
    param([string]$Name, [string]$Hint)
    $Cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($null -eq $Cmd) {
        throw "Required tool '$Name' was not found on PATH. $Hint"
    }
    return $Cmd.Source
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($Version)) {
    $Version = Get-DefaultInkVersion -RepoRoot $RepoRoot
}

$ExplicitInkHome = -not [string]::IsNullOrWhiteSpace($InkHome)
if ([string]::IsNullOrWhiteSpace($InkHome)) {
    if (-not [string]::IsNullOrWhiteSpace($env:INK_HOME)) {
        $InkHome = $env:INK_HOME
    }
    else {
        $InkHome = Join-Path $env:USERPROFILE ".ink"
    }
}
$InkHome = [System.IO.Path]::GetFullPath($InkHome)

if ($Uninstall) {
    Write-Step "Uninstalling Ink $Version..."
    $RemovedAny = $false
    if (-not [string]::IsNullOrWhiteSpace($Prefix)) {
        $TargetDir = [System.IO.Path]::GetFullPath($Prefix)
        if (Test-Path -LiteralPath $TargetDir) {
            if (-not $NoPath) {
                Update-UserPath -BinDir (Join-Path $TargetDir "bin") -Remove
            }
            Remove-Item -LiteralPath $TargetDir -Recurse -Force
            Write-Host "Removed $TargetDir"
            $RemovedAny = $true
        }
    }
    else {
        $ToolchainsDir = Join-Path $InkHome "toolchains"
        if (Test-Path -LiteralPath $ToolchainsDir) {
            $Matches = Get-ChildItem -LiteralPath $ToolchainsDir -Directory -Filter "$Version-*" -ErrorAction SilentlyContinue
            foreach ($Dir in $Matches) {
                if (-not $NoPath) {
                    Update-UserPath -BinDir (Join-Path $Dir.FullName "bin") -Remove
                }
                Remove-Item -LiteralPath $Dir.FullName -Recurse -Force
                Write-Host "Removed $($Dir.FullName)"
                $RemovedAny = $true
            }
        }
    }
    if (-not $NoPath) {
        Broadcast-EnvironmentChange
    }
    if (-not $RemovedAny) {
        Write-Host "No matching Ink $Version installation was found."
    }
    else {
        Write-Host "Ink $Version uninstalled." -ForegroundColor Green
    }
    exit 0
}

$CmakeExe = Require-Command -Name "cmake" -Hint "Install CMake 3.24+ from https://cmake.org/download/."
$PythonCmd = Get-Command "python" -ErrorAction SilentlyContinue
if ($null -eq $PythonCmd) {
    $PythonCmd = Get-Command "python3" -ErrorAction SilentlyContinue
}
if ($null -eq $PythonCmd) {
    throw "Required tool 'python' (3.10+) was not found on PATH."
}
$PythonExe = $PythonCmd.Source

if (-not $SkipSubmodules) {
    $RequiredSubmodules = @(
        (Join-Path $RepoRoot "src\third_party\llvm\llvm\CMakeLists.txt"),
        (Join-Path $RepoRoot "src\third_party\spdlog\CMakeLists.txt"),
        (Join-Path $RepoRoot "src\third_party\utf8proc\CMakeLists.txt")
    )
    $MissingSubmodule = $false
    foreach ($PathCheck in $RequiredSubmodules) {
        if (-not (Test-Path -LiteralPath $PathCheck)) {
            $MissingSubmodule = $true
            break
        }
    }
    if ($MissingSubmodule) {
        $GitExe = Require-Command -Name "git" -Hint "Install Git to initialize third-party submodules."
        Write-Step "Initializing third-party git submodules..."
        & $GitExe -C $RepoRoot submodule update --init --recursive
        if ($LASTEXITCODE -ne 0) {
            throw "git submodule update failed with exit code $LASTEXITCODE"
        }
    }
}

if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $RepoRoot "build-install"
}
else {
    $BuildDir = [System.IO.Path]::GetFullPath($BuildDir)
}

if ($CleanBuild -and (Test-Path -LiteralPath $BuildDir)) {
    Write-Step "Cleaning existing build directory: $BuildDir"
    Remove-Item -LiteralPath $BuildDir -Recurse -Force
}

if ($Jobs -le 0) {
    $Jobs = [Math]::Max(1, [Environment]::ProcessorCount)
}

$EnableLldValue = if ($DisableLld) { "OFF" } else { "ON" }
$EnableClangValue = if ($EnableClangImport) { "ON" } else { "OFF" }

$ConfigureArgs = @(
    "-S", $RepoRoot,
    "-B", $BuildDir,
    "-DBUILD_TESTING=OFF",
    "-DINK_BUILD_MODE=$BuildMode",
    "-DINK_ENABLE_LLD=$EnableLldValue",
    "-DINK_ENABLE_CLANG_IMPORT=$EnableClangValue"
)

if ([string]::IsNullOrWhiteSpace($Generator)) {
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    $FoundVs = $false
    if (Test-Path -LiteralPath $VsWhere) {
        $VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($VsPath)) {
            $FoundVs = $true
        }
    }
    if ($FoundVs) {
        $ConfigureArgs += @("-G", "Visual Studio 17 2022", "-A", $Arch)
    }
    elseif (Get-Command "ninja" -ErrorAction SilentlyContinue) {
        $ConfigureArgs += @("-G", "Ninja", "-DCMAKE_BUILD_TYPE=$Config")
    }
    else {
        $ConfigureArgs += @("-G", "Visual Studio 17 2022", "-A", $Arch)
    }
}
else {
    $ConfigureArgs += @("-G", $Generator)
    if ($Generator -match "^Visual Studio") {
        $ConfigureArgs += @("-A", $Arch)
    }
    else {
        $ConfigureArgs += @("-DCMAKE_BUILD_TYPE=$Config")
    }
}

Write-Step "Configuring Ink $Version ($Config, mode=$BuildMode, LLD=$EnableLldValue)..."
& $CmakeExe @ConfigureArgs
if ($LASTEXITCODE -ne 0) {
    throw "CMake configuration failed with exit code $LASTEXITCODE"
}

Write-Step "Building Ink toolchain and runtime library (jobs=$Jobs)..."
& $CmakeExe --build $BuildDir --config $Config --target ink_toolchain --parallel $Jobs
if ($LASTEXITCODE -ne 0) {
    throw "CMake build failed with exit code $LASTEXITCODE"
}

$StageRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("ink-stage-" + [Guid]::NewGuid().ToString("N"))
$StageDir = Join-Path $StageRoot "toolchain"
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null

try {
    $StageArgs = @(
        (Join-Path $RepoRoot "scripts\package_release.py"),
        "stage",
        "--build-dir", $BuildDir,
        "--stage-dir", $StageDir,
        "--version", $Version,
        "--config", $Config
    )
    if ($SkipVerify) {
        $StageArgs += "--skip-verify"
    }

    Write-Step "Installing Ink components and building standard library sysroot..."
    & $PythonExe @StageArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Staging failed with exit code $LASTEXITCODE"
    }

    $MetadataFile = Join-Path $StageDir "share\ink\release_metadata.json"
    if (-not (Test-Path -LiteralPath $MetadataFile)) {
        throw "Missing staged metadata file: $MetadataFile"
    }
    $Meta = Get-Content -LiteralPath $MetadataFile -Raw | ConvertFrom-Json
    $Triple = $Meta.target_triple
    $ToolchainName = "$Version-$Triple"

    $RegisterWithInkup = $false
    if ([string]::IsNullOrWhiteSpace($Prefix)) {
        $InstallDir = Join-Path (Join-Path $InkHome "toolchains") $ToolchainName
        $RegisterWithInkup = $true
    }
    else {
        $InstallDir = [System.IO.Path]::GetFullPath($Prefix)
    }

    Write-Step "Installing Ink $Version ($Triple) to $InstallDir..."
    $InstallParent = Split-Path -Path $InstallDir -Parent
    if (-not [string]::IsNullOrWhiteSpace($InstallParent)) {
        New-Item -ItemType Directory -Path $InstallParent -Force | Out-Null
    }
    if (Test-Path -LiteralPath $InstallDir) {
        Remove-Item -LiteralPath $InstallDir -Recurse -Force
    }
    Copy-Item -LiteralPath $StageDir -Destination $InstallDir -Recurse -Force

    if ($RegisterWithInkup) {
        $InkupExe = Join-Path $InstallDir "bin\inkup.exe"
        if (Test-Path -LiteralPath $InkupExe) {
            & $InkupExe --ink-home $InkHome default $ToolchainName | Out-Null
            if ($LASTEXITCODE -ne 0) {
                throw "inkup default '$ToolchainName' failed with exit code $LASTEXITCODE"
            }
        }
    }

    $BinDir = Join-Path $InstallDir "bin"
    if (-not $NoPath) {
        Write-Step "Configuring user environment variables (PATH, INK_HOME)..."
        Update-UserPath -BinDir $BinDir
        Set-UserInkHomeIfNeeded -HomeDir $InkHome -Force:$ExplicitInkHome
        Broadcast-EnvironmentChange
    }

    Write-Host ""
    Write-Host "Ink $Version ($Triple) installed successfully!" -ForegroundColor Green
    Write-Host "  Install Dir : $InstallDir"
    Write-Host "  Bin Dir     : $BinDir"
    Write-Host "  Sysroot     : $(Join-Path $InstallDir "lib\ink\sysroot\$Triple")"
    if ($RegisterWithInkup) {
        Write-Host "  INK_HOME    : $InkHome (default toolchain: $ToolchainName)"
    }
    if (-not $NoPath) {
        Write-Host "  Environment : Added '$BinDir' to User PATH (restart open terminals to pick up changes)"
    }
    Write-Host ""
    Write-Host "Try running:"
    Write-Host "  ink --version"
    Write-Host "  inkc --version"
    Write-Host "  ink-lsp --version"
    Write-Host "  inkup show"
}
finally {
    if (Test-Path -LiteralPath $StageRoot) {
        Remove-Item -LiteralPath $StageRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
