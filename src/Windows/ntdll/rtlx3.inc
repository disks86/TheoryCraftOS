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

/* ntdll.dll: the registry query table, the current directory, DOS path helpers and some odds and ends of the Rtl library. Included by ntdll.c after rtlx2.inc. */

#define STATUS_OBJECT_NAME_INVALID_ ((NTSTATUS)0xC0000033)
#define STATUS_OBJECT_PATH_NOT_FOUND_ ((NTSTATUS)0xC000003A)
NTSTATUS NTAPI NtQueryValueKey(HANDLE key, PUNICODE_STRING name, ULONG information_class, PVOID information, ULONG length, PULONG result_length);

/* ---- RtlQueryRegistryValues ---- */

typedef NTSTATUS (NTAPI *RTL_QUERY_REGISTRY_ROUTINE_)(PWSTR name, ULONG type, PVOID data, ULONG length, PVOID context, PVOID entry_context);
typedef struct RTL_QUERY_REGISTRY_TABLE_ {
  RTL_QUERY_REGISTRY_ROUTINE_ routine;
  ULONG flags;
  PWSTR name;
  PVOID entry_context;
  ULONG default_type;
  PVOID default_data;
  ULONG default_length;
} RTL_QUERY_REGISTRY_TABLE_;
#define QRV_SUBKEY 0x01u
#define QRV_TOPKEY 0x02u
#define QRV_REQUIRED 0x04u
#define QRV_NOVALUE 0x08u
#define QRV_NOEXPAND 0x10u
#define QRV_DIRECT 0x20u
#define QRV_DELETE 0x40u
NTSTATUS NTAPI NtEnumerateValueKey(HANDLE key, ULONG index, ULONG information_class, PVOID information, ULONG length, PULONG returned);

#define QRV_TYPECHECK 0x100u
#define QRV_TYPECHECK_SHIFT 24
#define QRV_HEAP_ZERO 0x8u
#define STATUS_DATA_OVERRUN_ ((NTSTATUS)0xC000003C)
#define STATUS_OBJECT_TYPE_MISMATCH_ ((NTSTATUS)0xC0000024)

static BOOLEAN qrv_is_string(ULONG type) { return type == 1 /* REG_SZ */ || type == 2 /* REG_EXPAND_SZ */ || type == 6 /* REG_LINK */ || type == 7 /* REG_MULTI_SZ */; }

/* A value as the table entry gets it: `data` (`length` bytes, of `type`). REG_EXPAND_SZ is expanded first (a REG_SZ then, unless NOEXPAND); a REG_MULTI_SZ goes to a routine one
 * string at a time (each a REG_SZ; a string is passed only if something follows it within `length`), unless NOEXPAND. With DIRECT the data is stored at EntryContext instead:
 * a string into its UNICODE_STRING (a buffer is allocated if it has none; one too small is left alone), other data of up to 4 bytes in place, longer data into a buffer whose
 * first LONG is its size (negative: the data alone; positive: a ULONG length, a ULONG type and the data). */
static NTSTATUS qrv_deliver(const RTL_QUERY_REGISTRY_TABLE_ *e, PWSTR name, ULONG type, const BYTE *data, ULONG length, PVOID context, PVOID environment) {
  WCHAR *expanded = NULL;
  NTSTATUS status = STATUS_SUCCESS;
  if (type == 2 /* REG_EXPAND_SZ */ && !(e->flags & QRV_NOEXPAND)) {
    UNICODE_STRING source, destination;
    ULONG chars = 0;
    while ((chars + 1) * 2 <= length && ((const WCHAR *)data)[chars]) ++chars;
    source.Buffer = (PWSTR)data;
    source.Length = (USHORT)(chars * 2);
    source.MaximumLength = (USHORT)(chars * 2);
    ULONG needed = 0;
    destination.Buffer = NULL; destination.Length = 0; destination.MaximumLength = 0;
    RtlExpandEnvironmentStrings_U(environment, &source, &destination, &needed);
    if (needed < 2 || needed > 0xFFFE) return (NTSTATUS)0xC0000023;      /* STATUS_BUFFER_TOO_SMALL: no UNICODE_STRING holds it */
    expanded = RtlAllocateHeap(process_heap(), 0, needed);
    if (!expanded) return STATUS_NO_MEMORY;
    destination.Buffer = expanded; destination.Length = 0; destination.MaximumLength = (USHORT)needed;
    status = RtlExpandEnvironmentStrings_U(environment, &source, &destination, &needed);
    if (!NT_SUCCESS(status)) { RtlFreeHeap(process_heap(), 0, expanded); return status; }
    expanded[destination.Length / 2] = 0;
    data = (const BYTE *)expanded;
    length = destination.Length + 2;
    type = 1 /* REG_SZ */;
  }
  if (e->flags & QRV_DIRECT) {
    if (qrv_is_string(type)) {
      UNICODE_STRING *s = e->entry_context;
      if (length < 2) length = 2;      /* (an empty string still has its terminator) */
      if (!s->Buffer) {
        s->Buffer = RtlAllocateHeap(process_heap(), QRV_HEAP_ZERO, length);
        if (!s->Buffer) status = STATUS_NO_MEMORY;
        else s->MaximumLength = (USHORT)length;
      }
      if (NT_SUCCESS(status) && length <= s->MaximumLength) {      /* (a buffer too small for the value keeps what it had) */
        memcpy(s->Buffer, data, length);
        s->Length = (USHORT)(length - 2);
      }
    } else if (length <= sizeof(ULONG)) {
      memcpy(e->entry_context, data, length);
    } else {
      BYTE *dest = e->entry_context;
      LONG capacity;
      memcpy(&capacity, dest, sizeof(capacity));
      if (capacity < 0) {
        if ((ULONG)-capacity >= length) memcpy(dest, data, length);
      } else if ((ULONG)capacity >= length && (ULONG)capacity - length >= 2 * sizeof(ULONG)) {
        memcpy(dest, &length, sizeof(ULONG));
        memcpy(dest + sizeof(ULONG), &type, sizeof(ULONG));
        memcpy(dest + 2 * sizeof(ULONG), data, length);
      }
    }
  } else if (type == 7 /* REG_MULTI_SZ */ && !(e->flags & QRV_NOEXPAND)) {
    ULONG offset = 0;
    while (NT_SUCCESS(status) && offset + 2 <= length) {
      const WCHAR *p = (const WCHAR *)(data + offset);
      if (!*p) break;
      ULONG n = 0;
      while (offset + (n + 1) * 2 <= length && p[n]) ++n;
      const ULONG bytes = (n + 1) * 2;
      if (offset + bytes >= length) break;      /* the last string counts only when the list goes on past it */
      status = e->routine(name, 1 /* REG_SZ */, (PVOID)p, bytes, context, e->entry_context);
      offset += bytes;
    }
  } else if (e->routine) {
    status = e->routine(name, type, (PVOID)data, length, context, e->entry_context);
  }
  if (expanded) RtlFreeHeap(process_heap(), 0, expanded);
  return status;
}

/* A value read from the registry, as a terminated copy: a string ends with a NUL, a multi-string with two (the table's routine and its DIRECT strings rely on them). */
static NTSTATUS qrv_deliver_value(const RTL_QUERY_REGISTRY_TABLE_ *e, PWSTR name, ULONG type, const BYTE *data, ULONG length, PVOID context, PVOID environment) {
  if (!qrv_is_string(type)) return qrv_deliver(e, name, type, data, length, context, environment);
  length &= ~1u;
  BYTE *copy = RtlAllocateHeap(process_heap(), QRV_HEAP_ZERO, (SIZE_T)length + 4);
  if (!copy) return STATUS_NO_MEMORY;
  memcpy(copy, data, length);
  const WCHAR *units = (const WCHAR *)copy;
  ULONG n = length / 2;
  if (!n || units[n - 1]) ++n;      /* the terminator */
  if (type == 7 && (n < 2 || units[n - 2])) ++n;      /* and the empty string that ends a list */
  const NTSTATUS status = qrv_deliver(e, name, type, copy, n * 2, context, environment);
  RtlFreeHeap(process_heap(), 0, copy);
  return status;
}

/* The default of a table entry (DefaultType, DefaultData, DefaultLength) when its value is missing. A string default without a length is measured (a multi-string up to its
 * empty string); one without data is STATUS_DATA_OVERRUN. REG_NONE: no default. */
