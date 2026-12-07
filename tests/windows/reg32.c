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

/* The registry's two views (WoW64 redirection), seen by a 32-bit program (reg32.exe) and by a 64-bit one (reg64.exe, the same source): what Wine's
 * advapi32:registry and ntdll:reg test_redirection check for both, with the values 64-bit Windows 8 and later gives, plus the names NtQueryKey reports,
 * RegDeleteKeyEx, RegGetValue's RRF_SUBKEY_WOW64* flags, the reflection functions and each view's program files. tests/wow64_qemu.sh runs both.
 * Ends with exit code 42 if every check passed. */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

NTSTATUS NTAPI NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG, PUNICODE_STRING, ULONG, PULONG);
NTSTATUS NTAPI NtOpenKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
NTSTATUS NTAPI NtDeleteKey(HANDLE);
NTSTATUS NTAPI NtQueryKey(HANDLE, int, PVOID, ULONG, PULONG);

#ifdef _WIN64
#define NAME "reg64"
#else
#define NAME "reg32"
#endif
static const DWORD ptr_size = 8 * sizeof(void *);
static int g_passed, g_failed;
static void check_(int line, int ok, const char *what) {
  if (ok) ++g_passed;
  else { ++g_failed; printf(NAME ": FAILED (line %d) %s\n", line, what); }
}
#define check(ok, what) check_(__LINE__, (ok), (what))

/* The DWORD "value" of root\name opened with KEY_ALL_ACCESS | flags; 0 if there is no such key or value. */
static DWORD get_key_value(HKEY root, const char *name, DWORD flags) {
  HKEY key;
  DWORD type, dw = 1, len = sizeof(dw);
  if (RegOpenKeyExA(root, name, 0, flags | KEY_ALL_ACCESS, &key) != ERROR_SUCCESS) return 0;
  if (RegQueryValueExA(key, "value", NULL, &type, (BYTE *)&dw, &len) != ERROR_SUCCESS) dw = 0;
  RegCloseKey(key);
  return dw;
}
#define check_key_value(root, name, flags, expect) do { char what_[200]; DWORD got_ = get_key_value(root, name, flags); \
  snprintf(what_, sizeof(what_), "%s with 0x%lx: %lu, expected %lu", name, (unsigned long)(flags), (unsigned long)got_, (unsigned long)(expect)); \
  check_(__LINE__, got_ == (DWORD)(expect), what_); } while (0)

static void set_dword(HKEY key, DWORD value) { RegSetValueExA(key, "value", 0, REG_DWORD, (const BYTE *)&value, sizeof(value)); }

/* The same through NtOpenKey with an absolute name. */
static DWORD nt_key_value(const WCHAR *name, DWORD flags) {
  UNICODE_STRING str;
  OBJECT_ATTRIBUTES attr;
  HANDLE key;
  RtlInitUnicodeString(&str, name);
  InitializeObjectAttributes(&attr, &str, OBJ_CASE_INSENSITIVE, NULL, NULL);
  if (NtOpenKey(&key, flags | KEY_ALL_ACCESS, &attr)) return 0;
  DWORD len = sizeof(DWORD), type, dw = 0;
  if (RegQueryValueExA((HKEY)key, "value", NULL, &type, (BYTE *)&dw, &len) != ERROR_SUCCESS) dw = 0;
  CloseHandle(key);
  return dw;
}

/* The name NtQueryKey(KeyNameInformation) gives a key. */
static BOOL key_name_is(HKEY key, const WCHAR *expect) {
  BYTE buffer[1024];
  ULONG len = 0;
  if (NtQueryKey((HANDLE)key, 3 /* KeyNameInformation */, buffer, sizeof(buffer), &len)) return FALSE;
  const ULONG bytes = *(ULONG *)buffer;
  return bytes == wcslen(expect) * 2 && _wcsnicmp((const WCHAR *)(buffer + 4), expect, bytes / 2) == 0;
}

