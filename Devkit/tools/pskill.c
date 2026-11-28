/*
 * pskill: terminate the process that owns a window.
 *
 *   pskill.exe VwUserShell          (window class name)
 *
 * Logs PSKILL: lines to the kernel debug output. Exit code 0 on success.
 */
#include <windows.h>

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
    (void) hInst; (void) hPrev; (void) show;
    wchar_t msg[200];
    HWND w = FindWindowW(cmdline, NULL);
    if (!w) w = FindWindowW(NULL, cmdline);
    if (!w) { wsprintfW(msg, L"PSKILL: no window '%s'", cmdline); OutputDebugStringW(msg); return 1; }
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE h = OpenProcess(0, FALSE, pid);
    BOOL ok = h && TerminateProcess(h, 1);
    if (h) CloseHandle(h);
    wsprintfW(msg, L"PSKILL: '%s' pid %08x -> %s (%d)", cmdline, pid, ok ? L"terminated" : L"failed", GetLastError());
    OutputDebugStringW(msg);
    return ok ? 0 : 2;
}