static NTSTATUS qrv_deliver_default(const RTL_QUERY_REGISTRY_TABLE_ *e, ULONG default_type, PVOID context, PVOID environment, BOOLEAN *used) {
  *used = FALSE;
  if (default_type == 0 /* REG_NONE */) return STATUS_SUCCESS;
  ULONG length = e->default_length;
  const WCHAR *text = e->default_data;
  if (length == 0 && (default_type == 1 || default_type == 2 || default_type == 6)) {
    if (!text) return STATUS_DATA_OVERRUN_;
    ULONG n = 0;
    while (text[n]) ++n;
    length = (n + 1) * 2;
  } else if (length == 0 && default_type == 7) {
    if (!text) return STATUS_DATA_OVERRUN_;
    ULONG n = 0;
    while (text[n]) { while (text[n]) ++n; ++n; }
    length = (n + 1) * 2;
  }
  *used = TRUE;
  return qrv_deliver(e, e->name, default_type, e->default_data, length, context, environment);
}

/* The value `name` of `key` (KeyValuePartialInformation, in a buffer from the process heap the caller frees): STATUS_OBJECT_NAME_NOT_FOUND if it is not there. */
static NTSTATUS qrv_read_value(HANDLE key, PWSTR name, BYTE **out) {
  UNICODE_STRING value_name;
  RtlInitUnicodeString(&value_name, name);
  ULONG size = 256, got = 0;
  for (;;) {
    BYTE *buffer = RtlAllocateHeap(process_heap(), 0, size);
    if (!buffer) return STATUS_NO_MEMORY;
    const NTSTATUS status = NtQueryValueKey(key, &value_name, 2 /* KeyValuePartialInformation */, buffer, size, &got);
    if (NT_SUCCESS(status)) { *out = buffer; return status; }
    RtlFreeHeap(process_heap(), 0, buffer);
    if ((status != (NTSTATUS)0x80000005 && status != (NTSTATUS)0xC0000023) || got <= size) return status;
    size = got;
  }
}

/* Every value of `key` to the entry, in order (KeyValueFullInformation). */
static NTSTATUS qrv_all_values(HANDLE key, const RTL_QUERY_REGISTRY_TABLE_ *e, PVOID context, PVOID environment) {
  ULONG size = 512;
  BYTE *buffer = RtlAllocateHeap(process_heap(), 0, size);
  if (!buffer) return STATUS_NO_MEMORY;
  NTSTATUS status = STATUS_SUCCESS;
  for (ULONG index = 0; NT_SUCCESS(status);) {
    ULONG got = 0;
    const NTSTATUS next = NtEnumerateValueKey(key, index, 1 /* KeyValueFullInformation */, buffer, size, &got);
    if (next == (NTSTATUS)0x8000001A /* STATUS_NO_MORE_ENTRIES */) break;
    if ((next == (NTSTATUS)0x80000005 || next == (NTSTATUS)0xC0000023) && got > size) {
      RtlFreeHeap(process_heap(), 0, buffer);
      size = got;
      buffer = RtlAllocateHeap(process_heap(), 0, size);
      if (!buffer) return STATUS_NO_MEMORY;
      continue;
    }
    if (!NT_SUCCESS(next)) { status = next; break; }
    ULONG type, data_offset, data_length, name_length;
    memcpy(&type, buffer + 4, 4);
    memcpy(&data_offset, buffer + 8, 4);
    memcpy(&data_length, buffer + 12, 4);
    memcpy(&name_length, buffer + 16, 4);
    WCHAR *name = RtlAllocateHeap(process_heap(), 0, (SIZE_T)name_length + 2);
    if (!name) { status = STATUS_NO_MEMORY; break; }
    memcpy(name, buffer + 20, name_length);
    name[name_length / 2] = 0;
    status = qrv_deliver_value(e, name, type, buffer + data_offset, data_length, context, environment);
    RtlFreeHeap(process_heap(), 0, name);
    ++index;
  }
  RtlFreeHeap(process_heap(), 0, buffer);
  return status;
}

EXPORT NTSTATUS NTAPI RtlQueryRegistryValues(ULONG relative_to, PCWSTR path, RTL_QUERY_REGISTRY_TABLE_ *table, PVOID context, PVOID environment) {
  HANDLE base = NULL;
  NTSTATUS status = registry_open_relative(relative_to, path, FALSE, 0x20019 /* KEY_READ */ | 0x2 /* KEY_SET_VALUE, for DELETE */, &base);
  if (!NT_SUCCESS(status)) status = registry_open_relative(relative_to, path, FALSE, 0x20019, &base);
  if (!NT_SUCCESS(status)) return status;
  HANDLE current = base;
  for (; NT_SUCCESS(status) && (table->routine || table->name); ++table) {
    if ((table->flags & QRV_DIRECT) && (table->routine || !table->name)) { status = STATUS_INVALID_PARAMETER; break; }      /* DIRECT stores a named value, it calls nothing */
    if (table->flags & (QRV_SUBKEY | QRV_TOPKEY)) {      /* the following entries are for another key: one below the base (SUBKEY), or the base again (TOPKEY) */
      if (current != base) NtClose(current);
      current = base;
      if ((table->flags & QRV_SUBKEY) && table->name) {
        UNICODE_STRING sub;
        RtlInitUnicodeString(&sub, table->name);
        OBJECT_ATTRIBUTES attributes = {sizeof(attributes), base, &sub, 0x40, NULL, NULL};
        HANDLE opened = NULL;
        status = NtOpenKey(&opened, 0x20019 | 0x2, &attributes);
        if (!NT_SUCCESS(status)) status = NtOpenKey(&opened, 0x20019, &attributes);
        if (!NT_SUCCESS(status)) break;
        current = opened;
      }
      if (!table->routine) continue;
      status = qrv_all_values(current, table, context, environment);      /* a SUBKEY entry with a routine reports the values of its key */
      continue;
    }
    if (!table->name) {
      if (table->flags & QRV_NOVALUE) status = table->routine(NULL, 0 /* REG_NONE */, NULL, 0, context, table->entry_context);
      else status = qrv_all_values(current, table, context, environment);
      continue;
    }
    if (!table->routine && !(table->flags & QRV_DIRECT)) continue;      /* nothing would receive the value */
    const ULONG default_type = (table->flags & QRV_TYPECHECK) ? table->default_type & 0xFFFFFFu : table->default_type;
    BYTE *buffer = NULL;
    const NTSTATUS found = qrv_read_value(current, table->name, &buffer);
    if (NT_SUCCESS(found)) {
      ULONG type, length;
      memcpy(&type, buffer + 4, 4);
      memcpy(&length, buffer + 8, 4);
      if ((table->flags & QRV_TYPECHECK) && type != (table->default_type >> QRV_TYPECHECK_SHIFT)) status = STATUS_OBJECT_TYPE_MISMATCH_;
      else status = qrv_deliver_value(table, table->name, type, buffer + 12, length, context, environment);
      RtlFreeHeap(process_heap(), 0, buffer);
      if (NT_SUCCESS(status) && (table->flags & QRV_DELETE)) {
        UNICODE_STRING value_name;
        RtlInitUnicodeString(&value_name, table->name);
        NtDeleteValueKey(current, &value_name);
      }
      continue;
    }
    if (found != STATUS_OBJECT_NAME_NOT_FOUND) { status = found; break; }
    BOOLEAN used = FALSE;
    status = qrv_deliver_default(table, default_type, context, environment, &used);
    if (NT_SUCCESS(status) && !used && (table->flags & QRV_REQUIRED)) status = STATUS_OBJECT_NAME_NOT_FOUND;
  }
  if (current != base) NtClose(current);
  NtClose(base);
  return status;
}
EXPORT NTSTATUS NTAPI RtlQueryRegistryValuesEx(ULONG relative_to, PCWSTR path, RTL_QUERY_REGISTRY_TABLE_ *table, PVOID context, PVOID environment) { return RtlQueryRegistryValues(relative_to, path, table, context, environment); }
EXPORT NTSTATUS NTAPI RtlQueryRegistryValueWithFallback(HANDLE user_key, HANDLE system_key, PUNICODE_STRING name, ULONG *type, PVOID buffer, ULONG size, ULONG *returned) {
  BYTE *information = RtlAllocateHeap(process_heap(), 0, size + 64);
  if (!information) return STATUS_NO_MEMORY;
  ULONG got = 0;
  NTSTATUS status = user_key ? NtQueryValueKey(user_key, name, 2, information, size + 64, &got) : STATUS_OBJECT_NAME_NOT_FOUND;
  if (!NT_SUCCESS(status) && system_key) status = NtQueryValueKey(system_key, name, 2, information, size + 64, &got);
  if (NT_SUCCESS(status)) {
    const ULONG length = *(ULONG *)(information + 8);
    if (type) *type = *(ULONG *)(information + 4);
    if (returned) *returned = length;
    if (length > size) status = (NTSTATUS)0xC0000023;
    else memcpy(buffer, information + 12, length);
  }
  RtlFreeHeap(process_heap(), 0, information);
  return status;
}