static void test_software(void) {
  HKEY key, key32, key64, root32, root64;
  LONG err;
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine", 0, NULL, 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, NULL, &root64, NULL) == ERROR_SUCCESS, "Software\\Wine (64)");
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &root32, NULL) == ERROR_SUCCESS, "Software\\Wine (32)");
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", 0, NULL, 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, NULL, &key64, NULL) == ERROR_SUCCESS, "Winetest (64)");
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &key32, NULL) == ERROR_SUCCESS, "Winetest (32)");
  set_dword(key64, 64);
  set_dword(key32, 32);
  check(key_name_is(key32, L"\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node\\Wine\\Winetest"), "NtQueryKey names the 32-bit key below WOW6432Node");
  check(key_name_is(key64, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Wine\\Winetest"), "NtQueryKey names the 64-bit key");

  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS, "Software");
  check(key_name_is(key, ptr_size == 32 ? L"\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node" : L"\\REGISTRY\\MACHINE\\SOFTWARE"), "HKLM\\Software is WOW6432Node in a 32-bit program");
  check_key_value(key, "Wine\\Winetest", 0, ptr_size);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_64KEY, ptr_size);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_32KEY, 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", 0, ptr_size == 32 ? 0 : 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_64KEY, ptr_size == 32 ? 0 : 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_32KEY, ptr_size == 32 ? 0 : 32);
  RegCloseKey(key);

  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software", 0, NULL, 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS, "Software (64)");
  check_key_value(key, "Wine\\Winetest", 0, 64);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_64KEY, 64);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_32KEY, 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", 0, 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_64KEY, 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_32KEY, 32);
  RegCloseKey(key);

  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS, "Software (32)");
  check_key_value(key, "Wine\\Winetest", 0, 32);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_64KEY, 32);
  check_key_value(key, "Wine\\Winetest", KEY_WOW64_32KEY, 32);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", 0, 0);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_64KEY, 0);
  check_key_value(key, "Wow6432Node\\Wine\\Winetest", KEY_WOW64_32KEY, 0);
  RegCloseKey(key);

  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", 0, ptr_size);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wow6432Node\\Wine\\Winetest", 0, 32);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_64KEY, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_32KEY, 32);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wow6432Node\\Wine\\Winetest", KEY_WOW64_64KEY, 32);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wow6432Node\\Wine\\Winetest", KEY_WOW64_32KEY, 32);

  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS, "Software\\Wine");
  check_key_value(key, "Winetest", 0, ptr_size);
  check_key_value(key, "Winetest", KEY_WOW64_64KEY, ptr_size);
  check_key_value(key, "Winetest", KEY_WOW64_32KEY, 32);
  RegCloseKey(key);
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine", 0, NULL, 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS, "Software\\Wine (64)");
  check_key_value(key, "Winetest", 0, 64);
  check_key_value(key, "Winetest", KEY_WOW64_64KEY, 64);
  check_key_value(key, "Winetest", KEY_WOW64_32KEY, 32);
  RegCloseKey(key);

  /* NtOpenKey: a 64-bit program's KEY_WOW64_32KEY is advapi32's alone; a 32-bit one's is the WoW64 layer's */
  check(nt_key_value(L"\\Registry\\Machine\\Software\\Wine\\Winetest", 0) == ptr_size, "NtOpenKey in the program's own view");
  check(nt_key_value(L"\\Registry\\Machine\\Software\\Wine\\Winetest", KEY_WOW64_64KEY) == 64, "NtOpenKey with KEY_WOW64_64KEY");
  check(nt_key_value(L"\\Registry\\Machine\\Software\\Wine\\Winetest", KEY_WOW64_32KEY) == ptr_size, "NtOpenKey with KEY_WOW64_32KEY");
  check(nt_key_value(L"\\Registry\\Machine\\Software\\Wow6432Node\\Wine\\Winetest", 0) == 32, "NtOpenKey of Wow6432Node by name");

  /* RegGetValue's views */
  DWORD dw = 0, size = sizeof(dw);
  check(RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", "value", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, NULL, &dw, &size) == ERROR_SUCCESS && dw == 64,
        "RegGetValue with RRF_SUBKEY_WOW6464KEY");
  size = sizeof(dw);
  check(RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", "value", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6432KEY, NULL, &dw, &size) == ERROR_SUCCESS && dw == 32,
        "RegGetValue with RRF_SUBKEY_WOW6432KEY");

  /* RegDeleteKeyEx takes the key of the view it is asked for */
  err = RegDeleteKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_32KEY, 0);
  check(err == ERROR_SUCCESS, "RegDeleteKeyEx of the 32-bit key");
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_32KEY, 0);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_64KEY, 64);
  check(RegDeleteKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_64KEY, 0) == ERROR_SUCCESS, "RegDeleteKeyEx of the 64-bit key");
  check(RegDeleteKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wine\\Winetest", KEY_WOW64_64KEY, 0) == ERROR_FILE_NOT_FOUND, "RegDeleteKeyEx of a key that is gone");
  RegCloseKey(key32);
  RegCloseKey(key64);
  RegDeleteKeyExA(root32, "", KEY_WOW64_32KEY, 0);
  RegDeleteKeyExA(root64, "", KEY_WOW64_64KEY, 0);
  RegCloseKey(root32);
  RegCloseKey(root64);

  /* made through Software\test1 in the 32-bit view, found below WOW6432Node only */
  check(RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"Software\\test1\\test2", 0, NULL, 0, KEY_WRITE | KEY_WOW64_32KEY, NULL, &key, NULL) == ERROR_SUCCESS, "Software\\test1\\test2 (32)");
  RegCloseKey(key);
  check(RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\test1", 0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_FILE_NOT_FOUND, "no Software\\test1 in the 64-bit view");
  check(RegDeleteTreeA(HKEY_LOCAL_MACHINE, ptr_size == 32 ? "Software\\test1" : "Software\\WOW6432Node\\test1") == ERROR_SUCCESS, "RegDeleteTree of the 32-bit test1");
}

