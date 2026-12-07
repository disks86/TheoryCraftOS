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

/* Linked into the tests that are built for one C runtime (a defines.txt with -D_MSVCR_VER=<n>: msvcp90's, msvcr80's, msvcr90's). mingw-w64's startup code
 * (crt2.o) installs an invalid parameter handler of its own in that runtime before main; Wine starts its tests with none (its winecrt0 installs
 * nothing), and the msvcr90 tests check that _set_invalid_parameter_handler finds none. GCC's constructors run after the startup code, from main. */
typedef void (__cdecl *invalid_parameter_handler)(const unsigned short *, const unsigned short *, const unsigned short *, unsigned int, unsigned long long);
invalid_parameter_handler __cdecl _set_invalid_parameter_handler(invalid_parameter_handler handler);

__attribute__((constructor)) static void tcos_no_invalid_parameter_handler(void)
{
    _set_invalid_parameter_handler(0);
}
