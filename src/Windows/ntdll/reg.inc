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

/* ntdll.dll: the Rtl helpers over the registry services: the path of the current user's key, and reading and writing values by a path relative to one of the usual places.
 * Included by ntdll.c after rtl2.inc. */

typedef ULONG ACCESS_MASK;
NTSTATUS NTAPI NtOpenKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
NTSTATUS NTAPI NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG, PUNICODE_STRING, ULONG, PULONG);
NTSTATUS NTAPI NtSetValueKey(HANDLE, PUNICODE_STRING, ULONG, ULONG, PVOID, ULONG);
NTSTATUS NTAPI NtDeleteValueKey(HANDLE, PUNICODE_STRING);

#define RTL_REGISTRY_ABSOLUTE_ 0
#define RTL_REGISTRY_SERVICES_ 1
#define RTL_REGISTRY_CONTROL_ 2
#define RTL_REGISTRY_WINDOWS_NT_ 3
#define RTL_REGISTRY_DEVICEMAP_ 4
#define RTL_REGISTRY_USER_ 5
#define RTL_REGISTRY_HANDLE_ 0x40000000u
#define RTL_REGISTRY_OPTIONAL_ 0x80000000u

#define REGISTRY_USER_PATH_ L"\\Registry\\User\\S-1-5-21-0-0-0-1000"

