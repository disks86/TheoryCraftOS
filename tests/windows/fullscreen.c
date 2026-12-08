/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* Fullscreen windows of a Windows program, the ways games make them (tests/fullscreen_qemu.sh): a popup at the screen's size, an overlapped window whose
 * style is swapped for WS_POPUP and moved over its monitor's rectangle, and a maximized overlapped window. Each one's window and client rectangles are checked
 * against the monitor (and, maximized, the work area); then the display mode is changed to the largest one listed, as Direct3D 9 and DirectDraw do for
 * exclusive full screen, and a popup covers the new screen: every mode listed must fit the monitor. That window stays up for a while (seconds: the first
 * argument) with a band drawn at each client edge, so a screenshot shows whether an edge is off the screen. Ends with exit code 42 if every check passed.
 *   x86_64-w64-mingw32-gcc -O1 -o fullscreen.exe tests/windows/fullscreen.c -luser32 -lgdi32 */
#include <stdio.h>
#include <windows.h>

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "fullscreen: ok: %s\n" : "fullscreen: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}
static void show_rect(const char *name, const RECT *r) {
  printf("fullscreen: %s = (%ld,%ld)-(%ld,%ld) %ldx%ld\n", name, r->left, r->top, r->right, r->bottom, r->right - r->left, r->bottom - r->top);
  fflush(stdout);
}
static int same_rect(const RECT *a, const RECT *b) { return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom; }

static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_PAINT) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT c;
    GetClientRect(hwnd, &c);
    HBRUSH back = CreateSolidBrush(RGB(16, 32, 96)), edge = CreateSolidBrush(RGB(255, 220, 0));
    FillRect(dc, &c, back);
    const int k = 6;      /* a band at each client edge: all four are seen when the window is on the screen */
    RECT bands[4] = {{c.left, c.top, c.right, c.top + k}, {c.left, c.bottom - k, c.right, c.bottom}, {c.left, c.top, c.left + k, c.bottom}, {c.right - k, c.top, c.right, c.bottom}};
    for (int i = 0; i < 4; ++i) FillRect(dc, &bands[i], edge);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    char text[128];
    snprintf(text, sizeof text, "client %ldx%ld", c.right - c.left, c.bottom - c.top);
    TextOutA(dc, 40, 40, text, (int)strlen(text));
    DeleteObject(back);
    DeleteObject(edge);
    EndPaint(hwnd, &ps);
    return 0;
  }
  return DefWindowProcA(hwnd, message, wparam, lparam);
}

static void pump(DWORD ms) {
  const DWORD until = GetTickCount() + ms;
  while ((LONG)(until - GetTickCount()) > 0) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    Sleep(10);
  }
}

