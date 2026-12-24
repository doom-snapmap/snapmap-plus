# Shared MSVC build helpers for src\backend\build.ps1, src\ui\build.ps1 and tests\run-tests.ps1;
# dot-source it. Sources compile to objects in parallel and a separate step links them. Keep this
# script ASCII for PowerShell 5.1.
#
# Staleness is decided by content, never file times: each object has a <obj>.key holding a SHA-256
# over the compile flags, the toolset, and the path and text of the source and every quoted
# #include it reaches (recursively). A source recompiles when its object or key is missing or differs.

# Import the vcvars64 environment into this process once. A child build started by this process
# inherits it and skips the import (vcvars64.bat costs a few seconds per call).
function Import-MsvcEnv([string]$VcVarsVer) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        throw "vswhere not found. Install Build Tools for Visual Studio 2022 (C++ workload)."
    }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "VC Tools (x86/x64) not found in any VS install." }
    $vcvars = "$vs\VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

    # Resolve and verify the requested toolset before invoking vcvars64.bat.
    $vcvarsArgs = ""
    $toolsetDir = Join-Path $vs "VC\Tools\MSVC"
    if ($VcVarsVer) {
        if (-not (Test-Path (Join-Path $toolsetDir $VcVarsVer))) {
            $have = (Get-ChildItem $toolsetDir -Directory -ErrorAction SilentlyContinue | ForEach-Object { $_.Name }) -join ", "
            throw ("pinned MSVC toolset $VcVarsVer is not installed (have: $have). Install it via the VS " +
                   "Installer, or update the pin in .github/workflows/release.yml (SNAPMAPPLUS_VCVARS_VER).")
        }
        $vcvarsArgs = " -vcvars_ver=$VcVarsVer"
        $toolset = $VcVarsVer + " (pinned)"
    } else {
        # Without a pin, report the newest installed toolset for build diagnostics.
        $newest = Get-ChildItem $toolsetDir -Directory -ErrorAction SilentlyContinue |
                  Sort-Object Name -Descending | Select-Object -First 1
        if ($newest) { $toolset = $newest.Name + " (newest installed, NOT pinned)" }
        else { $toolset = "unknown (NOT pinned)" }
    }
    $key = "$vcvars|$VcVarsVer"
    if ($env:SNAPMAPPLUS_MSVC_ENV -ne $key) {
        $inherited = [Environment]::GetEnvironmentVariables('Process')
        # Names starting with "=" are cmd's per-drive working directories and are skipped.
        cmd /c "`"$vcvars`"$vcvarsArgs >nul 2>&1 && set" | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') {
                if ($inherited[$matches[1]] -cne $matches[2]) {
                    [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
                }
            }
        }
        if (-not (Get-Command cl -ErrorAction SilentlyContinue)) { throw "cl not on PATH after $vcvars" }
        $env:SNAPMAPPLUS_MSVC_ENV = $key
    }
    return $toolset
}

# The SHA-256 of a file's bytes, and the quoted includes it names, memoized per run.
$script:CbHashMemo = @{}
$script:CbDepsMemo = @{}
$script:CbClosureMemo = @{}
$script:CbSha = [System.Security.Cryptography.SHA256]::Create()
function Get-CbHex([byte[]]$Bytes) {
    return [BitConverter]::ToString($script:CbSha.ComputeHash($Bytes)).Replace('-', '').ToLowerInvariant()
}

# Includes depend on search order. Cache the complete sorted closure per source
# and search path, then mix in the flags separately for each test configuration.
function Get-CbInputKey([string]$Path, [string[]]$IncludeDirs, [string]$Flags) {
    if (-not $script:CbCl) { $script:CbCl = (Get-Command cl).Source }
    $path = [IO.Path]::GetFullPath($Path)
    $search = $IncludeDirs -join ';'
    $rootKey = "$path|$search"
    if (!$script:CbClosureMemo.ContainsKey($rootKey)) {
        $seen = @{}
        $stack = [Collections.Generic.Stack[string]]::new()
        $stack.Push($path)
        while ($stack.Count) {
            $file = $stack.Pop()
            if ($seen.ContainsKey($file)) { continue }
            $memoKey = "$file|$search"
            if (!$script:CbDepsMemo.ContainsKey($memoKey)) {
                $bytes = [IO.File]::ReadAllBytes($file)
                if (!$script:CbHashMemo.ContainsKey($file)) { $script:CbHashMemo[$file] = Get-CbHex $bytes }
                $dirs = @([IO.Path]::GetDirectoryName($file)) + $IncludeDirs
                $text = [Text.Encoding]::UTF8.GetString($bytes).TrimStart([char]0xfeff)
                $deps = foreach ($m in [regex]::Matches($text, '(?m)^\s*#\s*include\s*"([^"]+)"')) {
                    foreach ($base in $dirs) {
                        $candidate = [IO.Path]::GetFullPath([IO.Path]::Combine($base, $m.Groups[1].Value))
                        if ([IO.File]::Exists($candidate)) { $candidate; break }
                    }
                }
                $script:CbDepsMemo[$memoKey] = $deps
            }
            $seen[$file] = $script:CbHashMemo[$file]
            foreach ($d in $script:CbDepsMemo[$memoKey]) { $stack.Push($d) }
        }
        [string[]]$files = @($seen.Keys)
        [Array]::Sort($files, [StringComparer]::OrdinalIgnoreCase)
        $sb = [Text.StringBuilder]::new()
        foreach ($f in $files) { [void]$sb.Append($f.ToLowerInvariant()).Append("`t").Append($seen[$f]).Append("`n") }
        $script:CbClosureMemo[$rootKey] = Get-CbHex ([Text.Encoding]::UTF8.GetBytes($sb.ToString()))
    }
    $key = "$Flags`n$env:VCToolsVersion`n$env:WindowsSDKVersion`n$script:CbCl`n$($script:CbClosureMemo[$rootKey])"
    return Get-CbHex ([Text.Encoding]::UTF8.GetBytes($key))
}

function Get-CbObjectKey([string]$Obj) {
    if (![IO.File]::Exists($Obj) -or ![IO.File]::Exists("$Obj.key")) { return $null }
    return [IO.File]::ReadAllText("$Obj.key")
}

# Compile the stale sources of one flag set into ObjDir with a single cl /c /MP call, run from
# WorkDir. ObjDirArg is ObjDir as cl sees it from WorkDir (relative paths avoid cmd quoting
# issues). Returns the object paths in source order, which is the link order.
function Invoke-CbCompile {
    param([string]$WorkDir, [string[]]$Sources, [string]$Flags, [string]$ObjDir, [string]$ObjDirArg,
          [string[]]$IncludeDirs, [string]$Log)
    New-Item -ItemType Directory -Force $ObjDir | Out-Null
    # The release version root build.ps1 stamps into every compile as SNAPMAP_PLUS_VERSION. It is
    # part of the flags, so a new version recompiles what it reaches.
    if ($env:SNAPMAP_PLUS_VERSION) {
        if ($env:SNAPMAP_PLUS_VERSION -notmatch '^[0-9A-Za-z.\-]+$') { throw "SNAPMAP_PLUS_VERSION '$env:SNAPMAP_PLUS_VERSION' is not a version" }
        $Flags = $Flags + ' /DSNAPMAP_PLUS_VERSION=\"' + $env:SNAPMAP_PLUS_VERSION + '\"'
    }
    $objs = @(); $stale = @(); $keys = @{}; $names = @{}
    foreach ($s in $Sources) {
        $s = $s.Trim()
        $base = [System.IO.Path]::GetFileNameWithoutExtension($s)
        if ($names.ContainsKey($base.ToLowerInvariant())) { throw "two sources share the object name $base.obj: $s" }
        $names[$base.ToLowerInvariant()] = $true
        $obj = Join-Path $ObjDir ($base + ".obj")
        $objs += $obj
        $key = Get-CbInputKey (Join-Path $WorkDir $s) $IncludeDirs $Flags
        if ((Get-CbObjectKey $obj) -ne $key) {
            $stale += $s
            $keys[$obj] = $key
            Remove-Item -LiteralPath "$obj.key" -Force -ErrorAction SilentlyContinue
        }
    }
    if ($stale.Count) {
        $srcArgs = ($stale | ForEach-Object { '"' + $_ + '"' }) -join " "
        # A clean backend build can exceed cmd.exe's command length before the link step.
        $rsp = Join-Path $ObjDir "sources.rsp"
        [System.IO.File]::WriteAllText($rsp, $srcArgs)
        cmd /c "cd /d `"$WorkDir`" && cl /c /MP $Flags /Fo$ObjDirArg @`"$rsp`" > `"$Log`" 2>&1"
        $exit = $LASTEXITCODE
        Get-Content $Log | Write-Host
        if ($exit -ne 0) { throw "cl failed (exit $exit) -- see $Log" }
        foreach ($o in $keys.Keys) { [System.IO.File]::WriteAllText("$o.key", $keys[$o]) }
    }
    Write-Host ("[build] compiled {0} of {1} sources" -f $stale.Count, $Sources.Count)
    return ,$objs
}

# Compile a DLL's version resource with the same content keys used for objects and linking.
function Invoke-CbVersionResource([string]$Source, [string]$ObjDir) {
    $version = $env:SNAPMAP_PLUS_VERSION
    if (-not $version) { $version = "dev" }
    $numbers = "0,0,0,0"
    if ($version -ne "dev") {
        if ($version -notmatch '^v([0-9]+)\.([0-9]+)\.([0-9]+)(?:-beta\.[0-9]+)?$') {
            throw "Invalid DLL version '$version': expected dev, v1.2.3 or v1.2.3-beta.4"
        }
        # Fixed versions have four 16-bit fields. Decimal conversion also removes leading zeros for rc.
        $numbers = "{0},{1},{2},0" -f [uint16]$Matches[1], [uint16]$Matches[2], [uint16]$Matches[3]
    }
    $res = Join-Path $ObjDir ([IO.Path]::GetFileNameWithoutExtension($Source) + ".res")
    $rc = (Get-Command rc.exe -CommandType Application).Source
    $flags = @("/nologo", "/D", "DLL_VERSION_NUMBERS=$numbers", "/D", "SNAPMAP_PLUS_VERSION=$version")
    $key = Get-CbInputKey $Source @() "$rc $($flags -join ' ')"
    if ((Get-CbObjectKey $res) -ne $key) {
        Remove-Item -LiteralPath "$res.key" -Force -ErrorAction SilentlyContinue
        & $rc @flags /fo $res $Source | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "rc failed for $Source (exit $LASTEXITCODE)" }
        [IO.File]::WriteAllText("$res.key", $key)
        Write-Host "[build] compiled $res ($version)"
    }
    return $res
}

# Link when the output is missing or the link command or an input's key changed (the record
# beside the output holds both). The previous PDB is removed first so a rebuild writes the same
# bytes as a clean build.
function Get-CbLinkRecord([string]$Command, [string[]]$Objects, [hashtable]$Keys) {
    $lines = foreach ($obj in $Objects) {
        if ($Keys) { $Keys[$obj] } else { Get-CbObjectKey $obj }
    }
    return $Command + "`n" + ($lines -join "`n")
}
function Invoke-CbLink {
    param([string]$WorkDir, [string]$Command, [string[]]$Objects, [string]$Output, [string]$Log,
          [string[]]$Remove = @())
    $record = "$Output.link.txt"
    $want = Get-CbLinkRecord $Command $Objects
    $need = -not (Test-Path $Output) -or -not (Test-Path $record) -or [System.IO.File]::ReadAllText($record) -ne $want
    if (-not $need) { Write-Host "[build] up to date: $Output"; return }
    foreach ($r in $Remove) { Remove-Item $r -Force -ErrorAction SilentlyContinue }
    Remove-Item $record -Force -ErrorAction SilentlyContinue
    # The tool's arguments go through a response file: the object list of a large
    # target exceeds cmd.exe's 8191-character command line in a deep checkout.
    $tool, $toolArgs = $Command -split ' ', 2
    $rsp = "$Output.rsp"
    [System.IO.File]::WriteAllText($rsp, $toolArgs)
    cmd /c "cd /d `"$WorkDir`" && $tool @`"$rsp`" > `"$Log`" 2>&1"
    $exit = $LASTEXITCODE
    Get-Content $Log | Write-Host
    if ($exit -ne 0) { throw "link failed (exit $exit) -- see $Log" }
    [System.IO.File]::WriteAllText($record, $want)
}

# Each job has tool, args, dir and log. Reserve one slot per compiler
# worker, or one per ordinary process. Return codes stay in manifest order.
function Invoke-CbParallel([object[]]$Jobs, [int]$Max = [Environment]::ProcessorCount) {
    $codes = [int[]]::new($Jobs.Count)
    if (!$Jobs.Count) { return ,$codes }
    $order = @(0..($Jobs.Count - 1) | Sort-Object { -[double]$Jobs[$_].weight }, { $_ })
    $running = @{}
    $next = 0
    $free = $Max
    while ($next -lt $order.Count -or $running.Count) {
        while ($next -lt $order.Count -and $free) {
            $i = $order[$next]
            $j = $Jobs[$i]
            $slots = [Math]::Max(1, [int]$j.slots)
            if ($slots -gt $Max) { throw "Job requires $slots slots, limit is $Max" }
            if ($slots -gt $free) { break }
            $psi = [Diagnostics.ProcessStartInfo]::new($j.tool, $j.args)
            $psi.WorkingDirectory = $j.dir
            $psi.UseShellExecute = $false
            $psi.CreateNoWindow = $true
            $psi.RedirectStandardOutput = $true
            $psi.RedirectStandardError = $true
            if ([IO.Path]::GetFileName($j.tool) -eq 'node.exe') {
                $psi.StandardOutputEncoding = [Text.Encoding]::UTF8
                $psi.StandardErrorEncoding = [Text.Encoding]::UTF8
            }
            # Drain both pipes concurrently, including when a failing suite
            # writes more than one pipe buffer. Never pass test args to cmd.
            $timer = [Diagnostics.Stopwatch]::StartNew()
            $p = [Diagnostics.Process]::Start($psi)
            $running[$i] = @{ p = $p; t = $timer; slots = $slots
                stdout = $p.StandardOutput.ReadToEndAsync(); stderr = $p.StandardError.ReadToEndAsync() }
            $free -= $slots
            $next++
        }
        $done = $false
        foreach ($i in @($running.Keys)) {
            $r = $running[$i]
            if (!$r.p.HasExited) { continue }
            $r.p.WaitForExit()
            $codes[$i] = $r.p.ExitCode
            $Jobs[$i].seconds = $r.t.Elapsed.TotalSeconds
            [IO.File]::WriteAllText($Jobs[$i].log, $r.stdout.Result + $r.stderr.Result)
            $r.p.Dispose()
            $free += $r.slots
            $running.Remove($i)
            $done = $true
        }
        if (!$done) { [Threading.Thread]::Sleep(5) }
    }
    return ,$codes
}
