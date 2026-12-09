# Check a packaged dist/ folder before it is published: the April 2024 pair and its manifest are
# present; the 2018 release's pair and any Qt-era file are not. CI and release.yml
# both run it, and an installer test reads its two lists. Keep this script ASCII for PowerShell 5.1.
param([string]$Dist = "dist")
$ErrorActionPreference = "Stop"
$Dist = (Resolve-Path -LiteralPath $Dist).ProviderPath

$required = @("XINPUT1_4.dll", "snapmap-plus\snapmap-plus-ui-13954591.dll", "MANIFEST.sha256")
$forbidden = @("XINPUT1_3.dll", "snapmap-plus\snapmap-plus-ui.dll", "platforms")

foreach ($f in $required) {
    if (-not (Test-Path (Join-Path $Dist $f))) { throw "bundle guard: missing $f in $Dist" }
}
foreach ($f in $forbidden) {
    if (Test-Path (Join-Path $Dist $f)) { throw "bundle guard: $Dist\$f belongs to the 2018 release or the Qt frontend and must not be packaged" }
}
$qtish = @(Get-ChildItem -Recurse -File $Dist | Where-Object { $_.Name.ToLower() -match '^qt5|^qwindows\.dll$' })
if ($qtish.Count) { throw "bundle guard: Qt-shaped file(s) in $Dist ($($qtish.Name -join ', '))" }
foreach ($f in ($required -like "*.dll")) {
    $info = [System.Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $Dist $f))
    if ($info.CompanyName -cne "doom-snapmap" -or $info.ProductName -cne "Snapmap+" -or
        [string]::IsNullOrWhiteSpace($info.FileDescription) -or [string]::IsNullOrWhiteSpace($info.FileVersion)) {
        throw "bundle guard: $f has invalid VERSIONINFO (CompanyName='$($info.CompanyName)', ProductName='$($info.ProductName)', FileDescription='$($info.FileDescription)', FileVersion='$($info.FileVersion)')"
    }
}
# The release page never opens a remote debugging port: only a -Diag build carries it.
$ui = [System.IO.File]::ReadAllBytes((Join-Path $Dist "snapmap-plus\snapmap-plus-ui-13954591.dll"))
$needle = [System.Text.Encoding]::Unicode.GetBytes("--remote-debugging-port")
$text = [System.BitConverter]::ToString($ui)
if ($text.Contains([System.BitConverter]::ToString($needle))) { throw "bundle guard: the packaged UI DLL is a -Diag build (it opens a remote debugging port)" }
Write-Host "bundle guard OK: the April 2024 pair and its manifest, nothing else"
