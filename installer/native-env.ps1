# Prepare the native slicer and configure cgo in the current PowerShell process.
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$tools = Join-Path $repo "build\tools"
$release = "20261202"
$package = "llvm-mingw-$release-ucrt-x86_64"
$sha256 = "89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158"
$bin = Join-Path $tools "$package\bin"
$compiler = "x86_64-w64-mingw32-clang.exe"

$verified = Join-Path $tools "$package\.verified"
if (![IO.File]::Exists($verified) -or [IO.File]::ReadAllText($verified) -ne $sha256 -or
    ![IO.File]::Exists("$bin\$compiler") -or ![IO.File]::Exists("$bin\mingw32-make.exe")) {
    New-Item -ItemType Directory -Force $tools | Out-Null
    $zip = Join-Path $tools "$package.zip"
    if (-not (Test-Path -LiteralPath $zip) -or (Get-FileHash -LiteralPath $zip).Hash -ne $sha256) {
        $url = "https://github.com/mstorsjo/llvm-mingw/releases/download/$release/$package.zip"
        curl.exe --fail --silent --show-error --location --retry 2 --output $zip $url
        if ($LASTEXITCODE -ne 0) { throw "LLVM-MinGW download failed" }
        if ((Get-FileHash -LiteralPath $zip).Hash -ne $sha256) { throw "LLVM-MinGW checksum mismatch" }
    }
    tar.exe -xf $zip -C $tools
    if ($LASTEXITCODE -ne 0) { throw "LLVM-MinGW extraction failed" }
    [IO.File]::WriteAllText($verified, $sha256)
}
if (($env:Path -split ';')[0] -ne $bin) { $env:Path = "$bin;$env:Path" }
$env:CGO_ENABLED = "1"

Push-Location $repo
try {
    $depDir = "build/obj/installer"
    New-Item -ItemType Directory -Force $depDir | Out-Null
    $cgoCompiler = & (Join-Path $bin "mingw32-make.exe") -s -j ([Environment]::ProcessorCount) -f installer/internal/slicer/native.mk "CC=$compiler" "toolchain_package=$package" cgo-compiler
    if ($LASTEXITCODE -ne 0) { throw "native mod unit slicer build failed" }
    $env:CC = $cgoCompiler

    # Go picks up all .syso files, including any left by a removed source.
    $expected = @(Get-Content -LiteralPath "src/migrator/sources.txt" | ForEach-Object {
        ($_ -replace '/', '_' -replace '\.c$', '_windows_amd64.syso')
    })
    Get-ChildItem -LiteralPath "installer/internal/slicer" -Filter "*_windows_amd64.syso" |
        Where-Object { $_.Name -notin $expected } |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName }
} finally {
    Pop-Location
}
