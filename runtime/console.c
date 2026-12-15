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
#include <richedit.h>
#define LOG_LINE (WM_APP + 1)
static HWND g_log_window, g_log_text;
static volatile LONG g_log_ready;

static LRESULT CALLBACK log_message(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_SIZE) { MoveWindow(g_log_text, 0, 0, LOWORD(lp), HIWORD(lp), TRUE); return 0; }
    if (m == WM_CLOSE) { InterlockedExchange(&g_log_ready, 0); DestroyWindow(w); return 0; }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (m == LOG_LINE) {
        wchar_t *line = (wchar_t *)lp;
        CHARFORMAT2W f = {.cbSize = sizeof f, .dwMask = CFM_COLOR, .crTextColor = (COLORREF)wp};
        const int end = GetWindowTextLengthW(g_log_text);
        SendMessageW(g_log_text, EM_SETSEL, end, end);
        SendMessageW(g_log_text, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&f);
        SendMessageW(g_log_text, EM_REPLACESEL, FALSE, (LPARAM)line);
        SendMessageW(g_log_text, WM_VSCROLL, SB_BOTTOM, 0);
        free(line);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
static DWORD WINAPI log_thread(LPVOID arg) {
    (void)arg;
    LoadLibraryA("Msftedit.dll");
    HINSTANCE self = GetModuleHandleA(NULL);
    WNDCLASSW wc = {.lpfnWndProc = log_message, .hInstance = self, .lpszClassName = L"booside_log", .hCursor = LoadCursor(NULL, IDC_ARROW),
                    .hIcon = LoadIconA(self, MAKEINTRESOURCEA(1)), .hbrBackground = CreateSolidBrush(RGB(24, 24, 24))};
    RegisterClassW(&wc);
    g_log_window = CreateWindowExW(0, L"booside_log", L"Booside " HL_VERSION " - Log", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 900, 500, NULL, NULL, self, NULL);
    g_log_text = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 0, 0, g_log_window, NULL, self, NULL);
    if (!g_log_window || !g_log_text) return 0;
    SendMessageW(g_log_text, EM_SETBKGNDCOLOR, 0, RGB(24, 24, 24));
    SendMessageW(g_log_text, EM_EXLIMITTEXT, 0, 64 << 20);
    SendMessageW(g_log_text, WM_SETFONT, (WPARAM)CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas"), TRUE);
    RECT r;
    GetClientRect(g_log_window, &r);
    MoveWindow(g_log_text, 0, 0, r.right, r.bottom, TRUE);
    ShowWindow(g_log_window, SW_SHOWNOACTIVATE);
    InterlockedExchange(&g_log_ready, 1);
    for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
static void window(void) {
    const char *e = getenv("HL_CONSOLE");
    if (e && !atoi(e)) return;
    DWORD mode;
    if (GetConsoleMode((HANDLE)_get_osfhandle(_fileno(stdout)), &mode)) {
        freopen("booside-runtime.log", "w", stdout);
        setvbuf(stdout, NULL, _IONBF, 0);
    }
    FreeConsole();
    CloseHandle(CreateThread(NULL, 0, log_thread, NULL, 0, NULL));
    for (int i = 0; i < 200 && !g_log_ready; i++) Sleep(5);
}
static void system_info(void) {
    char cpu[96] = "unknown", *p = cpu;
    DWORD n = sizeof cpu;
    /* dont worry its not a virus i wont order pizza to your house */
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
    console_log('N', "Application PrintSystemInfo", "Build Number: %s", HL_VERSION); 
    console_log('N', "Application PrintSystemInfo", "OS: Windows %s (%lu.%lu.%lu)", v.dwBuildNumber >= 22000 ? "11" : "10", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber); /* afaik it works because windows 10 and 11 share the "same" kernel (NT 10.0 in that case) */
    console_log('N', "Application PrintSystemInfo", "CPU: %s ; %lu threads", p, si.dwNumberOfProcessors);
    console_log('N', "Application PrintSystemInfo", "RAM: Total %llu MB // Available %llu MB", m.ullTotalPhys >> 20, m.ullAvailPhys >> 20);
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
    if (g_log_ready) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, line, -1, NULL, 0);
        wchar_t *text = malloc(((size_t)n + 2) * sizeof *text);
        if (text) {
            MultiByteToWideChar(CP_UTF8, 0, line, -1, text, n);
            wcscat(text, L"\n");
            const COLORREF color = level == 'E' ? RGB(255, 100, 100) : level == 'W' ? RGB(255, 220, 90) : level == 'N' ? RGB(90, 210, 255) : RGB(220, 220, 220);
            if (!PostMessageW(g_log_window, LOG_LINE, color, (LPARAM)text)) free(text);
        }
    }
#endif
}