/* ---- the current directory (the process parameters keep its path; the directory itself is held open) ---- */

EXPORT ULONG NTAPI RtlGetCurrentDirectory_U(ULONG size, PWSTR buffer) {
  RTL_USER_PROCESS_PARAMETERS *p = NtCurrentPeb()->ProcessParameters;
  const ULONG length = p->CurrentDirectoryPath.Length;
  RtlAcquirePebLock();
  ULONG result = length;
  if (size >= length + 2) {
    memcpy(buffer, p->CurrentDirectoryPath.Buffer, length);
    buffer[length / 2] = 0;
    /* a trailing separator stays only on a root ("C:\") */
    if (length > 6 && buffer[length / 2 - 1] == '\\') { buffer[length / 2 - 1] = 0; result = length - 2; }
  } else if (length > 6 && p->CurrentDirectoryPath.Buffer[length / 2 - 1] == '\\') result = length - 2;
  RtlReleasePebLock();
  return result;
}
/* Opens the directory the process parameters name, as the handle Windows keeps on it (FILE_TRAVERSE, shared for reading and writing but not deleting: the current
 * directory of a program cannot be removed or renamed). */
static NTSTATUS open_current_directory(const WCHAR *full, HANDLE *held) {
  UNICODE_STRING nt;
  PWSTR part;
  if (!RtlDosPathNameToNtPathName_U(full, &nt, &part, NULL)) return STATUS_OBJECT_NAME_INVALID_;
  OBJECT_ATTRIBUTES attributes = {sizeof(attributes), NULL, &nt, 0x40 | 0x2 /* OBJ_CASE_INSENSITIVE | OBJ_INHERIT */, NULL, NULL};
  IO_STATUS_BLOCK iosb;
  const NTSTATUS status = NtOpenFile(held, 0x20 | 0x00100000, &attributes, &iosb, 3, 0x1 | 0x20);
  RtlFreeUnicodeString(&nt);
  return status;
}
/* At start-up: the current directory the process was given is held open, as if RtlSetCurrentDirectory_U had set it. */
static void current_directory_at_start(void) {
  RTL_USER_PROCESS_PARAMETERS *p = NtCurrentPeb()->ProcessParameters;
  if (!p || p->CurrentDirectoryHandle || !p->CurrentDirectoryPath.Buffer || !p->CurrentDirectoryPath.Length) return;
  WCHAR full[520];
  const SIZE_T n = p->CurrentDirectoryPath.Length / 2;
  if (n >= 520) return;
  memcpy(full, p->CurrentDirectoryPath.Buffer, n * 2);
  full[n] = 0;
  HANDLE held = NULL;
  if (NT_SUCCESS(open_current_directory(full, &held))) p->CurrentDirectoryHandle = held;
}
EXPORT NTSTATUS NTAPI RtlSetCurrentDirectory_U(PUNICODE_STRING path) {
  WCHAR text[520], full[520];
  const SIZE_T n = path->Length / 2;
  if (n == 0 || n >= 520) return STATUS_OBJECT_NAME_INVALID_;
  {      /* the current directory again, spelled as GetCurrentDirectory gives it (no trailing backslash): nothing changes, the handle stays */
    RTL_USER_PROCESS_PARAMETERS *p = NtCurrentPeb()->ProcessParameters;
    RtlAcquirePebLock();
    const UNICODE_STRING *cur = &p->CurrentDirectoryPath;
    BOOLEAN same = p->CurrentDirectoryHandle && cur->Length >= 2 && path->Length == cur->Length - 2;
    for (SIZE_T i = 0; same && i < n; ++i) same = RtlUpcaseUnicodeChar(path->Buffer[i]) == RtlUpcaseUnicodeChar(cur->Buffer[i]);
    RtlReleasePebLock();
    if (same) return STATUS_SUCCESS;
  }
  memcpy(text, path->Buffer, n * 2);
  text[n] = 0;
  const ULONG chars = RtlGetFullPathName_U(text, sizeof(full) - 4, full, NULL) / 2;
  if (chars == 0 || chars >= 518) return STATUS_OBJECT_NAME_INVALID_;
  HANDLE held = NULL;
  const NTSTATUS status = open_current_directory(full, &held);
  if (!NT_SUCCESS(status)) return status;
  SIZE_T length = chars;
  if (full[length - 1] != '\\') full[length++] = '\\';
  full[length] = 0;
  WCHAR *fresh = RtlAllocateHeap(process_heap(), HEAP_ZERO_MEMORY, (length > 259 ? length + 1 : 260) * 2);
  if (!fresh) { NtClose(held); return STATUS_NO_MEMORY; }
  memcpy(fresh, full, (length + 1) * 2);
  RTL_USER_PROCESS_PARAMETERS *p = NtCurrentPeb()->ProcessParameters;
  RtlAcquirePebLock();
  WCHAR *old = p->CurrentDirectoryPath.Buffer;
  HANDLE old_handle = p->CurrentDirectoryHandle;
  p->CurrentDirectoryPath.Buffer = fresh;
  p->CurrentDirectoryPath.Length = (USHORT)(length * 2);
  p->CurrentDirectoryPath.MaximumLength = (USHORT)((length > 259 ? length + 1 : 260) * 2);
  p->CurrentDirectoryHandle = held;
  RtlReleasePebLock();
  if (old_handle) NtClose(old_handle);
  if (old) RtlFreeHeap(process_heap(), 0, old);
  return STATUS_SUCCESS;
}

/* ---- DOS paths ---- */