EXPORT NTSTATUS NTAPI RtlFormatCurrentUserKeyPath(PUNICODE_STRING path) {
  static const WCHAR text[] = REGISTRY_USER_PATH_;
  path->Length = (USHORT)(sizeof(text) - 2);
  path->MaximumLength = (USHORT)sizeof(text);
  path->Buffer = RtlAllocateHeap(RtlProcessHeap(), 0, sizeof(text));
  if (!path->Buffer) return STATUS_NO_MEMORY;
  memcpy(path->Buffer, text, sizeof(text));
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlOpenCurrentUser(ACCESS_MASK access, PHANDLE key) {
  static const WCHAR text[] = REGISTRY_USER_PATH_;
  UNICODE_STRING name;
  name.Buffer = (PWSTR)text;
  name.Length = (USHORT)(sizeof(text) - 2);
  name.MaximumLength = (USHORT)sizeof(text);
  OBJECT_ATTRIBUTES attributes = {sizeof(attributes), NULL, &name, 0x40, NULL, NULL};
  return NtOpenKey(key, access, &attributes);
}

/* The key a relative_to/path pair names (for the callers below): the base is one of the places under \Registry\Machine\System\CurrentControlSet and so on. */
static NTSTATUS registry_open_relative(ULONG relative_to, PCWSTR path, BOOLEAN create, ACCESS_MASK access, PHANDLE key) {
  static const WCHAR *const bases[] = {L"", L"\\Registry\\Machine\\System\\CurrentControlSet\\Services", L"\\Registry\\Machine\\System\\CurrentControlSet\\Control",
                                       L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion", L"\\Registry\\Machine\\Hardware\\DeviceMap", REGISTRY_USER_PATH_};
  WCHAR full[600];
  SIZE_T n = 0;
  HANDLE root = NULL;
  const ULONG kind = relative_to & ~(RTL_REGISTRY_HANDLE_ | RTL_REGISTRY_OPTIONAL_);
  if (relative_to & RTL_REGISTRY_HANDLE_) root = (HANDLE)path;      /* (the path is then the handle itself) */
  else if (kind > RTL_REGISTRY_USER_) return STATUS_INVALID_PARAMETER;
  else for (const WCHAR *b = bases[kind]; *b && n < 400; ++b) full[n++] = *b;
  if (!(relative_to & RTL_REGISTRY_HANDLE_) && path && *path) {
    if (n && path[0] != '\\' && n < 599) full[n++] = '\\';
    for (const WCHAR *c = path; *c && n < 599; ++c) full[n++] = *c;
  }
  full[n] = 0;
  UNICODE_STRING name;
  name.Buffer = full;
  name.Length = (USHORT)(n * 2);
  name.MaximumLength = (USHORT)(n * 2 + 2);
  OBJECT_ATTRIBUTES attributes = {sizeof(attributes), root, root ? NULL : &name, 0x40, NULL, NULL};
  if (root) { name.Buffer = full; attributes.ObjectName = &name; name.Length = 0; }
  if (!create) return NtOpenKey(key, access, &attributes);
  /* only the last key is made, as NtCreateKey makes it: a missing parent is STATUS_OBJECT_NAME_NOT_FOUND */
  return NtCreateKey(key, access, &attributes, 0, NULL, 0, NULL);
}
EXPORT NTSTATUS NTAPI RtlCheckRegistryKey(ULONG relative_to, PWSTR path) {
  HANDLE key = NULL;
  const NTSTATUS status = registry_open_relative(relative_to, path, FALSE, 0x20019, &key);
  if (NT_SUCCESS(status)) NtClose(key);
  return status;
}
EXPORT NTSTATUS NTAPI RtlCreateRegistryKey(ULONG relative_to, PWSTR path) {
  HANDLE key = NULL;
  if ((relative_to & ~RTL_REGISTRY_OPTIONAL_) > RTL_REGISTRY_USER_) return STATUS_INVALID_PARAMETER;      /* (RTL_REGISTRY_HANDLE is not one it takes) */
  const NTSTATUS status = registry_open_relative(relative_to, path, TRUE, 0xF003F, &key);
  if (NT_SUCCESS(status)) NtClose(key);
  return status;
}
EXPORT NTSTATUS NTAPI RtlWriteRegistryValue(ULONG relative_to, PCWSTR path, PCWSTR name, ULONG type, PVOID data, ULONG length) {
  HANDLE key = NULL;
  NTSTATUS status = registry_open_relative(relative_to, path, FALSE, 0xF003F, &key);
  if (!NT_SUCCESS(status)) return status;
  UNICODE_STRING value;
  RtlInitUnicodeString(&value, name);
  status = NtSetValueKey(key, &value, 0, type, data, length);
  NtClose(key);
  return status;
}
EXPORT NTSTATUS NTAPI RtlDeleteRegistryValue(ULONG relative_to, PCWSTR path, PCWSTR name) {
  HANDLE key = NULL;
  NTSTATUS status = registry_open_relative(relative_to, path, FALSE, 0xF003F, &key);
  if (!NT_SUCCESS(status)) return status;
  UNICODE_STRING value;
  RtlInitUnicodeString(&value, name);
  status = NtDeleteValueKey(key, &value);
  NtClose(key);
  return status;
}

/* ---- the RtlpNt* wrappers of the key services (the NT 3.x registry interface some drivers and old programs still call) ---- */

NTSTATUS NTAPI NtDeleteKey(HANDLE);
NTSTATUS NTAPI NtEnumerateKey(HANDLE, ULONG, ULONG, PVOID, ULONG, PULONG);
#define OBJ_PERMANENT_ 0x10u
#define OBJ_EXCLUSIVE_ 0x20u

/* NtCreateKey with the attributes a key does not take (OBJ_PERMANENT, OBJ_EXCLUSIVE) taken out of the caller's OBJECT_ATTRIBUTES; no title index, class or options. */
EXPORT NTSTATUS NTAPI RtlpNtCreateKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG title_index, PUNICODE_STRING class_name, ULONG options, PULONG disposition) {
  (void)title_index; (void)class_name; (void)options;
  if (attributes) attributes->Attributes &= ~(OBJ_PERMANENT_ | OBJ_EXCLUSIVE_);
  return NtCreateKey(key, access, attributes, 0, NULL, 0, disposition);
}
EXPORT NTSTATUS NTAPI RtlpNtOpenKey(PHANDLE key, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes) {
  if (attributes) attributes->Attributes &= ~(OBJ_PERMANENT_ | OBJ_EXCLUSIVE_);
  return NtOpenKey(key, access, attributes);
}
/* A key made "temporary" is deleted: it goes when its last handle is closed. */
EXPORT NTSTATUS NTAPI RtlpNtMakeTemporaryKey(HANDLE key) { return NtDeleteKey(key); }
/* The name of subkey `index` into `out` (its Buffer, of out->Length bytes): STATUS_BUFFER_OVERFLOW, and the length needed in out->Length, if it does not fit. */
EXPORT NTSTATUS NTAPI RtlpNtEnumerateSubKey(HANDLE key, PUNICODE_STRING out, ULONG index) {
  const ULONG fixed = 16;      /* FIELD_OFFSET(KEY_BASIC_INFORMATION, Name) */
  BYTE *information = NULL;
  ULONG length = 0, returned = 0;
  if (out->Length) {
    length = out->Length + fixed;
    information = RtlAllocateHeap(RtlProcessHeap(), 0, length);
    if (!information) return STATUS_NO_MEMORY;
  }
  NTSTATUS status = NtEnumerateKey(key, index, 0 /* KeyBasicInformation */, information, length, &returned);
  const ULONG needed = returned > fixed ? returned - fixed : 0;
  if (status == (NTSTATUS)0x80000005 || status == (NTSTATUS)0xC0000023) {
    out->Length = (USHORT)needed;
    status = (NTSTATUS)0x80000005;      /* STATUS_BUFFER_OVERFLOW */
  } else if (NT_SUCCESS(status)) {
    ULONG name_length;
    memcpy(&name_length, information + 12, sizeof(name_length));
    if (out->Length < name_length) {
      out->Length = (USHORT)needed;
      status = (NTSTATUS)0x80000005;
    } else {
      out->Length = (USHORT)name_length;
      memcpy(out->Buffer, information + fixed, name_length);
    }
  }
  if (information) RtlFreeHeap(RtlProcessHeap(), 0, information);
  return status;
}
/* The default (unnamed) value of a key: its type, its data (if `data_size` says the buffer holds it; the size is written back either way). */
EXPORT NTSTATUS NTAPI RtlpNtQueryValueKey(HANDLE key, PULONG type, PBYTE data, PULONG data_size, PVOID unused) {
  (void)unused;
  const ULONG fixed = 12;      /* FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) */
  const ULONG length = fixed + (data_size ? *data_size : 0);
  BYTE *information = RtlAllocateHeap(RtlProcessHeap(), 0, length);
  if (!information) return STATUS_NO_MEMORY;
  UNICODE_STRING name = {0, 0, NULL};
  ULONG returned = 0;
  const NTSTATUS status = NtQueryValueKey(key, &name, 2 /* KeyValuePartialInformation */, information, length, &returned);
  if (NT_SUCCESS(status) || status == (NTSTATUS)0x80000005) {
    ULONG value_type, value_size;
    memcpy(&value_type, information + 4, sizeof(value_type));
    memcpy(&value_size, information + 8, sizeof(value_size));
    if (data_size) *data_size = value_size;
    if (type) *type = value_type;
    if (status != (NTSTATUS)0x80000005 && data) memcpy(data, information + fixed, value_size);
  }
  RtlFreeHeap(RtlProcessHeap(), 0, information);
  return status;
}
/* Sets the default (unnamed) value of a key. */
EXPORT NTSTATUS NTAPI RtlpNtSetValueKey(HANDLE key, ULONG type, PVOID data, ULONG size) {
  UNICODE_STRING name = {0, 0, NULL};
  return NtSetValueKey(key, &name, 0, type, data, size);
}
