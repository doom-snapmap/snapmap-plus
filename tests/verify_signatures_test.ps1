# Run on Windows with the Windows 10/11 SDK. All test keys stay untrusted.
$ErrorActionPreference = 'Stop'
$verifier = (Resolve-Path "$PSScriptRoot\..\tools\verify_signatures.ps1").ProviderPath
$shell = (Get-Process -Id $PID).Path
$signTool = (Get-Command signtool.exe -CommandType Application -ErrorAction SilentlyContinue |
    Select-Object -First 1).Source
if (-not $signTool) {
    $signTool = (Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" -File |
        Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1).FullName
}
if (-not $signTool) { throw 'Signature tests require signtool.exe from the Windows SDK.' }

function Test-Verification {
    param([string]$Name, [string[]]$Paths, [string]$ErrorPattern, [string]$Subject,
        [switch]$AssumeFixtureTrust, [switch]$AllowNoTimestamp)

    $check = {
        param($verifier, $paths, $subject, $assumeFixtureTrust, $allowNoTimestamp)
        if ($assumeFixtureTrust) {
            # Isolate post-trust policy for the self-signed fixtures without installing a root.
            function Get-AuthenticodeSignature([string]$LiteralPath) {
                $actual = Microsoft.PowerShell.Security\Get-AuthenticodeSignature -LiteralPath $LiteralPath
                $actual | Select-Object @{n='Status';e={'Valid'}}, SignatureType, SignerCertificate, TimeStamperCertificate
            }
        }
        $options = @{ Paths = $paths; ExpectedSubject = $subject }
        if ($allowNoTimestamp) { $options.RequireTimestamp = $false }
        try {
            & $verifier @options 2>&1
        } catch {
            Write-Output $_.Exception.Message
            exit 1
        }
    }
    # Capture stderr and the exit code of the same PowerShell edition as the test runner.
    $ErrorActionPreference = 'Continue'
    $output = & $shell -NoProfile -NonInteractive -ExecutionPolicy Bypass -OutputFormat Text -Command $check `
        -Args $verifier,$Paths,$Subject,$AssumeFixtureTrust.IsPresent,$AllowNoTimestamp.IsPresent 2>&1
    $code = $LASTEXITCODE
    $message = ($output | ForEach-Object { "$_" }) -join "`n"
    if ($ErrorPattern) {
        if ($code -eq 0 -or $message -notmatch $ErrorPattern) {
            throw "$Name expected failure matching '$ErrorPattern', got exit $code.`n$message"
        }
    } elseif ($code -ne 0) {
        throw "$Name expected success, got exit $code.`n$message"
    }
    Write-Host "PASS $Name (exit $code)"
}

$scratch = Join-Path ([IO.Path]::GetTempPath()) ("snapmap-signatures-" + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $scratch
$source = Join-Path $scratch 'fixture.cs'
$unsigned = Join-Path $scratch 'unsigned.dll'
$signed = Join-Path $scratch 'self-signed.dll'
$sha384 = Join-Path $scratch 'sha384.dll'
$cert = $null
try {
    [IO.File]::WriteAllText($source, 'public sealed class SigningFixture {}')
    $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc /nologo /target:library "/out:$unsigned" $source
    if ($LASTEXITCODE -ne 0) { throw 'Failed to compile the unsigned fixture.' }

    # SignTool itself has an embedded, publicly trusted, timestamped Microsoft signature.
    Test-Verification 'Trusted SHA-256 signature with RFC 3161 timestamp' $signTool -Subject 'microsoft'
    Test-Verification 'Wrong publisher (literal wildcard)' $signTool -Subject '*' -ErrorPattern 'Signer subject'
    Test-Verification 'Missing file' (Join-Path $scratch 'absent.dll') -ErrorPattern 'missing'
    Test-Verification 'Unsigned file after a valid file' @($signTool, $unsigned) -ErrorPattern 'NotSigned'

    # Select this short-lived personal-store certificate by thumbprint. Signing from a
    # PFX imports a new key container for each invocation, which SignTool leaves behind.
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=Snapmap Plus verifier test $([guid]::NewGuid())" `
        -CertStoreLocation Cert:\CurrentUser\My -NotAfter ([DateTime]::Now.AddHours(1))
    foreach ($fixture in @($signed, $sha384)) { Copy-Item -LiteralPath $unsigned -Destination $fixture }
    & $signTool sign /q /sha1 $cert.Thumbprint /fd SHA256 $signed
    if ($LASTEXITCODE -ne 0) { throw 'Failed to sign the SHA-256 fixture.' }
    & $signTool sign /q /sha1 $cert.Thumbprint /fd SHA384 $sha384
    if ($LASTEXITCODE -ne 0) { throw 'Failed to sign the SHA-384 fixture.' }

    $signature = Get-AuthenticodeSignature -LiteralPath $signed
    if ($signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint -or
        $signature.Status -eq 'Valid' -or $signature.TimeStamperCertificate) {
        throw 'Expected the fixture to carry the untrusted test certificate and no timestamp.'
    }
    Test-Verification "Untrusted self-signed certificate ($($signature.Status))" $signed -ErrorPattern $signature.Status
    Test-Verification 'Missing RFC 3161 timestamp (isolated trust)' $signed -AssumeFixtureTrust -ErrorPattern 'RFC 3161 timestamp'
    Test-Verification 'SHA-384 file digest (isolated trust)' $sha384 -AssumeFixtureTrust -ErrorPattern 'SHA-256'
    Test-Verification 'Independent SignTool check with timestamp optional (isolated trust)' $signed `
        -AllowNoTimestamp -AssumeFixtureTrust -ErrorPattern 'signtool verify failed'
} finally {
    if ($cert) { Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($cert.Thumbprint)" -DeleteKey -Force }
    foreach ($file in @($source, $unsigned, $signed, $sha384)) {
        if ([IO.File]::Exists($file)) { [IO.File]::Delete($file) }
    }
    [IO.Directory]::Delete($scratch)
}

# The last fixture expects its child process to fail. Report the suite's result to CI.
exit 0
