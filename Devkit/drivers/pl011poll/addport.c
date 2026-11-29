/*
 * addport - register and start pl011poll.dll for the emulator's extra UARTs.
 *
 *   addport.exe              COM1: replaced, COM2: (UART2) and COM3: (UART3) added
 *   addport.exe 2            only COM2:
 *   addport.exe 2 AB0B0000   explicit IoBase (kernel virtual address)
 *
 * COM1: is replaced because the image's interrupt-driven pl011.dll makes the
 * guest clock leap ahead under QEMU: with NMEA arriving once a second,
 * GetTickCount gains several seconds per real second in bursts, and every
 * timeout in the guest fires early. The polled driver has no interrupts.
 *
 * The image's own COM1: driver key (HKLM\Drivers\BuiltIn\pl011) holds the
 * virtual address of UART1; the vexpress UARTs are 0x10000 apart, so UARTn
 * is IoBase1 + (n-1) * 0x10000 in the same static mapping. The registry is
 * not persisted in this image, so this runs once per boot (launch-all does
 * it when dev\addport.exe exists).
 */
#include <windows.h>

static DWORD readIoBase1(void)
{
    HKEY h;
    DWORD v = 0, type, size = sizeof v;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\pl011", 0, 0, &h) != ERROR_SUCCESS)
        return 0;
    RegQueryValueExW(h, L"IoBase", NULL, &type, (LPBYTE)&v, &size);
    RegCloseKey(h);
    return v;
}

static int addport(int index, DWORD iobase, const wchar_t *dllpath)
{
    wchar_t key[80], msg[200];
    HKEY h;
    DWORD disp, idx = index;
    HANDLE dev;
    wsprintfW(key, L"Drivers\\BuiltIn\\PL011POLL%d", index);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key, 0, NULL, 0, 0, NULL, &h, &disp) != ERROR_SUCCESS) {
        OutputDebugStringW(L"ADDPORT: RegCreateKeyEx failed");
        return 1;
    }
    RegSetValueExW(h, L"Dll", 0, REG_SZ, (const BYTE *)dllpath, (lstrlenW(dllpath) + 1) * 2);
    RegSetValueExW(h, L"Prefix", 0, REG_SZ, (const BYTE *)L"COM", 8);
    RegSetValueExW(h, L"Index", 0, REG_DWORD, (const BYTE *)&idx, 4);
    RegSetValueExW(h, L"IoBase", 0, REG_DWORD, (const BYTE *)&iobase, 4);
    RegCloseKey(h);
    dev = ActivateDeviceEx(key, NULL, 0, NULL);
    wsprintfW(msg, L"ADDPORT: COM%d: at %08x -> %s (handle %08x, error %d)", index, iobase,
              dev ? L"ok" : L"FAILED", (DWORD)dev, dev ? 0 : GetLastError());
    OutputDebugStringW(msg);
    if (!dev)
        MessageBoxW(NULL, msg, L"addport", MB_OK);
    return dev ? 0 : 1;
}

/* stop the driver that currently serves a device name such as "COM1:" */
static int deactivate(const wchar_t *name)
{
    HKEY active, k;
    wchar_t sub[64], msg[160];
    DWORD i, n;
    int done = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &active) != ERROR_SUCCESS)
        return 0;
    for (i = 0; n = 64, RegEnumKeyExW(active, i, sub, &n, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++) {
        wchar_t dev[32] = L"";
        DWORD hnd = 0, type, size;
        if (RegOpenKeyExW(active, sub, 0, 0, &k) != ERROR_SUCCESS)
            continue;
        size = sizeof dev;
        RegQueryValueExW(k, L"Name", NULL, &type, (LPBYTE)dev, &size);
        size = sizeof hnd;
        RegQueryValueExW(k, L"Hnd", NULL, &type, (LPBYTE)&hnd, &size);
        RegCloseKey(k);
        if (hnd && !lstrcmpiW(dev, name)) {
            BOOL ok = DeactivateDevice((HANDLE)hnd);
            wsprintfW(msg, L"ADDPORT: %s (handle %08x) deactivated: %d (error %d)", name, hnd, ok, ok ? 0 : GetLastError());
            OutputDebugStringW(msg);
            done = ok;
            break;
        }
    }
    RegCloseKey(active);
    return done;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    wchar_t dll[MAX_PATH], *slash;
    DWORD base1 = readIoBase1();
    int first = 2, last = 3, rc = 0, noargs = !(cmdline && *cmdline);
    DWORD explicitBase = 0;

    /* the device manager loads kernel-mode drivers by name from \Windows,
     * so copy the DLL there (the RAM file system, gone after a reboot) */
    GetModuleFileNameW(NULL, dll, MAX_PATH);
    slash = wcsrchr(dll, L'\\');
    lstrcpyW(slash ? slash + 1 : dll, L"pl011poll.dll");
    if (!CopyFileW(dll, L"\\Windows\\pl011poll.dll", FALSE)) {
        wchar_t m[160];
        wsprintfW(m, L"ADDPORT: copy of %s to \\Windows failed (%d)", dll, GetLastError());
        OutputDebugStringW(m);
    }
    lstrcpyW(dll, L"pl011poll.dll");

    if (cmdline && *cmdline) {
        first = last = (int)wcstoul(cmdline, NULL, 10);
        if (first == 1)
            deactivate(L"COM1:");
        while (*cmdline && *cmdline != L' ') cmdline++;
        while (*cmdline == L' ') cmdline++;
        if (*cmdline)
            explicitBase = wcstoul(cmdline, NULL, 16);
    }
    if (!base1 && !explicitBase) {
        MessageBoxW(NULL, L"no HKLM\\Drivers\\BuiltIn\\pl011\\IoBase and no address given", L"addport", MB_OK);
        return 2;
    }
    if (noargs && base1) {
        /* no arguments: also move COM1: to the polled driver */
        if (deactivate(L"COM1:")) {
            Sleep(200);
            rc |= addport(1, base1, dll);
        } else
            OutputDebugStringW(L"ADDPORT: COM1: left on the built-in driver");
    }
    for (; first <= last; first++)
        rc |= addport(first, explicitBase ? explicitBase : base1 + (first - 1) * 0x10000, dll);
    return rc;
}
