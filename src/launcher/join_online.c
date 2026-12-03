/* fireteam-online.exe: starts the online player (fireteam.exe --join)
 * from the same folder, without a console window, for players who only join
 * games. Any arguments (a join code) are passed on. The log still goes to
 * fireteam_online.log next to fireteam.exe. */
#include <windows.h>
#include <wchar.h>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show) {
    (void)inst; (void)prev; (void)show;
    wchar_t dir[MAX_PATH * 2], exe[MAX_PATH * 2 + 16], cmd[MAX_PATH * 2 + 1024];
    DWORD n = GetModuleFileNameW(NULL, dir, ARRAYSIZE(dir));
    wchar_t *slash = n && n < ARRAYSIZE(dir) ? wcsrchr(dir, L'\\') : NULL;
    if (!slash) return 1;
    *slash = 0;
    swprintf(exe, ARRAYSIZE(exe), L"%ls\\fireteam.exe", dir);
    swprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\" --join %ls", exe, args ? args : L"");
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, dir, &si, &pi)) {
        wchar_t msg[MAX_PATH * 2 + 200];
        swprintf(msg, ARRAYSIZE(msg),
                 L"Could not start fireteam.exe (error %lu).\n\nKeep this program in the same folder as fireteam.exe:\n%ls",
                 GetLastError(), dir);
        MessageBoxW(NULL, msg, L"Raven Claw", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
