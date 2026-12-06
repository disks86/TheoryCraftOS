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

/* A 32-bit program that waits until it is ended: what scripts/winetest.sh installs as C:\Windows\SysWOW64\msinfo32.exe, the program ntdll's exception test
 * starts as a WoW64 process to look at (and set) the registers of its suspended thread, and kernel32's debugger test debugs and then closes. Like the real one, it
 * shows a window and ends when that window is closed (WM_CLOSE). Built with i686-w64-mingw32-gcc -nostdlib, linked against kernel32.dll and user32.dll. */
#include <windows.h>

static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void __stdcall idle_main(void) {
  const HINSTANCE instance = GetModuleHandleW(NULL);
  WNDCLASSW type = {0};
  type.lpfnWndProc = window_procedure;
  type.hInstance = instance;
  type.lpszClassName = L"MSInfo";
  HWND window = RegisterClassW(&type) ? CreateWindowExW(0, L"MSInfo", L"System Information", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, NULL, NULL,
                                                        instance, NULL)
                                      : NULL;
  if (!window) {      /* (no window system: it still waits until it is ended) */
    for (;;) Sleep(INFINITE);
  }
  MSG message;
  while (GetMessageW(&message, NULL, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  ExitProcess((UINT)message.wParam);
}
