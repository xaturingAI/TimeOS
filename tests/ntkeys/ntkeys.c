/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/ntkeys/ntkeys.c
 * PURPOSE:     Win32 probe for docs/design/linux-vt.md: counts how often the
 *              NT side (win32k) sees the Q key go down, through
 *              GetAsyncKeyState sampled every millisecond (the harness holds
 *              probe keys down for 300 ms), and writes the count to
 *              %SystemDrive%\ntkeys.txt after every change. Started in the
 *              background by tests/alpine/launcher.cmd; tests/alpine/seat.sh
 *              and console.sh read the file as /mnt/x/ntkeys.txt to check
 *              that keys typed while Linux is on the screen do not reach NT.
 *              A low-level keyboard hook would count every event, but on
 *              TimeOS today it stalls win32k's input and console output
 *              (seen 2026-11-28), so the probe polls.
 * Build: x86_64-w64-mingw32-gcc -O2 -o ntkeys.exe ntkeys.c
 */
#include <windows.h>

static void save(const char *path, unsigned count)
{
    char text[32];
    DWORD written;
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);

    if (file == INVALID_HANDLE_VALUE)
        return;
    wsprintfA(text, "%u\n", count);
    WriteFile(file, text, lstrlenA(text), &written, NULL);
    CloseHandle(file);
}

int main(void)
{
    char path[MAX_PATH];
    unsigned count = 0;
    int down = 0;

    if (!GetEnvironmentVariableA("SystemDrive", path, 3))
        lstrcpyA(path, "C:");
    lstrcatA(path, "\\ntkeys.txt");
    save(path, 0);
    for (;;)
    {
        int now = (GetAsyncKeyState('Q') & 0x8000) != 0;

        if (now && !down)
        {
            count++;
            save(path, count);
        }
        down = now;
        Sleep(1);
    }
}
