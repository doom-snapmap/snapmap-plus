#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <stdint.h>
#include <string.h>

// Resolve the trust APIs from the system directory even when the installer
// was started from a user's downloads directory.
unsigned long webview2_verify(const WCHAR *path, uintptr_t handle) {
    HMODULE trust = LoadLibraryExW(L"wintrust.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!trust) return GetLastError();
    HMODULE crypt = LoadLibraryExW(L"crypt32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!crypt) {
        DWORD error = GetLastError();
        FreeLibrary(trust);
        return error;
    }
    __typeof__(&WinVerifyTrust) verify = (__typeof__(verify))GetProcAddress(trust, "WinVerifyTrust");
    __typeof__(&WTHelperProvDataFromStateData) providerFromState =
        (__typeof__(providerFromState))GetProcAddress(trust, "WTHelperProvDataFromStateData");
    __typeof__(&WTHelperGetProvSignerFromChain) signerFromChain =
        (__typeof__(signerFromChain))GetProcAddress(trust, "WTHelperGetProvSignerFromChain");
    __typeof__(&CertGetNameStringW) certName =
        (__typeof__(certName))GetProcAddress(crypt, "CertGetNameStringW");

    LONG status = ERROR_PROC_NOT_FOUND;
    if (verify && providerFromState && signerFromChain && certName) {
        GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        WINTRUST_FILE_INFO file = { .cbStruct = sizeof(file), .pcwszFilePath = path, .hFile = (HANDLE)handle };
        WINTRUST_DATA data = {
            .cbStruct = sizeof(data), .dwUIChoice = WTD_UI_NONE, .fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN,
            .dwUnionChoice = WTD_CHOICE_FILE, .pFile = &file, .dwStateAction = WTD_STATEACTION_VERIFY,
            .dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT
        };
        status = verify(INVALID_HANDLE_VALUE, &policy, &data);
        if (status == ERROR_SUCCESS) {
            CRYPT_PROVIDER_DATA *provider = providerFromState(data.hWVTStateData);
            CRYPT_PROVIDER_SGNR *signer = provider ? signerFromChain(provider, 0, FALSE, 0) : NULL;
            PCCERT_CONTEXT leaf = signer && signer->csCertChain && signer->pasCertChain
                ? signer->pasCertChain[0].pCert : NULL;
            // Select only the verified primary signer's subject CN. Query the full
            // length first because CertGetNameStringW can also return a truncated name.
            static const WCHAR microsoft[] = L"Microsoft Corporation";
            WCHAR name[ARRAYSIZE(microsoft)];
            if (!leaf || certName(leaf, CERT_NAME_ATTR_TYPE, 0, szOID_COMMON_NAME, NULL, 0) != ARRAYSIZE(name) ||
                certName(leaf, CERT_NAME_ATTR_TYPE, 0, szOID_COMMON_NAME, name, ARRAYSIZE(name)) != ARRAYSIZE(name) ||
                memcmp(name, microsoft, sizeof(name)) != 0)
                status = TRUST_E_SUBJECT_NOT_TRUSTED;
        }
        data.dwStateAction = WTD_STATEACTION_CLOSE;
        verify(INVALID_HANDLE_VALUE, &policy, &data);
    }
    FreeLibrary(crypt);
    FreeLibrary(trust);
    return (DWORD)status;
}