int main(int argc, char **argv) {
  const int keep = argc > 1 ? atoi(argv[1]) : 0;      /* seconds the last window stays up for a screenshot */
  WNDCLASSA wc = {0};
  wc.lpfnWndProc = proc;
  wc.hInstance = GetModuleHandleA(NULL);
  wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
  wc.lpszClassName = "FullscreenTest";
  check(RegisterClassA(&wc) != 0, "RegisterClass");

  const int cx = GetSystemMetrics(SM_CXSCREEN), cy = GetSystemMetrics(SM_CYSCREEN);
  printf("fullscreen: screen %dx%d\n", cx, cy);
  POINT origin = {0, 0};
  HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi = {sizeof mi};
  check(GetMonitorInfoA(monitor, &mi), "GetMonitorInfo of the primary monitor");
  show_rect("monitor", &mi.rcMonitor);
  show_rect("work", &mi.rcWork);
  const RECT screen = {0, 0, cx, cy};
  check(same_rect(&mi.rcMonitor, &screen), "the primary monitor is the screen");
  DEVMODEA dm = {0};
  dm.dmSize = sizeof dm;
  check(EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm), "EnumDisplaySettings(ENUM_CURRENT_SETTINGS)");
  printf("fullscreen: mode %lux%lu\n", dm.dmPelsWidth, dm.dmPelsHeight);
  check((int)dm.dmPelsWidth == cx && (int)dm.dmPelsHeight == cy, "the current mode is the screen's size");

  /* 1: a popup at the screen's size */
  HWND popup = CreateWindowExA(0, "FullscreenTest", "popup", WS_POPUP | WS_VISIBLE, 0, 0, cx, cy, NULL, NULL, wc.hInstance, NULL);
  check(popup != NULL, "CreateWindow of a screen-sized popup");
  pump(1500);
  RECT w, c;
  GetWindowRect(popup, &w);
  GetClientRect(popup, &c);
  show_rect("popup window", &w);
  show_rect("popup client", &c);
  check(same_rect(&w, &screen), "the popup's window rectangle is the screen");
  check(c.right == cx && c.bottom == cy, "the popup's client area is the screen's size");
  DestroyWindow(popup);
  pump(300);

  /* 2: an overlapped window, maximized: the desktop's frame, title bar and all, fills the work area (Win32kUserGeometry.cpp maximized_rect) */
  HWND max = CreateWindowExA(0, "FullscreenTest", "maximized", WS_OVERLAPPEDWINDOW, 100, 100, 400, 300, NULL, NULL, wc.hInstance, NULL);
  ShowWindow(max, SW_MAXIMIZE);
  pump(1500);
  GetWindowRect(max, &w);
  GetClientRect(max, &c);
  POINT tl = {0, 0};
  ClientToScreen(max, &tl);
  show_rect("maximized window", &w);
  show_rect("maximized client", &c);
  printf("fullscreen: maximized client at (%ld,%ld)\n", tl.x, tl.y);
  check(IsZoomed(max), "IsZoomed");
  check(tl.x >= mi.rcWork.left && tl.y >= mi.rcWork.top && tl.x + c.right <= mi.rcWork.right && tl.y + c.bottom <= mi.rcWork.bottom, "the maximized client area is inside the work area");
  check(same_rect(&w, &mi.rcWork), "the maximized window fills the work area (the desktop's frame is drawn inside it)");
  DestroyWindow(max);
  pump(300);

  /* 3: borderless fullscreen as games switch to it: the style becomes WS_POPUP and the window goes over its monitor */
  HWND game = CreateWindowExA(0, "FullscreenTest", "game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 640, 480, NULL, NULL, wc.hInstance, NULL);
  pump(800);
  MONITORINFO gm = {sizeof gm};
  GetMonitorInfoA(MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST), &gm);
  SetWindowLongPtrA(game, GWL_STYLE, (GetWindowLongPtrA(game, GWL_STYLE) & ~(LONG_PTR)WS_OVERLAPPEDWINDOW) | WS_POPUP);
  SetWindowPos(game, HWND_TOP, gm.rcMonitor.left, gm.rcMonitor.top, gm.rcMonitor.right - gm.rcMonitor.left, gm.rcMonitor.bottom - gm.rcMonitor.top,
               SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
  pump(1500);
  GetWindowRect(game, &w);
  GetClientRect(game, &c);
  tl.x = tl.y = 0;
  ClientToScreen(game, &tl);
  show_rect("game window", &w);
  show_rect("game client", &c);
  printf("fullscreen: game client at (%ld,%ld)\n", tl.x, tl.y);
  check(same_rect(&w, &gm.rcMonitor), "the borderless window's rectangle is its monitor");
  check(tl.x == gm.rcMonitor.left && tl.y == gm.rcMonitor.top && c.right == gm.rcMonitor.right - gm.rcMonitor.left && c.bottom == gm.rcMonitor.bottom - gm.rcMonitor.top,
        "the borderless window's client area is its monitor");
  pump(1000);
  DestroyWindow(game);
  pump(300);

  /* 4: exclusive fullscreen as Direct3D 9 and DirectDraw make it: the display mode is changed (CDS_FULLSCREEN), to the largest the display lists,
   * and a popup covers the new screen */
  DEVMODEA best = {0}, each = {0};
  best.dmSize = each.dmSize = sizeof each;
  for (DWORD i = 0; EnumDisplaySettingsA(NULL, i, &each); ++i)
    if (each.dmBitsPerPel == 32 && (DWORD64)each.dmPelsWidth * each.dmPelsHeight > (DWORD64)best.dmPelsWidth * best.dmPelsHeight) best = each;
  printf("fullscreen: largest mode %lux%lu\n", best.dmPelsWidth, best.dmPelsHeight);
  best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
  const LONG changed = ChangeDisplaySettingsExA(NULL, &best, NULL, CDS_FULLSCREEN, NULL);
  printf("fullscreen: ChangeDisplaySettings = %ld\n", changed);
  const int mx = GetSystemMetrics(SM_CXSCREEN), my = GetSystemMetrics(SM_CYSCREEN);
  printf("fullscreen: screen after the mode change %dx%d\n", mx, my);
  HWND exclusive = CreateWindowExA(WS_EX_TOPMOST, "FullscreenTest", "exclusive", WS_POPUP | WS_VISIBLE, 0, 0, mx, my, NULL, NULL, wc.hInstance, NULL);
  pump(1500);
  GetWindowRect(exclusive, &w);
  show_rect("exclusive window", &w);
  check(changed == DISP_CHANGE_SUCCESSFUL, "ChangeDisplaySettings to a listed mode");
  check(mx == (int)best.dmPelsWidth && my == (int)best.dmPelsHeight, "the screen is the mode's size");
  pump(3000);
  printf("fullscreen: shown\n");
  fflush(stdout);
  if (keep > 0) pump((DWORD)keep * 1000);
  DestroyWindow(exclusive);
  check(ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL) == DISP_CHANGE_SUCCESSFUL, "ChangeDisplaySettings back to the registry's mode");
  check(GetSystemMetrics(SM_CXSCREEN) == cx && GetSystemMetrics(SM_CYSCREEN) == cy, "the screen is back to its size");

  printf("fullscreen: %d checks, %d failed\n", g_passed + g_failed, g_failed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
