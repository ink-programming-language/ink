[CmdletBinding()]
param(
    [switch]$NoPath,
    [switch]$KeepFiles
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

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
public static class InkUninstallEnv {
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeoutW(
        IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam,
        uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@
    if (-not ("InkUninstallEnv" -as [type])) {
        Add-Type -TypeDefinition $Signature -ErrorAction SilentlyContinue | Out-Null
    }
    if ("InkUninstallEnv" -as [type]) {
        $Result = [UIntPtr]::Zero
        [void][InkUninstallEnv]::SendMessageTimeoutW([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, "Environment", 0x0002, 5000, [ref]$Result)
    }
}

$InstallDir = $PSScriptRoot
$BinDir = Join-Path $InstallDir "bin"
$NormalizedTarget = Normalize-PathEntry $BinDir

if (-not $NoPath) {
    $EnvKey = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("Environment", $true)
    if ($null -ne $EnvKey) {
        try {
            $RawPath = $EnvKey.GetValue("Path", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            if (-not [string]::IsNullOrEmpty($RawPath)) {
                $Kept = New-Object System.Collections.Generic.List[string]
                $Changed = $false
                foreach ($Part in ($RawPath -split ';')) {
                    $Clean = $Part.Trim()
                    if ([string]::IsNullOrEmpty($Clean)) {
                        continue
                    }
                    if ((Normalize-PathEntry $Clean).Equals($NormalizedTarget, [System.StringComparison]::OrdinalIgnoreCase)) {
                        $Changed = $true
                        continue
                    }
                    $Kept.Add($Clean)
                }
                if ($Changed) {
                    $EnvKey.SetValue("Path", ($Kept -join ';'), [Microsoft.Win32.RegistryValueKind]::ExpandString)
                }
            }
        }
        finally {
            $EnvKey.Close()
        }
    }
    Broadcast-EnvironmentChange
}

if (-not $KeepFiles) {
    foreach ($Sub in @("bin", "lib", "include", "share", "toolchain-manifest.toml")) {
        $Target = Join-Path $InstallDir $Sub
        if (Test-Path -LiteralPath $Target) {
            Remove-Item -LiteralPath $Target -Recurse -Force
        }
    }
}

Write-Host "Ink toolchain at '$InstallDir' has been uninstalled." -ForegroundColor Green