EXPORT BOOLEAN NTAPI RtlDoesFileExists_U(PCWSTR path) {
  UNICODE_STRING nt;
  PWSTR part;
  if (!RtlDosPathNameToNtPathName_U(path, &nt, &part, NULL)) return FALSE;
  OBJECT_ATTRIBUTES attributes = {sizeof(attributes), NULL, &nt, 0x40, NULL, NULL};
  BYTE basic[40];
  const NTSTATUS status = NtQueryAttributesFile(&attributes, basic);
  RtlFreeUnicodeString(&nt);
  return NT_SUCCESS(status);
}
/* Looks for a file in the directories of a ';' list (the extension is added to a name without one); the length in bytes of the full name written, or 0. */
EXPORT ULONG NTAPI RtlDosSearchPath_U(PCWSTR path, PCWSTR name, PCWSTR extension, ULONG size, PWSTR buffer, PWSTR *file_part) {
  WCHAR candidate[520];
  SIZE_T name_length = 0;
  while (name[name_length]) ++name_length;
  BOOLEAN has_extension = FALSE;
  for (SIZE_T i = name_length; i > 0 && name[i - 1] != '\\' && name[i - 1] != '/'; --i) if (name[i - 1] == '.') { has_extension = TRUE; break; }
  SIZE_T extension_length = 0;
  if (!has_extension && extension) while (extension[extension_length]) ++extension_length;
  const ULONG type = RtlDetermineDosPathNameType_U(name);
  const WCHAR *list = path;
  if (type != 5 /* RELATIVE */ && type != 0) list = NULL;
  for (;;) {
    SIZE_T length = 0;
    if (list) {
      const WCHAR *end = list;
      while (*end && *end != ';') ++end;
      const SIZE_T dir = (SIZE_T)(end - list);
      if (dir + name_length + extension_length + 2 >= 520) return 0;
      if (dir) {
        memcpy(candidate, list, dir * 2);
        length = dir;
        if (candidate[length - 1] != '\\' && candidate[length - 1] != '/') candidate[length++] = '\\';
      }
      list = *end ? end + 1 : NULL;
      if (dir == 0 && *end == 0 && end == path) { /* an empty list */ }
      memcpy(candidate + length, name, name_length * 2);
      length += name_length;
    } else {
      if (name_length + extension_length + 1 >= 520) return 0;
      memcpy(candidate, name, name_length * 2);
      length = name_length;
    }
    if (extension_length) { memcpy(candidate + length, extension, extension_length * 2); length += extension_length; }
    candidate[length] = 0;
    if (RtlDoesFileExists_U(candidate)) return RtlGetFullPathName_U(candidate, size, buffer, file_part);
    if (!list) {
      if (type == 5 || type == 0 || !path) return 0;
      return 0;
    }
  }
}
typedef struct RELATIVE_NAME_ { UNICODE_STRING relative; HANDLE containing_directory; PVOID cur_dir_ref; } RELATIVE_NAME_;
EXPORT NTSTATUS NTAPI RtlDosPathNameToRelativeNtPathName_U_WithStatus(PCWSTR dos, PUNICODE_STRING nt, PWSTR *file_part, RELATIVE_NAME_ *relative) {
  if (relative) memset(relative, 0, sizeof(*relative));
  if (!RtlDosPathNameToNtPathName_U(dos, nt, file_part, NULL)) return STATUS_OBJECT_PATH_NOT_FOUND_;
  return STATUS_SUCCESS;
}
EXPORT BOOLEAN NTAPI RtlDosPathNameToRelativeNtPathName_U(PCWSTR dos, PUNICODE_STRING nt, PWSTR *file_part, RELATIVE_NAME_ *relative) { return NT_SUCCESS(RtlDosPathNameToRelativeNtPathName_U_WithStatus(dos, nt, file_part, relative)); }
EXPORT NTSTATUS NTAPI RtlDosLongPathNameToNtPathName_U_WithStatus(PCWSTR dos, PUNICODE_STRING nt, PWSTR *file_part, PVOID relative) {
  if (relative) memset(relative, 0, sizeof(RELATIVE_NAME_));
  if (!RtlDosPathNameToNtPathName_U(dos, nt, file_part, NULL)) return STATUS_OBJECT_PATH_NOT_FOUND_;
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlDosLongPathNameToRelativeNtPathName_U_WithStatus(PCWSTR dos, PUNICODE_STRING nt, PWSTR *file_part, RELATIVE_NAME_ *relative) { return RtlDosPathNameToRelativeNtPathName_U_WithStatus(dos, nt, file_part, relative); }
EXPORT void NTAPI RtlReleaseRelativeName(RELATIVE_NAME_ *relative) { (void)relative; }
EXPORT NTSTATUS NTAPI RtlGetLengthWithoutTrailingPathSeperators(ULONG flags, const UNICODE_STRING *path, ULONG *length) {
  if (flags != 0 || !path || !length) return STATUS_INVALID_PARAMETER;
  ULONG n = path->Length / 2;
  while (n > 0 && (path->Buffer[n - 1] == '\\' || path->Buffer[n - 1] == '/')) --n;
  *length = n;
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlGetLengthWithoutLastFullDosOrNtPathElement(ULONG flags, const UNICODE_STRING *path, ULONG *length) {
  if (flags != 0 || !path || !length) return STATUS_INVALID_PARAMETER;
  ULONG n = path->Length / 2;
  while (n > 0 && (path->Buffer[n - 1] == '\\' || path->Buffer[n - 1] == '/')) --n;
  while (n > 0 && path->Buffer[n - 1] != '\\' && path->Buffer[n - 1] != '/') --n;
  while (n > 0 && (path->Buffer[n - 1] == '\\' || path->Buffer[n - 1] == '/')) --n;
  *length = n;
  return STATUS_SUCCESS;
}

/* ---- machines, odds and ends ---- */

/* The machines come from SystemSupportedProcessorArchitectures (181), as on Windows: one SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION (a ULONG: Machine in
 * the low 16 bits, then KernelMode, UserMode, Native, Process, WoW64Container) per machine, ended by 0. */
#define ARCH_KERNEL_MODE (1u << 16)
#define ARCH_NATIVE (1u << 18)
#define ARCH_PROCESS (1u << 19)
#define ARCH_WOW64_CONTAINER (1u << 20)
static NTSTATUS supported_architectures(HANDLE process, ULONG *machines, ULONG capacity) {
  memset(machines, 0, capacity * sizeof(ULONG));
  ULONG returned = 0;
  return NtQuerySystemInformationEx(181 /* SystemSupportedProcessorArchitectures */, &process, sizeof(process), machines, (capacity - 1) * sizeof(ULONG), &returned);
}
EXPORT NTSTATUS NTAPI RtlWow64GetProcessMachines(HANDLE process, USHORT *process_machine, USHORT *native_machine) {
  ULONG machines[9];
  const NTSTATUS status = supported_architectures(process, machines, 9);
  if (!NT_SUCCESS(status)) return status;
  USHORT current = 0, native = 0;
  for (ULONG i = 0; machines[i]; i++) {
    if (machines[i] & ARCH_NATIVE) native = (USHORT)machines[i];
    else if (machines[i] & ARCH_PROCESS) current = (USHORT)machines[i];      /* (0 for a process of the native machine) */
  }
  if (process_machine) *process_machine = current;
  if (native_machine) *native_machine = native;
  return STATUS_SUCCESS;
}
/* RtlWow64GetSharedInfoProcess(Process, BOOLEAN *IsWow64, WOW64INFO *Info): whether the process is a 32-bit one (ProcessWow64Information: its 32-bit PEB) and, for one
 * that is, its WOW64INFO, which follows the 32-bit PEB (sizeof(PEB32), 0x480). Info is left as it is for a 64-bit process. */
#define TCOS_PEB32_SIZE 0x480
#define TCOS_WOW64INFO_SIZE 0x28
EXPORT NTSTATUS NTAPI RtlWow64GetSharedInfoProcess(HANDLE process, BOOLEAN *is_wow64, PVOID info) {
  ULONG_PTR peb32 = 0;
  NTSTATUS status = NtQueryInformationProcess(process, 26 /* ProcessWow64Information */, &peb32, sizeof(peb32), NULL);
  if (!NT_SUCCESS(status)) return status;
  if (peb32) status = NtReadVirtualMemory(process, (PVOID)(peb32 + TCOS_PEB32_SIZE), info, TCOS_WOW64INFO_SIZE, NULL);
  *is_wow64 = peb32 != 0;
  return status;
}
EXPORT USHORT NTAPI RtlWow64GetCurrentMachine(void) {
  USHORT current = 0, native = 0;
  RtlWow64GetProcessMachines(NtCurrentProcess(), &current, &native);
  return current ? current : native;
}
EXPORT NTSTATUS NTAPI RtlWow64IsWowGuestMachineSupported(USHORT machine, BOOLEAN *supported) {
  ULONG machines[9];
  const NTSTATUS status = supported_architectures(NULL, machines, 9);
  if (!NT_SUCCESS(status)) return status;
  BOOLEAN found = FALSE;
  for (ULONG i = 0; machines[i]; i++) {
    if (machines[i] & (ARCH_KERNEL_MODE | ARCH_NATIVE)) continue;
    if ((USHORT)machines[i] == machine && (machines[i] & ARCH_WOW64_CONTAINER)) found = TRUE;
  }
  *supported = found;
  return STATUS_SUCCESS;
}
/* ---- the cross-process work lists (WOW64INFO.CrossProcessWorkList): the requests an emulator's other process leaves for it (memory allocated, freed, protected,
 * written; code to flush). Each list is a header - the offset of its first entry from the header (0: empty; the top bit asks for a heavy flush) and a counter
 * that every change increments, so a compare-and-swap of the whole 64-bit header cannot be fooled by an entry taken and put back - and entries chained by the
 * offsets of the next one. The changes are lock-free: the processes share the list. ---- */
typedef struct { UINT next, id; ULONGLONG addr, size; UINT args[4]; } CROSS_PROCESS_WORK_ENTRY_;
typedef union { struct { UINT first, counter; } s; volatile LONGLONG hdr; } CROSS_PROCESS_WORK_HDR_;
#define CROSS_PROCESS_LIST_FLUSH_ 0x80000000u
static CROSS_PROCESS_WORK_ENTRY_ *cross_process_entry(CROSS_PROCESS_WORK_HDR_ *list, UINT pos) {
  return (CROSS_PROCESS_WORK_ENTRY_ *)((char *)list + (pos & ~CROSS_PROCESS_LIST_FLUSH_));
}
static BOOLEAN cross_process_swap(CROSS_PROCESS_WORK_HDR_ *list, CROSS_PROCESS_WORK_HDR_ expected, CROSS_PROCESS_WORK_HDR_ desired) {
  LONGLONG seen = expected.hdr;
  return __atomic_compare_exchange_n(&list->hdr, &seen, desired.hdr, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
/* Takes the whole work list, in the order it was queued; *flush tells whether a heavy flush was asked for. */
EXPORT CROSS_PROCESS_WORK_ENTRY_ *NTAPI RtlWow64PopAllCrossProcessWorkFromWorkList(CROSS_PROCESS_WORK_HDR_ *list, BOOLEAN *flush) {
  CROSS_PROCESS_WORK_HDR_ prev, next;
  for (;;) {
    prev.hdr = __atomic_load_n(&list->hdr, __ATOMIC_ACQUIRE);
    if (!prev.s.first) break;
    next.s.first = 0;
    next.s.counter = prev.s.counter + 1;
    if (cross_process_swap(list, prev, next)) break;
  }
  *flush = (prev.s.first & CROSS_PROCESS_LIST_FLUSH_) != 0;
  UINT pos = prev.s.first & ~CROSS_PROCESS_LIST_FLUSH_, back = 0;
  if (!pos) return NULL;
  for (;;) {      /* the list was pushed newest first: turned around, the oldest comes first */
    CROSS_PROCESS_WORK_ENTRY_ *entry = cross_process_entry(list, pos);
    const UINT after = entry->next;
    entry->next = back;
    if (!after) return entry;
    back = pos;
    pos = after;
  }
}
EXPORT CROSS_PROCESS_WORK_ENTRY_ *NTAPI RtlWow64PopCrossProcessWorkFromFreeList(CROSS_PROCESS_WORK_HDR_ *list) {
  CROSS_PROCESS_WORK_HDR_ prev, next;
  CROSS_PROCESS_WORK_ENTRY_ *entry;
  do {
    prev.hdr = __atomic_load_n(&list->hdr, __ATOMIC_ACQUIRE);
    if (!prev.s.first) return NULL;
    entry = cross_process_entry(list, prev.s.first);
    next.s.first = entry->next;
    next.s.counter = prev.s.counter + 1;
  } while (!cross_process_swap(list, prev, next));
  entry->next = 0;
  return entry;
}
EXPORT BOOLEAN NTAPI RtlWow64PushCrossProcessWorkOntoFreeList(CROSS_PROCESS_WORK_HDR_ *list, CROSS_PROCESS_WORK_ENTRY_ *entry) {
  CROSS_PROCESS_WORK_HDR_ prev, next;
  do {
    prev.hdr = __atomic_load_n(&list->hdr, __ATOMIC_ACQUIRE);
    entry->next = prev.s.first;
    next.s.first = (UINT)((char *)entry - (char *)list);
    next.s.counter = prev.s.counter + 1;
  } while (!cross_process_swap(list, prev, next));
  return TRUE;
}
/* Queues a request (a heavy flush that was asked for stays asked for). The third argument is not documented; Windows sets it to NULL. */
EXPORT BOOLEAN NTAPI RtlWow64PushCrossProcessWorkOntoWorkList(CROSS_PROCESS_WORK_HDR_ *list, CROSS_PROCESS_WORK_ENTRY_ *entry, void **unknown) {
  CROSS_PROCESS_WORK_HDR_ prev, next;
  *unknown = NULL;
  do {
    prev.hdr = __atomic_load_n(&list->hdr, __ATOMIC_ACQUIRE);
    entry->next = prev.s.first & ~CROSS_PROCESS_LIST_FLUSH_;
    next.s.first = (UINT)((char *)entry - (char *)list) | (prev.s.first & CROSS_PROCESS_LIST_FLUSH_);
    next.s.counter = prev.s.counter + 1;
  } while (!cross_process_swap(list, prev, next));
  return TRUE;
}
EXPORT BOOLEAN NTAPI RtlWow64RequestCrossProcessHeavyFlush(CROSS_PROCESS_WORK_HDR_ *list) {
  CROSS_PROCESS_WORK_HDR_ prev, next;
  do {
    prev.hdr = __atomic_load_n(&list->hdr, __ATOMIC_ACQUIRE);
    next.s.first = prev.s.first | CROSS_PROCESS_LIST_FLUSH_;
    next.s.counter = prev.s.counter + 1;
  } while (!cross_process_swap(list, prev, next));
  return TRUE;
}
/* The file system redirection of a 32-bit program's thread (system32 seen as the 32-bit system folder): the value of TEB64.TlsSlots[WOW64_TLS_FILESYSREDIR], nonzero
 * when it is turned off, kept as the program gave it. A 64-bit process has none, and both answer STATUS_NOT_IMPLEMENTED, as on 64-bit Windows (where kernel32's
 * Wow64DisableWow64FsRedirection fails with ERROR_INVALID_FUNCTION). */
#define TCOS_WOW64_TLS_FILESYSREDIR_AT (0x1480 + 8 * 8)      /* TEB64.TlsSlots[WOW64_TLS_FILESYSREDIR] */
EXPORT NTSTATUS NTAPI RtlWow64EnableFsRedirection(BOOLEAN enable) {
#ifdef _WIN64
  (void)enable;
  return STATUS_NOT_IMPLEMENTED;
#else
  *(ULONG64 *)(TEB64_OF(NtCurrentTeb()) + TCOS_WOW64_TLS_FILESYSREDIR_AT) = !enable;
  return STATUS_SUCCESS;
#endif
}
EXPORT NTSTATUS NTAPI RtlWow64EnableFsRedirectionEx(ULONG disable, ULONG *old) {
#ifdef _WIN64
  (void)disable; (void)old;
  return STATUS_NOT_IMPLEMENTED;
#else
  ULONG64 *const slot = (ULONG64 *)(TEB64_OF(NtCurrentTeb()) + TCOS_WOW64_TLS_FILESYSREDIR_AT);
  const ULONG previous = (ULONG)*slot;
  /* (the old value is stored before anything changes; a pointer that cannot take it fails the call with the fault, as Windows' handler answers it) */
  if (!old || !NT_SUCCESS(NtWriteVirtualMemory(NtCurrentProcess(), old, (PVOID)&previous, sizeof(previous), NULL))) return STATUS_ACCESS_VIOLATION;
  *slot = disable;
  return STATUS_SUCCESS;
#endif
}

/* ---- the registers of the threads of 32-bit programs (WoW64, docs/Wow64.md) ----
 * A debugger reads and writes them as a WOW64_CONTEXT (the i386 CONTEXT, 0x2CC bytes) through ThreadWow64Context of NtQueryInformationThread and
 * NtSetInformationThread; the kernel refuses a thread that runs 64-bit code with STATUS_INVALID_PARAMETER. Each thread of a 32-bit program also has a WoW64 CPU area
 * (WOW64_CPURESERVED followed by the thread's context), where TEB64.TlsSlots[WOW64_TLS_CPURESERVED] points; the kernel keeps its registers there as it last read or
 * changed them. */
#define TCOS_THREAD_WOW64_CONTEXT 29                 /* ThreadWow64Context */
#define TCOS_WOW64_CONTEXT_BYTES 0x2CC               /* sizeof(WOW64_CONTEXT) */
#define TCOS_WOW64_TLS_CPURESERVED_AT (0x1480 + 8 * 1)      /* TEB64.TlsSlots[WOW64_TLS_CPURESERVED] */
#define TCOS_TEB64_WOW_TEB_OFFSET 0x180C             /* TEB64.WowTebOffset: nonzero in a thread of a 32-bit program */

EXPORT NTSTATUS NTAPI RtlWow64GetThreadContext(HANDLE thread, PVOID context) {
  return NtQueryInformationThread(thread, TCOS_THREAD_WOW64_CONTEXT, context, TCOS_WOW64_CONTEXT_BYTES, NULL);
}
EXPORT NTSTATUS NTAPI RtlWow64SetThreadContext(HANDLE thread, const void *context) {
  return NtSetInformationThread(thread, TCOS_THREAD_WOW64_CONTEXT, (PVOID)context, TCOS_WOW64_CONTEXT_BYTES);      /* (the kernel only reads it) */
}

/* WOW64_CPU_AREA_INFO: where the context of the machine that the CPU area names is, by the layout of that machine's CONTEXT. */
typedef struct { USHORT Flags, Machine; } TCOS_WOW64_CPURESERVED;
typedef struct {
  PVOID Context, ContextEx, ContextFlagsLocation;
  TCOS_WOW64_CPURESERVED *CpuReserved;
  ULONG ContextFlag;
  USHORT Machine;
} TCOS_WOW64_CPU_AREA_INFO;
EXPORT NTSTATUS NTAPI RtlWow64GetCpuAreaInfo(TCOS_WOW64_CPURESERVED *cpu, ULONG reserved, TCOS_WOW64_CPU_AREA_INFO *info) {
  /* The CONTEXT of each machine a CPU area can hold: its alignment and size, where its ContextFlags are and the flag that names it. */
  static const struct { USHORT machine; ULONG align, size, flags_at, flag; } kMachines[] = {
    {0x014C, 4, 0x2CC, 0x00, 0x00010000},      /* IMAGE_FILE_MACHINE_I386: CONTEXT_i386 */
    {0x8664, 16, 0x4D0, 0x30, 0x00100000},     /* IMAGE_FILE_MACHINE_AMD64: CONTEXT_AMD64 */
    {0x01C4, 8, 0x1A0, 0x00, 0x00200000},      /* IMAGE_FILE_MACHINE_ARMNT: CONTEXT_ARM */
    {0xAA64, 16, 0x390, 0x00, 0x00400000},     /* IMAGE_FILE_MACHINE_ARM64: CONTEXT_ARM64 */
  };
  (void)reserved;
  if (!cpu || !info) return STATUS_INVALID_PARAMETER;
  for (ULONG i = 0; i < sizeof(kMachines) / sizeof(kMachines[0]); ++i) {
    if (kMachines[i].machine != cpu->Machine) continue;
    const ULONG_PTR context = ((ULONG_PTR)(cpu + 1) + kMachines[i].align - 1) & ~(ULONG_PTR)(kMachines[i].align - 1);
    const ULONG_PTR context_ex = (context + kMachines[i].size + sizeof(PVOID) - 1) & ~(ULONG_PTR)(sizeof(PVOID) - 1);
    info->Context = (PVOID)context;
    info->ContextEx = (PVOID)context_ex;
    info->ContextFlagsLocation = (PVOID)(context + kMachines[i].flags_at);
    info->CpuReserved = cpu;
    info->ContextFlag = kMachines[i].flag;
    info->Machine = kMachines[i].machine;
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_PARAMETER;
}

/* The CPU area of the calling thread: only a thread of a 32-bit program has one (its 64-bit TEB says where its 32-bit TEB is); STATUS_INVALID_PARAMETER otherwise. */
EXPORT NTSTATUS NTAPI RtlWow64GetCurrentCpuArea(USHORT *machine, PVOID *context, PVOID *context_ex) {
  BYTE *const teb64 = TEB64_OF(NtCurrentTeb());
  if (*(LONG *)(teb64 + TCOS_TEB64_WOW_TEB_OFFSET) == 0) return STATUS_INVALID_PARAMETER;
  TCOS_WOW64_CPURESERVED *const cpu = (TCOS_WOW64_CPURESERVED *)(ULONG_PTR)*(ULONG64 *)(teb64 + TCOS_WOW64_TLS_CPURESERVED_AT);
  if (!cpu) return STATUS_INVALID_PARAMETER;
  TCOS_WOW64_CPU_AREA_INFO info;
  const NTSTATUS status = RtlWow64GetCpuAreaInfo(cpu, 0, &info);
  if (!NT_SUCCESS(status)) return status;
  if (machine) *machine = info.Machine;
  if (context) *context = info.Context;
  if (context_ex) *context_ex = *(PVOID *)info.ContextEx;
  return STATUS_SUCCESS;
}

/* WOW64_DESCRIPTOR_TABLE_ENTRY: the descriptor (LDT_ENTRY layout) of a selector a thread of a 32-bit program can use, as Wow64GetThreadSelectorEntry gives it.
 * The selectors are Windows' (Kernel/UserEntry.hpp): 0x23 the 32-bit code segment and 0x2B the data and stack segment, both flat from 0 to 4 GiB, and 0x53 the
 * 32-bit TEB (FS), byte granular with its base at the thread's 32-bit TEB and the limit 0xFFF that 64-bit Windows 10 and 11 report. The null selector gives an
 * empty descriptor; any other selector, and any LDT selector (there is no LDT), is STATUS_UNSUCCESSFUL. The requested privilege level does not choose the
 * descriptor. */
typedef struct { ULONG Selector; BYTE Descriptor[8]; } TCOS_WOW64_DESCRIPTOR_TABLE_ENTRY;
EXPORT NTSTATUS NTAPI RtlWow64GetThreadSelectorEntry(HANDLE thread, TCOS_WOW64_DESCRIPTOR_TABLE_ENTRY *entry, ULONG size, PULONG returned) {
  if (size != sizeof(TCOS_WOW64_DESCRIPTOR_TABLE_ENTRY)) return (NTSTATUS)0xC0000004u;      /* STATUS_INFO_LENGTH_MISMATCH */
  if (!entry) return (NTSTATUS)0xC0000005u;
  struct { NTSTATUS ExitStatus; PVOID TebBaseAddress; ULONG_PTR UniqueProcess, UniqueThread; ULONG_PTR AffinityMask; LONG Priority, BasePriority; } basic;
  NTSTATUS status = NtQueryInformationThread(thread, 0 /* ThreadBasicInformation */, &basic, sizeof(basic), NULL);      /* (and the handle is a thread's) */
  if (!NT_SUCCESS(status)) return status;
  const ULONG wanted = entry->Selector & ~3u;
  ULONG base = 0, limit = 0;
  BYTE access = 0, flags = 0;
  if (wanted == 0x20) { limit = 0xFFFFF; access = 0xFB; flags = 0xC; }           /* present, DPL 3, code execute/read, accessed; 4 KiB granular, 32-bit */
  else if (wanted == 0x28) { limit = 0xFFFFF; access = 0xF3; flags = 0xC; }      /* present, DPL 3, data read/write, accessed; 4 KiB granular, 32-bit */
  else if (wanted == 0x50) {                                                       /* the 32-bit TEB: byte granular, 32-bit */
    LONG offset = 0;      /* TEB64.WowTebOffset: where the 32-bit TEB is from the 64-bit one (0 in a thread of a 64-bit program) */
    status = NtReadVirtualMemory((HANDLE)(LONG_PTR)-1, (BYTE *)basic.TebBaseAddress + TCOS_TEB64_WOW_TEB_OFFSET, &offset, sizeof(offset), NULL);
    if (!NT_SUCCESS(status)) return (NTSTATUS)0xC0000001u;      /* (a thread of another program: its TEB is not in this address space) */
    base = (ULONG)((ULONG_PTR)basic.TebBaseAddress + offset);
    limit = 0xFFF; access = 0xF3; flags = 0x4;
  } else if (wanted != 0) {
    return (NTSTATUS)0xC0000001u;      /* STATUS_UNSUCCESSFUL */
  }
  BYTE *const d = entry->Descriptor;
  d[0] = (BYTE)limit; d[1] = (BYTE)(limit >> 8);                     /* LimitLow */
  d[2] = (BYTE)base; d[3] = (BYTE)(base >> 8); d[4] = (BYTE)(base >> 16);      /* BaseLow, BaseMid */
  d[5] = access;
  d[6] = (BYTE)((flags << 4) | ((limit >> 16) & 0xF));              /* granularity, D/B; LimitHi */
  d[7] = (BYTE)(base >> 24);                                        /* BaseHi */
  if (returned) *returned = sizeof(entry->Descriptor);
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlGetImageFileMachines(PCWSTR path, USHORT *machines) { (void)path; if (machines) *machines = 0x8664; return STATUS_SUCCESS; }
EXPORT ULONG NTAPI RtlRandomEx(PULONG seed) { return RtlRandom(seed); }
EXPORT BOOLEAN NTAPI RtlUdiv128(ULONGLONG high, ULONGLONG low, ULONGLONG divisor, ULONGLONG *quotient, ULONGLONG *remainder) {
  if (divisor == 0 || high >= divisor) return FALSE;
  /* a division the compiler's runtime would have to supply: done bit by bit */
  ULONGLONG q = 0, r = high;
  for (int i = 63; i >= 0; --i) {
    const int carry = (int)(r >> 63);
    r = (r << 1) | ((low >> i) & 1);
    if (carry || r >= divisor) { r -= divisor; q |= 1ull << i; }
  }
  *quotient = q;
  *remainder = r;
  return TRUE;
}
EXPORT BOOLEAN NTAPI RtlGetIntegerAtom(PCWSTR name, USHORT *atom) {
  if ((ULONG_PTR)name <= 0xFFFF) { if (atom) *atom = (USHORT)(ULONG_PTR)name; return (ULONG_PTR)name != 0 && (ULONG_PTR)name < 0xC000; }
  if (name[0] != '#') return FALSE;
  ULONG value = 0;
  for (const WCHAR *p = name + 1; *p; ++p) { if (*p < '0' || *p > '9') return FALSE; value = value * 10 + (ULONG)(*p - '0'); if (value > 0xFFFF) return FALSE; }
  if (value == 0 || value >= 0xC000) return FALSE;
  if (atom) *atom = (USHORT)value;
  return TRUE;
}
EXPORT NTSTATUS NTAPI RtlInitializeAtomPackage(ULONG tag) { (void)tag; return STATUS_SUCCESS; }
EXPORT BOOLEAN NTAPI RtlComputeImportTableHash(HANDLE file, char *hash, ULONG version) { (void)file; (void)version; memset(hash, 0, 16); return FALSE; }
EXPORT PVOID NTAPI RtlGetFunctionTableListHead(void) { static LIST_ENTRY head = {&head, &head}; return &head; }
EXPORT PVOID NTAPI RtlAddressInSectionTable(PVOID nt_headers, PVOID base, ULONG rva) { return RtlImageRvaToVa(nt_headers, base, rva, NULL); }
EXPORT NTSTATUS NTAPI RtlSetEnvironmentStrings(WCHAR *strings, SIZE_T size) {
  if (!strings || size < 4) return STATUS_INVALID_PARAMETER;
  WCHAR *copy = RtlAllocateHeap(process_heap(), 0, size);
  if (!copy) return STATUS_NO_MEMORY;
  memcpy(copy, strings, size);
  PVOID old = NtCurrentPeb()->ProcessParameters->Environment;
  RtlAcquirePebLock();
  NtCurrentPeb()->ProcessParameters->Environment = copy;
  RtlReleasePebLock();
  if (old) RtlFreeHeap(process_heap(), 0, old);
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI RtlUnhandledExceptionFilter2(PEXCEPTION_POINTERS pointers, ULONG flags) {
  (void)pointers; (void)flags;
  return 0 /* EXCEPTION_CONTINUE_SEARCH */;
}
EXPORT LONG NTAPI RtlUnhandledExceptionFilter(PEXCEPTION_POINTERS pointers) { return (LONG)RtlUnhandledExceptionFilter2(pointers, 0); }
EXPORT LONG NTAPI RtlKnownExceptionFilter(PEXCEPTION_POINTERS pointers) { (void)pointers; return 0; }
EXPORT NTSTATUS NTAPI RtlReportException(EXCEPTION_RECORD *record, PCONTEXT context, ULONG flags) { (void)record; (void)context; (void)flags; return STATUS_SUCCESS; }
EXPORT NTSTATUS NTAPI RtlReportExceptionEx(EXCEPTION_RECORD *record, PCONTEXT context, ULONG flags, PLARGE_INTEGER timeout) { (void)record; (void)context; (void)flags; (void)timeout; return STATUS_SUCCESS; }
EXPORT NTSTATUS NTAPI RtlReportSilentProcessExit(HANDLE process, NTSTATUS exit_status) { (void)process; (void)exit_status; return STATUS_SUCCESS; }
EXPORT NTSTATUS NTAPI RtlWerpReportException(ULONG pid, HANDLE process, PVOID record, PVOID context, ULONG flags, PHANDLE report) { (void)pid; (void)process; (void)record; (void)context; (void)flags; if (report) *report = NULL; return STATUS_NOT_IMPLEMENTED; }
EXPORT void NTAPI RtlRaiseNoncontinuableException(EXCEPTION_RECORD *record, PCONTEXT context) { (void)context; record->ExceptionFlags |= 1; RtlRaiseException(record); }
EXPORT BOOLEAN NTAPI RtlGuardCheckLongJumpTarget(PVOID target, BOOL is_export, PBOOL valid) { (void)target; (void)is_export; if (valid) *valid = TRUE; return TRUE; }
EXPORT NTSTATUS NTAPI RtlCheckProcessParameters(PVOID a, PVOID b, PVOID c, PVOID d) { (void)a; (void)b; (void)c; (void)d; return STATUS_SUCCESS; }
/* The libraries this process unloaded (the last 64, as RTL_UNLOAD_EVENT_TRACE records): debuggers and crash reporters read it. The loader fills it as it unloads a
 * library (ldr_record_unload in ldr2.inc), each record in the next slot of the ring; the slots not used yet are zero, which is how a reader knows where the used
 * ones end. */
typedef struct {
  PVOID BaseAddress;
  SIZE_T SizeOfImage;
  ULONG Sequence, TimeDateStamp, CheckSum;
  WCHAR ImageName[32];
  ULONG Version[2];
} RTL_UNLOAD_EVENT_TRACE_;
static RTL_UNLOAD_EVENT_TRACE_ g_unload_trace[64];
static ULONG g_unload_trace_size = sizeof(RTL_UNLOAD_EVENT_TRACE_), g_unload_trace_count = 64;
static PVOID g_unload_trace_pointer = g_unload_trace;
EXPORT PVOID NTAPI RtlGetUnloadEventTrace(void) { return g_unload_trace; }
EXPORT void NTAPI RtlGetUnloadEventTraceEx(PULONG *element_size, PULONG *element_count, PVOID *event_trace) {
  if (element_size) *element_size = &g_unload_trace_size;
  if (element_count) *element_count = &g_unload_trace_count;
  if (event_trace) *event_trace = &g_unload_trace_pointer;      /* (a pointer to the pointer: the table may be moved while a reader looks) */
}

/* ---- DbgUiConvertStateChangeStructure(Ex) ------------------------------------------------------------------------------------------------------------------------
 * The DEBUG_EVENT of the debugger API made from the DBGUI_WAIT_STATE_CHANGE NtWaitForDebugEvent gives (both laid out with this build's pointer size, as on
 * Windows). The process and thread ids are always written; DbgIdle, DbgReplyPending and any state that is not one of the event states are then
 * STATUS_UNSUCCESSFUL with the rest of the event left as it was. Otherwise the event's own fields are written; fields the state does not carry are left alone, as Windows leaves them. lpThreadLocalBase of a new thread or process
 * is the thread's TEB, read through the thread handle the state carries (NULL when that handle gives no ThreadBasicInformation). A DBG_PRINTEXCEPTION_C
 * exception is an OUTPUT_DEBUG_STRING_EVENT and a DBG_RIPEXCEPTION a RIP_EVENT; the Ex form also makes the wide DBG_PRINTEXCEPTION_WIDE_C of OutputDebugStringW a
 * Unicode OUTPUT_DEBUG_STRING_EVENT, which the older form reports as the exception it is. */
typedef struct { HANDLE HandleToThread; struct { PVOID SubSystemKey; PVOID StartAddress; } NewThread; } TCOS_DBGUI_CREATE_THREAD;
typedef struct {
  HANDLE HandleToProcess, HandleToThread;
  struct { PVOID SubSystemKey; HANDLE FileHandle; PVOID BaseOfImage; ULONG DebugInfoFileOffset, DebugInfoSize; struct { PVOID SubSystemKey; PVOID StartAddress; } InitialThread; } NewProcess;
} TCOS_DBGUI_CREATE_PROCESS;
typedef struct { HANDLE FileHandle; PVOID BaseOfDll; ULONG DebugInfoFileOffset, DebugInfoSize; PVOID NamePointer; } TCOS_DBGUI_LOAD_DLL;
typedef struct {
  ULONG NewState;
  struct { HANDLE UniqueProcess, UniqueThread; } AppClientId;
  union {
    struct { EXCEPTION_RECORD ExceptionRecord; ULONG FirstChance; } Exception;
    TCOS_DBGUI_CREATE_THREAD CreateThread;
    TCOS_DBGUI_CREATE_PROCESS CreateProcessInfo;
    struct { NTSTATUS ExitStatus; } ExitThread, ExitProcess;
    TCOS_DBGUI_LOAD_DLL LoadDll;
    struct { PVOID BaseAddress; } UnloadDll;
  } StateInfo;
} TCOS_DBGUI_WAIT_STATE_CHANGE;
typedef struct {
  DWORD dwDebugEventCode, dwProcessId, dwThreadId;
  union {
    struct { EXCEPTION_RECORD ExceptionRecord; DWORD dwFirstChance; } Exception;
    struct { HANDLE hThread; LPVOID lpThreadLocalBase; LPVOID lpStartAddress; } CreateThread;
    struct { HANDLE hFile, hProcess, hThread; LPVOID lpBaseOfImage; DWORD dwDebugInfoFileOffset, nDebugInfoSize; LPVOID lpThreadLocalBase, lpStartAddress, lpImageName; WORD fUnicode; } CreateProcessInfo;
    struct { DWORD dwExitCode; } ExitThread, ExitProcess;
    struct { HANDLE hFile; LPVOID lpBaseOfDll; DWORD dwDebugInfoFileOffset, nDebugInfoSize; LPVOID lpImageName; WORD fUnicode; } LoadDll;
    struct { LPVOID lpBaseOfDll; } UnloadDll;
    struct { LPSTR lpDebugStringData; WORD fUnicode, nDebugStringLength; } DebugString;
    struct { DWORD dwError, dwType; } RipInfo;
  } u;
} TCOS_DBG_DEBUG_EVENT;

static PVOID debug_thread_teb(HANDLE thread) {
  struct { NTSTATUS ExitStatus; PVOID TebBaseAddress; ULONG_PTR UniqueProcess, UniqueThread; ULONG_PTR AffinityMask; LONG Priority, BasePriority; } basic;
  if (!NT_SUCCESS(NtQueryInformationThread(thread, 0 /* ThreadBasicInformation */, &basic, sizeof(basic), NULL))) return NULL;
  return basic.TebBaseAddress;
}

static NTSTATUS convert_state_change(const TCOS_DBGUI_WAIT_STATE_CHANGE *state, TCOS_DBG_DEBUG_EVENT *event, BOOL wide_strings) {
  event->dwProcessId = (DWORD)(ULONG_PTR)state->AppClientId.UniqueProcess;      /* (written for every state, the failing ones too, as Windows does) */
  event->dwThreadId = (DWORD)(ULONG_PTR)state->AppClientId.UniqueThread;
  switch (state->NewState) {
    case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 10: break;      /* DbgCreateThread .. DbgUnloadDll */
    default: return (NTSTATUS)0xC0000001u;      /* DbgIdle, DbgReplyPending, unknown: STATUS_UNSUCCESSFUL */
  }
  switch (state->NewState) {
    case 2:      /* DbgCreateThreadStateChange */
      event->dwDebugEventCode = 2;      /* CREATE_THREAD_DEBUG_EVENT */
      event->u.CreateThread.hThread = state->StateInfo.CreateThread.HandleToThread;
      event->u.CreateThread.lpThreadLocalBase = debug_thread_teb(state->StateInfo.CreateThread.HandleToThread);
      event->u.CreateThread.lpStartAddress = state->StateInfo.CreateThread.NewThread.StartAddress;
      break;
    case 3: {      /* DbgCreateProcessStateChange */
      const TCOS_DBGUI_CREATE_PROCESS *info = &state->StateInfo.CreateProcessInfo;
      event->dwDebugEventCode = 3;      /* CREATE_PROCESS_DEBUG_EVENT */
      event->u.CreateProcessInfo.hFile = info->NewProcess.FileHandle;
      event->u.CreateProcessInfo.hProcess = info->HandleToProcess;
      event->u.CreateProcessInfo.hThread = info->HandleToThread;
      event->u.CreateProcessInfo.lpBaseOfImage = info->NewProcess.BaseOfImage;
      event->u.CreateProcessInfo.dwDebugInfoFileOffset = info->NewProcess.DebugInfoFileOffset;
      event->u.CreateProcessInfo.nDebugInfoSize = info->NewProcess.DebugInfoSize;
      event->u.CreateProcessInfo.lpThreadLocalBase = debug_thread_teb(info->HandleToThread);
      event->u.CreateProcessInfo.lpStartAddress = info->NewProcess.InitialThread.StartAddress;
      event->u.CreateProcessInfo.lpImageName = NULL;
      event->u.CreateProcessInfo.fUnicode = TRUE;
      break;
    }
    case 4: event->dwDebugEventCode = 4; event->u.ExitThread.dwExitCode = (DWORD)state->StateInfo.ExitThread.ExitStatus; break;
    case 5: event->dwDebugEventCode = 5; event->u.ExitProcess.dwExitCode = (DWORD)state->StateInfo.ExitProcess.ExitStatus; break;
    case 6: case 7: case 8: {      /* DbgException, DbgBreakpoint, DbgSingleStep */
      const EXCEPTION_RECORD *record = &state->StateInfo.Exception.ExceptionRecord;
      if (record->ExceptionCode == 0x40010006u) {      /* DBG_PRINTEXCEPTION_C: OutputDebugStringA */
        event->dwDebugEventCode = 8;      /* OUTPUT_DEBUG_STRING_EVENT */
        event->u.DebugString.lpDebugStringData = (LPSTR)record->ExceptionInformation[1];
        event->u.DebugString.fUnicode = FALSE;
        event->u.DebugString.nDebugStringLength = (WORD)record->ExceptionInformation[0];
      } else if (wide_strings && record->ExceptionCode == 0x4001000Au) {      /* DBG_PRINTEXCEPTION_WIDE_C: OutputDebugStringW */
        event->dwDebugEventCode = 8;
        event->u.DebugString.lpDebugStringData = (LPSTR)record->ExceptionInformation[1];
        event->u.DebugString.fUnicode = TRUE;
        event->u.DebugString.nDebugStringLength = (WORD)record->ExceptionInformation[0];
      } else if (record->ExceptionCode == 0x40010007u) {      /* DBG_RIPEXCEPTION */
        event->dwDebugEventCode = 9;      /* RIP_EVENT */
        event->u.RipInfo.dwError = (DWORD)record->ExceptionInformation[0];
        event->u.RipInfo.dwType = (DWORD)record->ExceptionInformation[1];
      } else {
        event->dwDebugEventCode = 1;      /* EXCEPTION_DEBUG_EVENT */
        event->u.Exception.ExceptionRecord = *record;
        event->u.Exception.dwFirstChance = state->StateInfo.Exception.FirstChance;
      }
      break;
    }
    case 9: {      /* DbgLoadDllStateChange */
      const TCOS_DBGUI_LOAD_DLL *info = &state->StateInfo.LoadDll;
      event->dwDebugEventCode = 6;      /* LOAD_DLL_DEBUG_EVENT */
      event->u.LoadDll.hFile = info->FileHandle;
      event->u.LoadDll.lpBaseOfDll = info->BaseOfDll;
      event->u.LoadDll.dwDebugInfoFileOffset = info->DebugInfoFileOffset;
      event->u.LoadDll.nDebugInfoSize = info->DebugInfoSize;
      event->u.LoadDll.lpImageName = info->NamePointer;
      event->u.LoadDll.fUnicode = TRUE;
      break;
    }
    default:      /* 10: DbgUnloadDllStateChange */
      event->dwDebugEventCode = 7;      /* UNLOAD_DLL_DEBUG_EVENT */
      event->u.UnloadDll.lpBaseOfDll = state->StateInfo.UnloadDll.BaseAddress;
      break;
  }
  return 0;
}
EXPORT NTSTATUS NTAPI DbgUiConvertStateChangeStructure(PVOID state, PVOID event) {
  return convert_state_change((const TCOS_DBGUI_WAIT_STATE_CHANGE *)state, (TCOS_DBG_DEBUG_EVENT *)event, FALSE);
}
EXPORT NTSTATUS NTAPI DbgUiConvertStateChangeStructureEx(PVOID state, PVOID event) {
  return convert_state_change((const TCOS_DBGUI_WAIT_STATE_CHANGE *)state, (TCOS_DBG_DEBUG_EVENT *)event, TRUE);
}
