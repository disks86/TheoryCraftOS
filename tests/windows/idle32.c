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

/* A 32-bit program that stays until it is ended: what scripts/winetest.sh installs as C:\Windows\SysWOW64\msinfo32.exe, the program Wine's tests start as
 * a WoW64 process. It does what they count on the real one doing:
 * - it shows a top-level window and then waits for messages (kernel32's toolhelp test waits for the window with WaitForInputIdle and EnumWindows),
 * - it imports shell32.dll (toolhelp expects SysWOW64\shell32.dll among its modules),
 * - it ends when its window is closed (kernel32's debugger test closes it with WM_CLOSE), and stays otherwise (ntdll's exception test looks at its
 *   suspended thread and then ends it).
 * Built with i686-w64-mingw32-gcc -nostdlib, linked against kernel32.dll, user32.dll and shell32.dll. */
#include <windows.h>
#include <shellapi.h>

static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void __stdcall idle_main(void) {
  static const WCHAR class_name[] = L"msinfo32";
  int argument_count = 0;
  HLOCAL arguments = (HLOCAL)CommandLineToArgvW(GetCommandLineW(), &argument_count);      /* (as the real program reads its switches; it takes none here) */
  if (arguments) LocalFree(arguments);
  WNDCLASSW window_class;
  window_class.style = 0;
  window_class.lpfnWndProc = window_procedure;
  window_class.cbClsExtra = 0;
  window_class.cbWndExtra = 0;
  window_class.hInstance = GetModuleHandleW(NULL);
  window_class.hIcon = NULL;
  window_class.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
  window_class.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  window_class.lpszMenuName = NULL;
  window_class.lpszClassName = class_name;
  HWND window = RegisterClassW(&window_class)
                    ? CreateWindowExW(0, class_name, L"System Information", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, NULL, NULL,
                                      window_class.hInstance, NULL)
                    : NULL;
  if (!window) {      /* (no window station: still stay until ended, as before) */
    for (;;) Sleep(INFINITE);
  }
  MSG message;
  while (GetMessageW(&message, NULL, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  ExitProcess(0);
}
