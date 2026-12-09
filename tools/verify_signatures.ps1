# Verify the release PEs before package.ps1 hashes them into MANIFEST.sha256.
param(
    [ValidateNotNullOrEmpty()]
    [string[]]$Paths = @(
        "$PSScriptRoot\..\build\XINPUT1_4.dll",
        "$PSScriptRoot\..\build\webview\snapmap-plus-ui.dll",
        "$PSScriptRoot\..\build\snapmap-plus.exe"
    ),
    [string]$ExpectedSubject,
    [switch]$RequireTimestamp = $true
)
$ErrorActionPreference = 'Stop'

# Authenticode reports Windows trust but does not expose the signed file's digest
# algorithm or distinguish legacy countersignatures from RFC 3161 timestamps.
# Use the same Crypt32 decoders on Windows PowerShell 5.1 and PowerShell 7.
if (-not ('SnapmapPlus.Authenticode' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace SnapmapPlus {
    public static class Authenticode {
        [StructLayout(LayoutKind.Sequential)]
        struct Blob { public int Size; public IntPtr Data; }
        [StructLayout(LayoutKind.Sequential)]
        struct OidValue { public IntPtr Oid; public Blob Value; }
        [StructLayout(LayoutKind.Sequential)]
        struct IndirectData { public OidValue Data, DigestAlgorithm; public Blob Digest; }
        [StructLayout(LayoutKind.Sequential)]
        struct TimestampContext { public Blob Encoded; public IntPtr Info; }
        [StructLayout(LayoutKind.Sequential)]
        struct TimestampInfo {
            public int Version; public IntPtr Policy; public OidValue HashAlgorithm;
            public Blob Imprint, Serial; public System.Runtime.InteropServices.ComTypes.FILETIME Time;
        }

        [DllImport("crypt32.dll", ExactSpelling=true, CharSet=CharSet.Unicode, SetLastError=true)]
        static extern bool CryptQueryObject(int objectType, string path, int contentTypes, int formats,
            int flags, IntPtr encoding, IntPtr contentType, IntPtr format, IntPtr store, out IntPtr msg, IntPtr context);
        [DllImport("crypt32.dll", SetLastError=true)]
        static extern bool CryptMsgGetParam(IntPtr msg, int param, int index, [Out] byte[] data, ref int size);
        [DllImport("crypt32.dll")]
        static extern bool CryptMsgClose(IntPtr msg);
        [DllImport("crypt32.dll", SetLastError=true)]
        static extern bool CryptDecodeObjectEx(int encoding, IntPtr type, byte[] data, int size, int flags,
            IntPtr parameters, out IntPtr decoded, ref int decodedSize);
        [DllImport("kernel32.dll")]
        static extern IntPtr LocalFree(IntPtr memory);
        [DllImport("crypt32.dll", SetLastError=true)]
        static extern bool CryptVerifyTimeStampSignature(byte[] token, int tokenSize, byte[] signature,
            int signatureSize, IntPtr store, out IntPtr context, IntPtr signer, IntPtr signerStore);
        [DllImport("crypt32.dll")]
        static extern void CryptMemFree(IntPtr memory);

        static byte[] MessageParam(IntPtr msg, int param) {
            int size = 0;
            if (!CryptMsgGetParam(msg, param, 0, null, ref size)) throw new Win32Exception();
            byte[] data = new byte[size];
            if (!CryptMsgGetParam(msg, param, 0, data, ref size)) throw new Win32Exception();
            return data;
        }

        public static byte[] ReadSignature(string path, out string fileDigestOid) {
            IntPtr msg;
            // CERT_QUERY_OBJECT_FILE, PKCS7_SIGNED_EMBED, binary encoding.
            if (!CryptQueryObject(1, path, 1 << 10, 2, 0, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero,
                IntPtr.Zero, out msg, IntPtr.Zero)) throw new Win32Exception();
            try {
                byte[] content = MessageParam(msg, 2); // CMSG_CONTENT_PARAM
                IntPtr decoded;
                int size = 0;
                // SPC_INDIRECT_DATA_CONTENT_STRUCT, CRYPT_DECODE_ALLOC_FLAG.
                if (!CryptDecodeObjectEx(0x10001, new IntPtr(2003), content, content.Length, 0x8000,
                    IntPtr.Zero, out decoded, ref size)) throw new Win32Exception();
                try {
                    var indirect = (IndirectData)Marshal.PtrToStructure(decoded, typeof(IndirectData));
                    if (Marshal.PtrToStringAnsi(indirect.Data.Oid) != "1.3.6.1.4.1.311.2.1.15")
                        throw new FormatException("Expected a signed PE image.");
                    fileDigestOid = Marshal.PtrToStringAnsi(indirect.DigestAlgorithm.Oid);
                } finally { LocalFree(decoded); }
                return MessageParam(msg, 29); // CMSG_ENCODED_MESSAGE
            } finally { CryptMsgClose(msg); }
        }

        public static DateTime VerifyTimestamp(byte[] token, byte[] signature, out string imprintOid) {
            IntPtr context;
            if (!CryptVerifyTimeStampSignature(token, token.Length, signature, signature.Length,
                IntPtr.Zero, out context, IntPtr.Zero, IntPtr.Zero)) throw new Win32Exception();
            try {
                var stamp = (TimestampContext)Marshal.PtrToStructure(context, typeof(TimestampContext));
                var info = (TimestampInfo)Marshal.PtrToStructure(stamp.Info, typeof(TimestampInfo));
                imprintOid = Marshal.PtrToStringAnsi(info.HashAlgorithm.Oid);
                return DateTime.FromFileTimeUtc(((long)info.Time.dwHighDateTime << 32) | (uint)info.Time.dwLowDateTime);
            } finally { CryptMemFree(context); }
        }
    }
}
'@
}
if ($PSVersionTable.PSEdition -eq 'Desktop') {
    Add-Type -AssemblyName System.Security
} else {
    Add-Type -AssemblyName System.Security.Cryptography.Pkcs
}

$sha256 = '2.16.840.1.101.3.4.2.1'
function Assert-Timestamp($Signer, $TrustedTimestampSigner) {
    $attributes = @($Signer.UnsignedAttributes | Where-Object { $_.Oid.Value -eq '1.3.6.1.4.1.311.3.3.1' })
    if (-not $TrustedTimestampSigner -or $attributes.Count -ne 1 -or $attributes[0].Values.Count -ne 1) {
        throw 'Missing trusted RFC 3161 timestamp.'
    }
    $token = $attributes[0].Values[0].RawData
    $imprint = ''
    $time = [SnapmapPlus.Authenticode]::VerifyTimestamp($token, $Signer.GetSignature(), [ref]$imprint)
    if ($imprint -ne $sha256) { throw 'RFC 3161 timestamp imprint must use SHA-256.' }
    if ($time -lt $Signer.Certificate.NotBefore.ToUniversalTime() -or
        $time -gt $Signer.Certificate.NotAfter.ToUniversalTime()) {
        throw 'RFC 3161 timestamp falls outside the code signing certificate validity period.'
    }
    $cms = [System.Security.Cryptography.Pkcs.SignedCms]::new()
    $cms.Decode($token)
    if ($cms.SignerInfos.Count -ne 1 -or $cms.SignerInfos[0].Certificate.Thumbprint -ne $TrustedTimestampSigner.Thumbprint) {
        throw 'RFC 3161 timestamp signer differs from the Authenticode timestamp signer.'
    }
    $chain = [System.Security.Cryptography.X509Certificates.X509Chain]::new()
    try {
        $chain.ChainPolicy.VerificationTime = $time.ToLocalTime()
        $chain.ChainPolicy.ExtraStore.AddRange($cms.Certificates)
        $null = $chain.ChainPolicy.ApplicationPolicy.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.8'))
        if (-not $chain.Build($TrustedTimestampSigner)) {
            throw "RFC 3161 timestamp certificate chain failed: $($chain.ChainStatus.Status -join ', ')."
        }
    } finally { $chain.Dispose() }
}

$signtool = Get-Command signtool.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $signtool) {
    # A Windows SDK installation does not normally add its tools to PATH.
    $sdkBin = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
    if ($env:WindowsSdkDir) { $sdkBin = Join-Path $env:WindowsSdkDir 'bin' }
    $signtool = Get-ChildItem -Path "$sdkBin\*\x64\signtool.exe" -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Directory.Parent.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1
}
foreach ($path in $Paths) {
    try {
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw 'File missing.' }
        $file = (Resolve-Path -LiteralPath $path).ProviderPath
        $signature = Get-AuthenticodeSignature -LiteralPath $file
        if ($signature.Status -ne 'Valid') { throw "Authenticode $($signature.Status): $($signature.StatusMessage)" }
        if ($signature.SignatureType -ne 'Authenticode' -or -not $signature.SignerCertificate) {
            throw 'Missing embedded Authenticode signer certificate.'
        }
        $subject = $signature.SignerCertificate.Subject
        if ($ExpectedSubject -and $subject.IndexOf($ExpectedSubject, [StringComparison]::OrdinalIgnoreCase) -lt 0) {
            throw "Signer subject '$subject' does not contain '$ExpectedSubject'."
        }
        $algorithm = ''
        $cms = [System.Security.Cryptography.Pkcs.SignedCms]::new()
        $cms.Decode([SnapmapPlus.Authenticode]::ReadSignature($file, [ref]$algorithm))
        $cms.CheckSignature($true) # Windows already checked trust; check this exact CMS message.
        $signer = $cms.SignerInfos[0]
        if ($cms.SignerInfos.Count -ne 1 -or $signer.Certificate.Thumbprint -ne $signature.SignerCertificate.Thumbprint) {
            throw 'Embedded signer differs from the verified Authenticode signer.'
        }
        if ($algorithm -ne $sha256 -or $signer.DigestAlgorithm.Value -ne $sha256) {
            throw 'Authenticode file and signer digests must both use SHA-256.'
        }
        if ($RequireTimestamp) { Assert-Timestamp $signer $signature.TimeStamperCertificate }
        if ($signtool) {
            & $signtool verify /pa /v $file
            if ($LASTEXITCODE -ne 0) { throw "signtool verify failed with exit code $LASTEXITCODE." }
        }
        Write-Host "Verified $file (SHA-256, $subject)"
    } catch {
        throw "Signature verification failed for '$path': $($_.Exception.Message)"
    }
}
