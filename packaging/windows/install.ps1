[CmdletBinding()]
param(
    [string]$Prefix = "",
    [string]$InkHome = "",
    [switch]$NoPath,
    [switch]$Help
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if ($Help) {
    Write-Host @"
Ink Toolchain Portable Installer (Windows)

Usage:
  .\install.ps1 [OPTIONS]

Options:
  -Prefix <DIR>     Custom install directory (default: %INK_HOME%\toolchains\<ver>-<triple>)
  -InkHome <DIR>    Override INK_HOME directory (default: %INK_HOME% or %USERPROFILE%\.ink)
  -NoPath           Do not modify user PATH or INK_HOME environment variables
  -Help             Show this help message
"@
    exit 0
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
public static class InkPortableEnv {
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeoutW(
        IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam,
        uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@
    if (-not ("InkPortableEnv" -as [type])) {
        Add-Type -TypeDefinition $Signature -ErrorAction SilentlyContinue | Out-Null
    }
    if ("InkPortableEnv" -as [type]) {
        $Result = [UIntPtr]::Zero
        [void][InkPortableEnv]::SendMessageTimeoutW([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, "Environment", 0x0002, 5000, [ref]$Result)
    }
}

function Add-UserPathEntry {
    param([string]$BinDir)
    $NormalizedTarget = Normalize-PathEntry $BinDir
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
                }
                $Entries.Add($Clean)
            }
        }
        if (-not $Found) {
            $Entries.Add($NormalizedTarget)
            $EnvKey.SetValue("Path", ($Entries -join ';'), [Microsoft.Win32.RegistryValueKind]::ExpandString)
        }
    }
    finally {
        $EnvKey.Close()
    }
    $CurrentParts = @($env:PATH -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if (-not ($CurrentParts | Where-Object { (Normalize-PathEntry $_).Equals($NormalizedTarget, [System.StringComparison]::OrdinalIgnoreCase) })) {
        $env:PATH = "$NormalizedTarget;$env:PATH"
    }
}

function Set-UserInkHomeIfNeeded {
    param([string]$HomeDir, [bool]$Force)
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

$BundleRoot = $PSScriptRoot
$MetaPath = Join-Path $BundleRoot "share\ink\release_metadata.json"
if (-not (Test-Path -LiteralPath $MetaPath)) {
    throw "Missing release metadata at $MetaPath"
}
$Meta = Get-Content -LiteralPath $MetaPath -Raw | ConvertFrom-Json
$Version = $Meta.version
$Triple = $Meta.target_triple
$ToolchainName = "$Version-$Triple"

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

$RegisterWithInkup = $false
if ([string]::IsNullOrWhiteSpace($Prefix)) {
    $InstallDir = Join-Path (Join-Path $InkHome "toolchains") $ToolchainName
    $RegisterWithInkup = $true
}
else {
    $InstallDir = [System.IO.Path]::GetFullPath($Prefix)
}

$SameLocation = (Normalize-PathEntry $BundleRoot).Equals((Normalize-PathEntry $InstallDir), [System.StringComparison]::OrdinalIgnoreCase)
if (-not $SameLocation) {
    Write-Host "==> Installing Ink $Version ($Triple) to $InstallDir..." -ForegroundColor Cyan
    $ParentDir = Split-Path -Path $InstallDir -Parent
    if (-not [string]::IsNullOrWhiteSpace($ParentDir)) {
        New-Item -ItemType Directory -Path $ParentDir -Force | Out-Null
    }
    if (Test-Path -LiteralPath $InstallDir) {
        Remove-Item -LiteralPath $InstallDir -Recurse -Force
    }
    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
    foreach ($Item in @("bin", "lib", "include", "share", "toolchain-manifest.toml", "uninstall.ps1")) {
        $Src = Join-Path $BundleRoot $Item
        if (Test-Path -LiteralPath $Src) {
            Copy-Item -LiteralPath $Src -Destination (Join-Path $InstallDir $Item) -Recurse -Force
        }
    }
}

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
    Write-Host "==> Configuring User PATH and INK_HOME..." -ForegroundColor Cyan
    Add-UserPathEntry -BinDir $BinDir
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
Write-Host "  Uninstall   : powershell -ExecutionPolicy Bypass -File `"$(Join-Path $InstallDir 'uninstall.ps1')`""
Write-Host ""
Write-Host "Open a new terminal and run: ink --version"
