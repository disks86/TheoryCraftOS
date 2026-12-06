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

/* A 32-bit program that does nothing until it is ended: what scripts/winetest.sh installs as C:\Windows\SysWOW64\msinfo32.exe, the program ntdll's exception test starts
 * as a WoW64 process to look at (and set) the registers of its suspended thread. Like the real one (a window that waits for the user), it does not end by itself.
 * Built with i686-w64-mingw32-gcc -nostdlib, linked against kernel32.dll alone. */
#include <windows.h>

void __stdcall idle_main(void) {
  for (;;) Sleep(INFINITE);
}
