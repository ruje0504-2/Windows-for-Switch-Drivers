/* Read-only loaded-module identity for the audio/Wi-Fi acceptance controller. */
#ifndef UNICODE
#define UNICODE 1
#endif
#ifndef _UNICODE
#define _UNICODE 1
#endif
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <wchar.h>

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2 || (wcscmp(argv[1], L"switchaudio.sys") && wcscmp(argv[1], L"switchwifi.sys"))) return 2;
    HANDLE token = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        TOKEN_PRIVILEGES p = {0}; p.PrivilegeCount = 1;
        if (LookupPrivilegeValueW(NULL, SE_DEBUG_NAME, &p.Privileges[0].Luid)) {
            p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(token, FALSE, &p, sizeof(p), NULL, NULL);
        }
        CloseHandle(token);
    }
    LPVOID bases[4096]; DWORD needed = 0;
    if (!EnumDeviceDrivers(bases, sizeof(bases), &needed) || needed > sizeof(bases)) return 3;
    unsigned count = 0;
    for (DWORD i = 0; i < needed / sizeof(bases[0]); ++i) {
        wchar_t name[256], path[32768];
        if (!bases[i] || !GetDeviceDriverBaseNameW(bases[i], name, 256) || _wcsicmp(name, argv[1])) continue;
        DWORD n = GetDeviceDriverFileNameW(bases[i], path, 32768);
        if (!n || n >= 32767) return 4;
        char utf8[131072];
        if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), NULL, NULL)) return 5;
        printf("MODULE\t%s\n", utf8); ++count;
    }
    return count == 1 ? 0 : 6;
}
