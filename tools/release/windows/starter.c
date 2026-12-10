/* "Animal Parade Remarched.exe": starts the launcher (tools/launcher.pyw) with the release's own Python,
 * python/pythonw.exe (no console window), passing its arguments on, and waits for it. Built with Zig by
 * tools/make-release-win.sh (with the icon, starter.rc). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show) {
    (void)inst, (void)prev, (void)show;
    wchar_t here[32768];
    DWORD n = GetModuleFileNameW(NULL, here, 32768);
    if (n == 0 || n >= 32768) return 1;
    wchar_t *slash = wcsrchr(here, L'\\');
    if (slash) *slash = 0;
    static wchar_t py[33000], cmd[65536];
    _snwprintf(py, 33000, L"%ls\\python\\pythonw.exe", here);
    _snwprintf(cmd, 65536, L"\"%ls\" \"%ls\\tools\\launcher.pyw\" %ls", py, here, args ? args : L"");
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(py, cmd, NULL, NULL, FALSE, 0, NULL, here, &si, &pi)) {
        wchar_t msg[33100];
        _snwprintf(msg, 33100, L"Couldn't start %ls (error %lu). Is the folder complete?", py, GetLastError());
        MessageBoxW(NULL, msg, L"Animal Parade Remarched", MB_ICONERROR);
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
