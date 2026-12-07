/* Regression test for XINPUT1_4.dll proxy forwarding.
 *
 * Loads a proxy DLL named XINPUT1_4.dll from a non-System32 directory (matching how DOOM loads the
 * backend) and calls ordinal 2 (XInputGetState), ordinal 3 (XInputSetState), and
 * XInputGetCapabilities on a worker thread with a bounded timeout. A bare-name LoadLibraryExW call
 * resolves back to the already-loaded proxy and either tail-call spins forever under /O2 or blows
 * the stack under an overlay hook; this test catches both immediately. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef DWORD (WINAPI *xinput_get_state_fn)(DWORD, void *);
typedef DWORD (WINAPI *xinput_set_state_fn)(DWORD, void *);
typedef DWORD (WINAPI *xinput_get_caps_fn)(DWORD, DWORD, void *);

typedef struct proxy_probe {
    xinput_get_state_fn get_state;
    xinput_set_state_fn set_state;
    xinput_get_caps_fn  get_caps;
    DWORD               rc_get;
    DWORD               rc_set;
    DWORD               rc_caps;
    DWORD               exc_code;
    int                 overrun;
} proxy_probe;

static DWORD WINAPI probe_thread(LPVOID param)
{
    proxy_probe *p = (proxy_probe *)param;
    struct {
        unsigned char pre[32];
        unsigned char state[16];
        unsigned char post[32];
    } state_buf;
    unsigned char vib[4] = { 0, 0, 0, 0 };
    unsigned char caps[64];
    int i;

    memset(&state_buf, 0xCC, sizeof state_buf);
    memset(caps, 0, sizeof caps);

    __try {
        p->rc_get = p->get_state(0, state_buf.state);
        p->rc_set = p->set_state(0, vib);
        p->rc_caps = p->get_caps(5, 0, caps); /* invalid user index: real System32 DLL rejects it */
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        p->exc_code = GetExceptionCode();
        return 1;
    }

    for (i = 0; i < 32; i++) {
        if (state_buf.pre[i] != 0xCC || state_buf.post[i] != 0xCC) {
            p->overrun = 1;
            break;
        }
    }
    return 0;
}

static int status_ok(DWORD rc)
{
    return rc == ERROR_DEVICE_NOT_CONNECTED || rc == ERROR_SUCCESS;
}

int main(int argc, char **argv)
{
    HMODULE proxy, sys_mod;
    proxy_probe probe;
    HANDLE th;
    DWORD wait_rc;
    wchar_t sys_path[MAX_PATH + 32];
    UINT n;

    if (argc < 2 || !argv[1][0]) {
        fprintf(stderr, "usage: xinput_proxy_test <path-to-XINPUT1_4.dll>\n");
        return 2;
    }

    proxy = LoadLibraryA(argv[1]);
    if (!proxy) {
        fprintf(stderr, "FAIL: LoadLibraryA(%s) failed (%lu)\n", argv[1], GetLastError());
        return 1;
    }

    memset(&probe, 0, sizeof probe);
    probe.rc_get = 0xDEADBEEFu;
    probe.rc_set = 0xDEADBEEFu;
    probe.rc_caps = 0xDEADBEEFu;
    probe.get_state = (xinput_get_state_fn)GetProcAddress(proxy, (LPCSTR)(ULONG_PTR)2);
    probe.set_state = (xinput_set_state_fn)GetProcAddress(proxy, (LPCSTR)(ULONG_PTR)3);
    probe.get_caps  = (xinput_get_caps_fn)GetProcAddress(proxy, "XInputGetCapabilities");
    if (!probe.get_state || !probe.set_state || !probe.get_caps) {
        fprintf(stderr, "FAIL: proxy exports missing (ord2=%p ord3=%p caps=%p)\n",
                (void *)probe.get_state, (void *)probe.set_state, (void *)probe.get_caps);
        return 1;
    }

    th = CreateThread(NULL, 0, probe_thread, &probe, 0, NULL);
    if (!th) {
        fprintf(stderr, "FAIL: CreateThread failed (%lu)\n", GetLastError());
        return 1;
    }
    wait_rc = WaitForSingleObject(th, 3000);
    if (wait_rc != WAIT_OBJECT_0) {
        fprintf(stderr, "FAIL: XInput proxy call timed out (self-recursion spin loop)\n");
        TerminateThread(th, 1);
        CloseHandle(th);
        return 1;
    }
    CloseHandle(th);

    if (probe.exc_code != 0) {
        fprintf(stderr, "FAIL: XInput proxy call raised exception 0x%08lx\n", probe.exc_code);
        return 1;
    }
    if (probe.overrun) {
        fprintf(stderr, "FAIL: XInputGetState overran XINPUT_STATE guard bytes\n");
        return 1;
    }
    if (!status_ok(probe.rc_get) || !status_ok(probe.rc_set) ||
        (probe.rc_caps != ERROR_BAD_ARGUMENTS && !status_ok(probe.rc_caps))) {
        fprintf(stderr, "FAIL: unexpected XInput status codes (get=%lu set=%lu caps=%lu)\n",
                probe.rc_get, probe.rc_set, probe.rc_caps);
        return 1;
    }

    n = GetSystemDirectoryW(sys_path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        fprintf(stderr, "FAIL: GetSystemDirectoryW failed\n");
        return 1;
    }
    if (sys_path[n - 1] != L'\\') sys_path[n++] = L'\\';
    if (wcscpy_s(sys_path + n, (sizeof sys_path / sizeof sys_path[0]) - n, L"XInput1_4.dll") != 0) {
        fprintf(stderr, "FAIL: system XInput path overflow\n");
        return 1;
    }
    sys_mod = GetModuleHandleW(sys_path);
    if (!sys_mod || sys_mod == proxy) {
        fprintf(stderr, "FAIL: system XInput1_4.dll was not loaded separately (proxy=%p sys=%p)\n",
                (void *)proxy, (void *)sys_mod);
        return 1;
    }

    printf("xinput_proxy_test: PASS (proxy=%p sys=%p get=%lu set=%lu caps=%lu)\n",
           (void *)proxy, (void *)sys_mod, probe.rc_get, probe.rc_set, probe.rc_caps);
    return 0;
}
