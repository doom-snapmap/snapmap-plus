# Compile the same page codec and pyramid as the backend, without building the UI.
param([string]$Out = "$PSScriptRoot\..\build\mega2_canonicalize.exe")
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\cbuild.ps1"
$null = Import-MsvcEnv $env:SNAPMAPPLUS_VCVARS_VER
$backend = "$PSScriptRoot\..\src\backend"
$Out = [IO.Path]::GetFullPath($Out)
$parent = Split-Path $Out
New-Item -ItemType Directory -Force -Path $parent | Out-Null
Push-Location $parent
try {
    cl.exe /nologo /W3 /O2 /MT /I"$backend" "$backend\snappack_hdp.c" "$backend\snappack_vlc.c" `
        "$backend\snappack_pyramid.c" "$backend\sha256.c" "$PSScriptRoot\mega2_canonicalize.c" /Fe:"$Out"
    if ($LASTEXITCODE) { throw 'Canonicalizer build failed' }
} finally {
    Pop-Location
}
