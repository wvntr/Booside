/* The console window beside the game: the lines a player can use, "00:00:01.015 |N| Application PrintSystemInfo: ...".
 * N notice, I information, W warning, E error. Everything the runtime prints with printf is for debugging and goes to
 * build/run/booside-runtime.log, these lines too. HL_CONSOLE=0: no window (tests). */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "console.h"

#ifndef HL_VERSION
#define HL_VERSION "dev"
#endif

#ifdef _WIN32
#include <io.h>
static HANDLE g_con = INVALID_HANDLE_VALUE;
void display_quit(void);                                   /* display.c */

static BOOL WINAPI closed(DWORD why) {                     /* its close button ends the game as the game window's does */
    if (why != CTRL_CLOSE_EVENT) return FALSE;
    display_quit();
    Sleep(4000);                                           /* Windows ends the program when this returns */
    return TRUE;
}
static void window(void) {
    const char *e = getenv("HL_CONSOLE");
    if (e && !atoi(e)) return;
    DWORD mode;
    if (GetConsoleMode((HANDLE)_get_osfhandle(_fileno(stdout)), &mode)) {      /* started by hand in a terminal: that one, the debug output to the file */
        freopen("booside-runtime.log", "w", stdout);
        setvbuf(stdout, NULL, _IONBF, 0);
    } else {                                               /* the launcher starts the game with a hidden console */
        FreeConsole();
        if (!AllocConsole()) return;
    }
    g_con = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (g_con == INVALID_HANDLE_VALUE) return;
    if (GetConsoleMode(g_con, &mode)) SetConsoleMode(g_con, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (in != INVALID_HANDLE_VALUE) {                      /* selecting text in it would hold every line, and the game with it */
        if (GetConsoleMode(in, &mode)) SetConsoleMode(in, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
        CloseHandle(in);
    }
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleA("Booside " HL_VERSION);
    SetConsoleCtrlHandler(closed, TRUE);
}
static void system_info(void) {
    char cpu[96] = "unknown", *p = cpu;
    DWORD n = sizeof cpu;
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, NULL, cpu, &n);
    while (*p == ' ') p++;
    for (size_t k = strlen(p); k && p[k - 1] == ' '; ) p[--k] = 0;
    OSVERSIONINFOW v = {sizeof v};
    LONG (WINAPI *ver)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    if (ver) ver(&v);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    MEMORYSTATUSEX m = {sizeof m};
    GlobalMemoryStatusEx(&m);
    console_log('N', "Application PrintSystemInfo", "Booside Version: %s", HL_VERSION);
    console_log('N', "Application PrintSystemInfo", "Operating System: Windows %s (%lu.%lu.%lu)", v.dwBuildNumber >= 22000 ? "11" : "10", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    console_log('N', "Application PrintSystemInfo", "CPU: %s ; %lu threads", p, si.dwNumberOfProcessors);
    console_log('N', "Application PrintSystemInfo", "RAM: Total %llu MB ; Available %llu MB", m.ullTotalPhys >> 20, m.ullAvailPhys >> 20);
}
#endif

void console_open(void) {
#ifdef _WIN32
    window();
    system_info();
#endif
}
void console_log(char level, const char *where, const char *fmt, ...) {
    static volatile LONGLONG start;
    char text[900], line[1024];
    ULONGLONG now = GetTickCount64();
    InterlockedCompareExchange64(&start, (LONGLONG)now, 0);
    unsigned long long ms = now - (ULONGLONG)start;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    snprintf(line, sizeof line, "%02llu:%02llu:%02llu.%03llu |%c| %s: %s", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000, level, where, text);
    printf("%s\n", line);
#ifdef _WIN32
    if (g_con != INVALID_HANDLE_VALUE) {
        char out[1100];
        DWORD done;
        int n = snprintf(out, sizeof out, "\x1b[%sm%s\x1b[0m\r\n", level == 'E' ? "91" : level == 'W' ? "93" : level == 'N' ? "96" : "0", line);      /* one write: lines of two threads do not mix */
        WriteFile(g_con, out, (DWORD)n, &done, NULL);
    }
#endif
}
