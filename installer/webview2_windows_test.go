package main

import (
	"debug/pe"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"syscall"
	"testing"
)

func TestWebView2Probe(t *testing.T) {
	type location struct {
		hive syscall.Handle
		view uint32
	}
	wantOrder := []location{
		{syscall.HKEY_LOCAL_MACHINE, syscall.KEY_WOW64_32KEY},
		{syscall.HKEY_CURRENT_USER, 0},
		{syscall.HKEY_LOCAL_MACHINE, syscall.KEY_WOW64_64KEY},
	}
	for _, tt := range []struct {
		name   string
		values []string
		want   string
	}{
		{"Machine32", []string{" 158.0.1.0 "}, "158.0.1.0"},
		{"PerUser", []string{"0.0.0.0", "158.0.2.0"}, "158.0.2.0"},
		{"Machine64", []string{"", "  ", "158.0.3.0"}, "158.0.3.0"},
		{"Absent", []string{"", "0.0.0.0", ""}, ""},
	} {
		t.Run(tt.name, func(t *testing.T) {
			var calls []location
			got := probeWebView2(func(hive syscall.Handle, view uint32) string {
				if len(calls) == len(tt.values) {
					t.Fatal("unexpected extra registry probe")
				}
				calls = append(calls, location{hive, view})
				return tt.values[len(calls)-1]
			})
			if got != tt.want || !slices.Equal(calls, wantOrder[:len(tt.values)]) {
				t.Fatalf("version %q, probes %v", got, calls)
			}
		})
	}
}

func TestWebView2Authenticode(t *testing.T) {
	signTool, err := exec.LookPath("signtool.exe")
	if err != nil {
		matches, err := filepath.Glob(filepath.Join(os.Getenv("ProgramFiles(x86)"), "Windows Kits", "10", "bin", "*", "x64", "signtool.exe"))
		if err != nil || len(matches) == 0 {
			t.Fatal("the Windows SDK signtool.exe is required for the signed fixture")
		}
		signTool = matches[len(matches)-1]
	}
	unsigned, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	tampered := filepath.Join(t.TempDir(), "tampered.exe")
	corruptSignedCode(t, signTool, tampered)
	selfSigned := filepath.Join(t.TempDir(), "self-signed.dll")
	makeSelfSignedFixture(t, selfSigned)

	for _, tt := range []struct {
		name, source string
		// WinVerifyTrust errors are LONGs. Our identity check returns TRUST_E_SUBJECT_NOT_TRUSTED.
		status syscall.Errno
	}{
		{"Microsoft", signTool, 0},
		{"Unsigned", unsigned, 0x800b0100},
		{"SelfSigned", selfSigned, 0x800b0109},
		{"OtherTrustedSigner", filepath.Join(os.Getenv("SystemRoot"), "System32", "ntoskrnl.exe"), 0x800b0004},
		{"Tampered", tampered, 0x80096010},
	} {
		t.Run(tt.name, func(t *testing.T) {
			root := t.TempDir()
			launched := false
			err := stageWebView2(root, func(path string) error {
				return copyFile(tt.source, path)
			}, func(path string) error {
				launched = true // Never execute a fixture.
				if f, err := os.OpenFile(path, os.O_WRONLY, 0); err == nil {
					f.Close()
					t.Fatal("could write verified file before launch")
				}
				if err := os.Remove(path); err == nil {
					t.Fatal("could remove verified file before launch")
				}
				return nil
			})
			if (tt.status == 0) != launched || (tt.status == 0 && err != nil) || (tt.status != 0 && !errors.Is(err, tt.status)) {
				t.Fatalf("launched = %t, error = %v, want status %#x", launched, err, uint32(tt.status))
			}
			if entries, err := os.ReadDir(root); err != nil || len(entries) != 0 {
				t.Fatalf("staging directory after verification = %v, %v", entries, err)
			}
		})
	}
}

func corruptSignedCode(t *testing.T, source, dest string) {
	t.Helper()
	exe, err := pe.Open(source)
	if err != nil {
		t.Fatal(err)
	}
	defer exe.Close()
	code := exe.Section(".text")
	if code == nil || code.Size == 0 {
		t.Fatal("signed fixture has no code")
	}
	data, err := os.ReadFile(source)
	if err != nil {
		t.Fatal(err)
	}
	data[code.Offset] ^= 1
	if err := os.WriteFile(dest, data, 0600); err != nil {
		t.Fatal(err)
	}
}

func makeSelfSignedFixture(t *testing.T, path string) {
	t.Helper()
	// Windows PowerShell signs a tiny local DLL with an ephemeral key.
	const script = `
$ErrorActionPreference = 'Stop'
# Use this Windows PowerShell's signing module even when CI runs Go from pwsh.
$env:PSModulePath = Join-Path $PSHOME 'Modules'
$path = $env:WEBVIEW2_TEST_FIXTURE
Add-Type -TypeDefinition 'public sealed class WebView2Fixture {}' -OutputAssembly $path
$key = [Security.Cryptography.RSACng]::new(2048)
$request = [Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=Snapmap Plus test', $key, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
$eku = [Security.Cryptography.OidCollection]::new()
[void] $eku.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
$request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false))
$cert = $request.CreateSelfSigned([DateTimeOffset]::Now.AddMinutes(-1), [DateTimeOffset]::Now.AddHours(1))
try {
    $signature = Set-AuthenticodeSignature -LiteralPath $path -Certificate $cert -HashAlgorithm SHA256
    if ($signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw 'test fixture signature missing' }
} finally {
    $cert.Dispose()
    $key.Dispose()
}`
	cmd := exec.Command("powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script)
	cmd.Env = append(os.Environ(), "WEBVIEW2_TEST_FIXTURE="+path)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("prepare self-signed fixture: %v: %s", err, out)
	}
}