static void test_classes(void) {
  HKEY key, key32, key64, root, root32, root64;
  LONG err;
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wine", 0, NULL, 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, NULL, &key64, NULL) == ERROR_SUCCESS, "Classes\\Wine (64)");
  err = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, &key);
  check(err == ERROR_SUCCESS, "Classes\\Wow6432Node\\Wine (32) is the shared Classes\\Wine");
  if (!err) RegCloseKey(key);
  err = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", 0, KEY_ALL_ACCESS, &key);
  check(err == (ptr_size == 64 ? ERROR_FILE_NOT_FOUND : ERROR_SUCCESS), "Classes\\Wow6432Node\\Wine in the program's own view");
  if (!err) RegCloseKey(key);
  check(RegCreateKeyExA(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &key32, NULL) == ERROR_SUCCESS,
        "Classes\\Wow6432Node\\Wine (32)");
  set_dword(key32, 32);
  set_dword(key64, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wine", 0, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wine", KEY_WOW64_64KEY, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wine", KEY_WOW64_32KEY, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", 0, ptr_size == 64 ? 0 : 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", KEY_WOW64_64KEY, 0);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wow6432Node\\Wine", KEY_WOW64_32KEY, 64);
  RegDeleteKeyA(key32, "");
  RegCloseKey(key32);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Wine", 0, 0);
  RegDeleteKeyA(key64, "");
  RegCloseKey(key64);

  /* HKCR\Interface: each view has its own */
  check(RegOpenKeyExA(HKEY_CLASSES_ROOT, "Interface", 0, KEY_WOW64_64KEY | KEY_ALL_ACCESS, &root64) == ERROR_SUCCESS, "HKCR\\Interface (64)");
  check(RegOpenKeyExA(HKEY_CLASSES_ROOT, "Interface", 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, &root32) == ERROR_SUCCESS, "HKCR\\Interface (32)");
  check(RegOpenKeyExA(HKEY_CLASSES_ROOT, "Interface", 0, KEY_ALL_ACCESS, &root) == ERROR_SUCCESS, "HKCR\\Interface");
  check(key_name_is(root32, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface"), "NtQueryKey names the 32-bit Interface");
  check(key_name_is(root, ptr_size == 32 ? L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface" : L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Interface"),
        "HKCR\\Interface is the program's own");
  check(RegCreateKeyExA(root32, "Wine", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &key32, NULL) == ERROR_SUCCESS, "Interface\\Wine (32)");
  err = RegOpenKeyExA(root, "Wine", 0, KEY_ALL_ACCESS, &key);
  check(err == (ptr_size == 64 ? ERROR_FILE_NOT_FOUND : ERROR_SUCCESS), "Interface\\Wine (32) in the program's own view");
  if (!err) RegCloseKey(key);
  check(RegCreateKeyExA(root64, "Wine", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key64, NULL) == ERROR_SUCCESS, "Interface\\Wine (64)");
  set_dword(key32, 32);
  set_dword(key64, 64);
  check_key_value(root64, "Wine", 0, 64);
  check_key_value(root64, "Wine", KEY_WOW64_64KEY, 64);
  check_key_value(root64, "Wine", KEY_WOW64_32KEY, 32);
  check_key_value(root32, "Wine", 0, 32);
  check_key_value(root32, "Wine", KEY_WOW64_64KEY, 32);
  check_key_value(root32, "Wine", KEY_WOW64_32KEY, 32);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Interface\\Wine", 0, ptr_size);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Interface\\Wine", KEY_WOW64_64KEY, 64);
  check_key_value(HKEY_LOCAL_MACHINE, "Software\\Classes\\Interface\\Wine", KEY_WOW64_32KEY, 32);
  check(nt_key_value(L"\\Registry\\Machine\\Software\\Classes\\Interface\\Wine", 0) == ptr_size, "NtOpenKey of Interface\\Wine");
  RegDeleteKeyA(key32, "");
  RegDeleteKeyA(key64, "");
  RegCloseKey(key32);
  RegCloseKey(key64);
  RegCloseKey(root);
  RegCloseKey(root32);
  RegCloseKey(root64);

  /* TypeLib and AppID are shared; the 32-bit view's HKLM\Software\Classes is the shared key */
  check(RegCreateKeyExA(HKEY_CLASSES_ROOT, "TypeLib\\{0E4A43D8-4C1E-4C3B-9B8F-6F2A7B1C0001}", 0, NULL, 0, KEY_WOW64_32KEY | KEY_ALL_ACCESS, NULL, &key, NULL) == ERROR_SUCCESS,
        "TypeLib key (32)");
  check(key_name_is(key, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\TypeLib\\{0E4A43D8-4C1E-4C3B-9B8F-6F2A7B1C0001}"), "TypeLib is shared");
  RegDeleteKeyA(key, "");
  RegCloseKey(key);
  check(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Classes", 0, KEY_READ, &key) == ERROR_SUCCESS && key_name_is(key, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes"),
        "HKLM\\Software\\Classes is shared");
  RegCloseKey(key);
  check(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Wow6432Node\\Classes", 0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS &&
            key_name_is(key, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node"),
        "Software\\Wow6432Node\\Classes (64) is the link to Classes\\Wow6432Node");
  RegCloseKey(key);
}

static void test_shared_and_defaults(void) {
  HKEY key;
  char text[MAX_PATH];
  DWORD size = sizeof(text);
  check(RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows\\CurrentVersion", "ProgramFilesDir", RRF_RT_REG_SZ, NULL, text, &size) == ERROR_SUCCESS &&
            strcmp(text, ptr_size == 32 ? "C:\\Program Files (x86)" : "C:\\Program Files") == 0,
        "each view's ProgramFilesDir");
  size = sizeof(text);
  check(RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber", RRF_RT_REG_SZ, NULL, text, &size) == ERROR_SUCCESS,
        "the 32-bit view has the version too");
  check(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0, KEY_READ, &key) == ERROR_SUCCESS &&
            key_name_is(key, L"\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"),
        "ProfileList is shared");
  RegCloseKey(key);
  check(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Control", 0, KEY_READ, &key) == ERROR_SUCCESS &&
            key_name_is(key, L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control"),
        "SYSTEM is the same for both");
  RegCloseKey(key);

  /* reflection: gone since Windows 7, the functions do nothing for any key */
  BOOL disabled = TRUE;
  check(RegQueryReflectionKey(HKEY_LOCAL_MACHINE, &disabled) == ERROR_SUCCESS && !disabled, "RegQueryReflectionKey");
  check(RegDisableReflectionKey(HKEY_CLASSES_ROOT) == ERROR_SUCCESS && RegEnableReflectionKey(HKEY_CLASSES_ROOT) == ERROR_SUCCESS, "Disable/EnableReflectionKey");
  check(RegQueryReflectionKey(HKEY_LOCAL_MACHINE, NULL) == ERROR_INVALID_PARAMETER, "RegQueryReflectionKey without a BOOL");
  check(RegDisableReflectionKey((HKEY)(ULONG_PTR)0x1234) == ERROR_INVALID_HANDLE, "RegDisableReflectionKey of a handle that is no key");
}

int main(void) {
  BOOL wow64 = FALSE;
  check(IsWow64Process(GetCurrentProcess(), &wow64) && wow64 == (ptr_size == 32), "IsWow64Process");
  test_software();
  test_classes();
  test_shared_and_defaults();
  if (g_failed == 0) printf(NAME ": all %d checks passed\n", g_passed);
  else printf(NAME ": %d of %d checks FAILED\n", g_failed, g_passed + g_failed);
  return g_failed == 0 ? 42 : 1;
}
