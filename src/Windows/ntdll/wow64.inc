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

/* The 32-bit ntdll.dll's way to the kernel (docs/Wow64.md). The kernel's services are written for 64-bit programs; a 32-bit program calls them through
 * INT 2E with the service number in EAX and, in EDX, the address of the arguments, each widened to 64 bits, and with the structures that depend on the
 * pointer size in their 64-bit layout. This file has what the generated Nt* functions (wow64_services.inc) are made of, the services whose buffers need
 * converting by hand, and the start of a 32-bit process: the 32-bit PEB, process parameters and loader lists, made from the 64-bit ones the kernel wrote.
 * Included by ntdll.c when it is built for i386 only. */

#define WOW_HANDLE(h) ((ULONG64)(LONG64)(LONG_PTR)(h))      /* sign-extended: the pseudo handles -1 and -2 stay what they are */
#define WOW_POINTER(p) ((ULONG64)(ULONG_PTR)(p))

static __attribute__((noinline)) NTSTATUS wow_service(ULONG number, const ULONG64 *arguments) {
  NTSTATUS status;
  __asm__ volatile("int $0x2e" : "=a"(status) : "a"(number), "d"(arguments) : "memory", "cc");
  return status;
}

/* The structures nearly every service reads, as a 64-bit program has them. */
typedef struct { USHORT Length, MaximumLength; ULONG pad; ULONG64 Buffer; } UNICODE_STRING64;
typedef struct {
  ULONG Length, pad0;
  ULONG64 RootDirectory, ObjectName;
  ULONG Attributes, pad1;
  ULONG64 SecurityDescriptor, SecurityQualityOfService;
  UNICODE_STRING64 name;      /* (what ObjectName points at) */
} WOW_OBJECT_ATTRIBUTES;

static ULONG64 wow_unicode_string(UNICODE_STRING64 *out, const UNICODE_STRING *in) {
  if (!in) return 0;
  out->Length = in->Length;
  out->MaximumLength = in->MaximumLength;
  out->pad = 0;
  out->Buffer = WOW_POINTER(in->Buffer);
  return WOW_POINTER(out);
}

static ULONG64 wow_object_attributes(WOW_OBJECT_ATTRIBUTES *out, const OBJECT_ATTRIBUTES *in) {
  if (!in) return 0;
  out->Length = 0x30;
  out->pad0 = out->pad1 = 0;
  out->RootDirectory = WOW_HANDLE(in->RootDirectory);
  out->ObjectName = wow_unicode_string(&out->name, in->ObjectName);
  out->Attributes = in->Attributes;
  out->SecurityDescriptor = WOW_POINTER(in->SecurityDescriptor);      /* (a self-relative descriptor is the same for both; an absolute one is not understood) */
  out->SecurityQualityOfService = WOW_POINTER(in->SecurityQualityOfService);
  return WOW_POINTER(out);
}

#include "wow64_services.inc"

/* ---- services written by hand ------------------------------------------------------------------------------------------------------------------------ */

/* The handles are an array of pointer-sized values. */
/* (ntdll.c's NtWaitForMultipleObjects, which runs the queued APCs, calls this.) */
NTSTATUS NTAPI RawNtWaitForMultipleObjects(ULONG count, const HANDLE *handles, ULONG type, BOOLEAN alertable, PLARGE_INTEGER timeout) {
  ULONG64 wide[64];
  if (count > 64) return (NTSTATUS)0xC00000EFu;      /* STATUS_INVALID_PARAMETER_1 */
  for (ULONG i = 0; i < count; ++i) wide[i] = WOW_HANDLE(handles[i]);
  const ULONG64 v[5] = {count, WOW_POINTER(wide), type, alertable, WOW_POINTER(timeout)};
  return wow_service(NT_SERVICE_NtWaitForMultipleObjects, v);
}

/* MEMORY_BASIC_INFORMATION (class 0) and MEMORY_SECTION_NAME (class 2) have pointer-sized fields; the other classes are passed as they are. */
EXPORT NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE process, PVOID address, ULONG information_class, PVOID buffer, SIZE_T size, PSIZE_T returned) {
  ULONG64 length = 0;
  if (information_class == 2) {
    /* MemoryMappedFilenameInformation: a MEMORY_SECTION_NAME, a UNICODE_STRING with the characters after it. The kernel's has the 16-byte UNICODE_STRING of
     * x64, this one the 8-byte one: the kernel fills a buffer 8 bytes larger, whose size checks are then the same as for this one, and the name moves up. */
    BYTE local[1024];
    BYTE *wide = local;
    PVOID allocated = NULL;
    SIZE_T allocated_size = 0;
    if (size > sizeof(local) - 8) {      /* (a long name: room for it outside the stack) */
      allocated_size = size + 8;
      const NTSTATUS made = NtAllocateVirtualMemory(NtCurrentProcess(), &allocated, 0, &allocated_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
      if (!NT_SUCCESS(made)) return made;
      wide = allocated;
    }
    const ULONG64 v[6] = {WOW_HANDLE(process), WOW_POINTER(address), information_class, WOW_POINTER(wide), (ULONG64)size + 8, WOW_POINTER(&length)};
    const NTSTATUS status = wow_service(NT_SERVICE_NtQueryVirtualMemory, v);
    if (NT_SUCCESS(status)) {
      const USHORT name_length = *(const USHORT *)wide, maximum = *(const USHORT *)(wide + 2);
      UNICODE_STRING *out = buffer;
      for (USHORT i = 0; i < maximum; ++i) ((BYTE *)buffer)[8 + i] = wide[16 + i];      /* (the characters and their terminator; the buffers are apart) */
      out->Length = name_length;
      out->MaximumLength = maximum;
      out->Buffer = (PWSTR)((BYTE *)buffer + 8);
    }
    if (allocated) {
      allocated_size = 0;
      NtFreeVirtualMemory(NtCurrentProcess(), &allocated, &allocated_size, MEM_RELEASE);
    }
    if (returned && length >= 8) *returned = (SIZE_T)(length - 8);      /* (the size it takes here: 8 bytes less) */
    return status;
  }
  if (information_class != 0) {
    const ULONG64 v[6] = {WOW_HANDLE(process), WOW_POINTER(address), information_class, WOW_POINTER(buffer), size, WOW_POINTER(&length)};
    const NTSTATUS status = wow_service(NT_SERVICE_NtQueryVirtualMemory, v);
    if (returned) *returned = (SIZE_T)length;
    return status;
  }
  struct { ULONG64 BaseAddress, AllocationBase; ULONG AllocationProtect, pad; ULONG64 RegionSize; ULONG State, Protect, Type, pad2; } wide;
  if (size < sizeof(MEMORY_BASIC_INFORMATION)) return (NTSTATUS)0xC0000004u;      /* STATUS_INFO_LENGTH_MISMATCH */
  const ULONG64 v[6] = {WOW_HANDLE(process), WOW_POINTER(address), 0, WOW_POINTER(&wide), sizeof(wide), WOW_POINTER(&length)};
  const NTSTATUS status = wow_service(NT_SERVICE_NtQueryVirtualMemory, v);
  if (status < 0) return status;
  MEMORY_BASIC_INFORMATION *out = (MEMORY_BASIC_INFORMATION *)buffer;
  out->BaseAddress = (PVOID)(ULONG_PTR)wide.BaseAddress;
  out->AllocationBase = (PVOID)(ULONG_PTR)wide.AllocationBase;
  out->AllocationProtect = wide.AllocationProtect;
  out->RegionSize = wide.RegionSize > 0xFFFFFFFFull ? 0xFFFFF000u : (SIZE_T)wide.RegionSize;
  out->State = wide.State;
  out->Protect = wide.Protect;
  out->Type = wide.Type;
  if (returned) *returned = sizeof(MEMORY_BASIC_INFORMATION);
  return status;
}

/* NtMapViewOfSectionEx: the extended parameters in the 64-bit layout. An entry is 16 bytes either way (a pointer is the low half of its second 8 bytes); the
 * MEM_ADDRESS_REQUIREMENTS an entry of type 1 points at has three pointer-sized fields, widened here. More than six entries name a type twice or one that does not exist
 * (there are six), which the service refuses anyway. */
EXPORT NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *base, PLARGE_INTEGER offset, PSIZE_T size, ULONG type, ULONG protect, PVOID parameters, ULONG count) {
  struct { ULONG64 type, value; } wide[6];
  ULONG64 requirements[3] = {0, 0, 0};
  const struct { ULONG64 type; ULONG low, high; } *narrow = parameters;
  if (count > 6 || (count && !parameters)) return STATUS_INVALID_PARAMETER;
  for (ULONG i = 0; i < count; ++i) {
    wide[i].type = narrow[i].type;
    wide[i].value = narrow[i].low | ((ULONG64)narrow[i].high << 32);
    if ((narrow[i].type & 0xFF) == 1 && narrow[i].low) {      /* MemExtendedParameterAddressRequirements */
      const ULONG *fields = (const ULONG *)(ULONG_PTR)narrow[i].low;
      requirements[0] = fields[0];
      requirements[1] = fields[1];
      requirements[2] = fields[2];
      wide[i].value = WOW_POINTER(requirements);
    }
  }
  ULONG64 address = base ? (ULONG64)(ULONG_PTR)*base : 0, bytes = size ? (ULONG64)*size : 0;
  const ULONG64 v[9] = {WOW_HANDLE(section), WOW_HANDLE(process), base ? WOW_POINTER(&address) : 0, WOW_POINTER(offset), size ? WOW_POINTER(&bytes) : 0, type, protect,
                        count ? WOW_POINTER(wide) : 0, count};
  const NTSTATUS status = wow_service(NT_SERVICE_NtMapViewOfSectionEx, v);
  if (base) *base = (PVOID)(ULONG_PTR)address;
  if (size) *size = (SIZE_T)bytes;
  return status;
}
EXPORT NTSTATUS NTAPI ZwMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *base, PLARGE_INTEGER offset, PSIZE_T size, ULONG type, ULONG protect, PVOID parameters, ULONG count) {
  return NtMapViewOfSectionEx(section, process, base, offset, size, type, protect, parameters, count);
}

/* NtGetWriteWatch: the 32-bit caller's array holds 4-byte addresses and its count is 32 bits, so the pages are asked for a few at a time in the 64-bit layout. The
 * service resets (WRITE_WATCH_FLAG_RESET) only the pages it scanned, so asking piece by piece resets what one call would. */
EXPORT NTSTATUS NTAPI NtGetWriteWatch(HANDLE process, ULONG flags, PVOID base, SIZE_T size, PVOID *addresses, ULONG_PTR *count, PULONG granularity) {
  ULONG64 found[64];
  ULONG_PTR total = 0, wanted;
  ULONG64 at = (ULONG64)(ULONG_PTR)base, end = at + size;
  if (!count || !granularity) return STATUS_ACCESS_VIOLATION;
  wanted = *count;
  if (!wanted || !size) return STATUS_INVALID_PARAMETER;
  do {
    ULONG64 room = wanted - total < 64 ? wanted - total : 64, step_granularity = 0;
    const ULONG64 v[7] = {WOW_HANDLE(process), flags, at, end - at, WOW_POINTER(found), WOW_POINTER(&room), WOW_POINTER(&step_granularity)};
    const NTSTATUS status = wow_service(NT_SERVICE_NtGetWriteWatch, v);
    if (status < 0) return status;
    for (ULONG64 i = 0; i < room; ++i) addresses[total + i] = (PVOID)(ULONG_PTR)found[i];
    total += (ULONG_PTR)room;
    if (room < 64 || !room) break;      /* (fewer than asked for: the range is done) */
    at = (found[room - 1] & ~(ULONG64)0xFFF) + 0x1000;
  } while (total < wanted && at < end);
  *count = total;
  *granularity = 0x1000;
  return STATUS_SUCCESS;
}
EXPORT NTSTATUS NTAPI ZwGetWriteWatch(HANDLE process, ULONG flags, PVOID base, SIZE_T size, PVOID *addresses, ULONG_PTR *count, PULONG granularity) {
  return NtGetWriteWatch(process, flags, base, size, addresses, count, granularity);
}
EXPORT NTSTATUS NTAPI NtResetWriteWatch(HANDLE process, PVOID base, SIZE_T size) {
  const ULONG64 v[3] = {WOW_HANDLE(process), WOW_POINTER(base), size};
  return wow_service(NT_SERVICE_NtResetWriteWatch, v);
}
EXPORT NTSTATUS NTAPI ZwResetWriteWatch(HANDLE process, PVOID base, SIZE_T size) { return NtResetWriteWatch(process, base, size); }

/* The token service (token.c, advapi32): one call with an operation and five numbers, which are handles, sizes and addresses by the operation. A
 * handle keeps its sign (the current process and thread are -1 and -2); the operations that give a handle back write 64 bits, here into a copy. */
#include "../tcos_token.h"
EXPORT NTSTATUS NTAPI NtTcosToken(ULONG operation, ULONG_PTR a, ULONG_PTR b, ULONG_PTR c, ULONG_PTR d, ULONG_PTR e) {
  ULONG64 v[6] = {operation, (ULONG64)(LONG64)(LONG_PTR)a, (ULONG64)(LONG64)(LONG_PTR)b, (ULONG64)(LONG64)(LONG_PTR)c, (ULONG64)(LONG64)(LONG_PTR)d, (ULONG64)(LONG64)(LONG_PTR)e};
  ULONG64 handle = 0;
  ULONG_PTR *out = NULL;
  switch (operation) {
    case TCOS_TOKEN_CREATE: out = (ULONG_PTR *)e; if (out) v[5] = WOW_POINTER(&handle); break;
    case TCOS_TOKEN_OPEN_PROCESS: case TCOS_TOKEN_OPEN_THREAD: out = (ULONG_PTR *)c; if (out) v[3] = WOW_POINTER(&handle); break;
    case TCOS_TOKEN_CALLER: out = (ULONG_PTR *)a; if (out) v[1] = WOW_POINTER(&handle); break;
    default: break;
  }
  const NTSTATUS status = wow_service(NT_SERVICE_NtTcosToken, v);
  if (out && status >= 0) *out = (ULONG_PTR)handle;
  return status;
}

/* NtSetInformationFile: the classes that name a file - a rename (10, and 65 with flags) and a hard link (11, 72) - are
 * {replace or flags, HANDLE root, ULONG name length, WCHAR name[]}, which is 12 bytes before the name here and 20 in the kernel; the completion port
 * of a file (30) is {HANDLE port, PVOID key}. The other classes hold no handle or pointer and go as they are. */
#define WOW_FILE_NAME_BYTES 1040      /* (a path of 520 characters: longer names are refused) */
EXPORT NTSTATUS NTAPI NtSetInformationFile(HANDLE file, PIO_STATUS_BLOCK status_block, PVOID information, ULONG length, ULONG information_class) {
  ULONG64 v[5] = {WOW_HANDLE(file), WOW_POINTER(status_block), WOW_POINTER(information), length, information_class};
  if (information && (information_class == 10 || information_class == 11 || information_class == 65 || information_class == 72)) {
    struct { ULONG replace, pad; ULONG64 root; ULONG name_bytes; WCHAR name[WOW_FILE_NAME_BYTES / 2]; } wide;
    const struct { ULONG replace; HANDLE root; ULONG name_bytes; WCHAR name[1]; } *narrow = information;
    if (length < 12 || narrow->name_bytes > length - 12) return (NTSTATUS)0xC0000004u;      /* STATUS_INFO_LENGTH_MISMATCH */
    if (narrow->name_bytes > WOW_FILE_NAME_BYTES) return (NTSTATUS)0xC0000106u;               /* STATUS_NAME_TOO_LONG */
    wide.replace = narrow->replace; wide.pad = 0; wide.root = WOW_HANDLE(narrow->root); wide.name_bytes = narrow->name_bytes;
    for (ULONG i = 0; i < narrow->name_bytes / 2; ++i) wide.name[i] = narrow->name[i];
    v[2] = WOW_POINTER(&wide);
    v[3] = 20 + narrow->name_bytes;
    return wow_service(NT_SERVICE_NtSetInformationFile, v);
  }
  if (information && information_class == 30 && length == 2 * sizeof(ULONG_PTR)) {
    const ULONG64 wide[2] = {WOW_HANDLE(((const HANDLE *)information)[0]), WOW_POINTER(((const PVOID *)information)[1])};
    v[2] = WOW_POINTER(wide);
    v[3] = sizeof(wide);
    return wow_service(NT_SERVICE_NtSetInformationFile, v);
  }
  return wow_service(NT_SERVICE_NtSetInformationFile, v);
}

static PEB *g_wow_peb;      /* the 32-bit PEB (wow64_start_process) */

/* ProcessBasicInformation (class 0) and ThreadBasicInformation (class 0) have pointer-sized fields - and name the PEB and the TEB, which for a 32-bit
 * program are the 32-bit ones. The other classes are passed as they are. */
EXPORT NTSTATUS NTAPI NtQueryInformationProcess(HANDLE process, ULONG information_class, PVOID buffer, ULONG size, PULONG returned) {
  /* A class whose answer is one pointer-sized value (the debug port, "is it a 32-bit process", the debug object): 8 bytes in the kernel, 4 here. */
  if ((information_class == 7 || information_class == 26 || information_class == 30) && size == sizeof(ULONG_PTR) && buffer) {
    ULONG64 wide = 0;
    const ULONG64 v[5] = {WOW_HANDLE(process), information_class, WOW_POINTER(&wide), sizeof(wide), 0};
    const NTSTATUS status = wow_service(NT_SERVICE_NtQueryInformationProcess, v);
    if (status >= 0) { *(ULONG_PTR *)buffer = (ULONG_PTR)wide; if (returned) *returned = sizeof(ULONG_PTR); }
    return status;
  }
  /* (48 bytes: these libraries' own callers, which were written for the 64-bit record and read it as such) */
  if (information_class != 0 || size == 48) {
    const ULONG64 v[5] = {WOW_HANDLE(process), information_class, WOW_POINTER(buffer), size, WOW_POINTER(returned)};
    return wow_service(NT_SERVICE_NtQueryInformationProcess, v);
  }
  struct { ULONG ExitStatus, pad; ULONG64 PebBaseAddress, AffinityMask; ULONG BasePriority, pad2; ULONG64 UniqueProcessId, InheritedFromUniqueProcessId; } wide;
  struct Narrow { ULONG ExitStatus; PVOID PebBaseAddress; ULONG_PTR AffinityMask; ULONG BasePriority; ULONG_PTR UniqueProcessId, InheritedFromUniqueProcessId; };
  if (size != sizeof(struct Narrow)) return (NTSTATUS)0xC0000004u;
  const ULONG64 v[5] = {WOW_HANDLE(process), 0, WOW_POINTER(&wide), sizeof(wide), 0};
  const NTSTATUS status = wow_service(NT_SERVICE_NtQueryInformationProcess, v);
  if (status < 0) return status;
  struct Narrow *out = (struct Narrow *)buffer;
  out->ExitStatus = wide.ExitStatus;
  out->PebBaseAddress = process == NtCurrentProcess() ? (PVOID)g_wow_peb : (PVOID)(ULONG_PTR)wide.PebBaseAddress;      /* (another process's: the PEB the kernel knows) */
  out->AffinityMask = (ULONG_PTR)wide.AffinityMask;
  out->BasePriority = wide.BasePriority;
  out->UniqueProcessId = (ULONG_PTR)wide.UniqueProcessId;
  out->InheritedFromUniqueProcessId = (ULONG_PTR)wide.InheritedFromUniqueProcessId;
  if (returned) *returned = sizeof(struct Narrow);
  return status;
}
EXPORT NTSTATUS NTAPI NtQueryInformationThread(HANDLE thread, ULONG information_class, PVOID buffer, ULONG size, PULONG returned) {
  if (information_class != 0 || size == 48) {      /* (48 bytes: as above) */
    const ULONG64 v[5] = {WOW_HANDLE(thread), information_class, WOW_POINTER(buffer), size, WOW_POINTER(returned)};
    return wow_service(NT_SERVICE_NtQueryInformationThread, v);
  }
  struct { ULONG ExitStatus, pad; ULONG64 TebBaseAddress, UniqueProcess, UniqueThread, AffinityMask; ULONG Priority, BasePriority; } wide;
  struct Narrow { ULONG ExitStatus; PVOID TebBaseAddress; ULONG_PTR UniqueProcess, UniqueThread, AffinityMask; ULONG Priority, BasePriority; };
  if (size != sizeof(struct Narrow)) return (NTSTATUS)0xC0000004u;
  const ULONG64 v[5] = {WOW_HANDLE(thread), 0, WOW_POINTER(&wide), sizeof(wide), 0};
  const NTSTATUS status = wow_service(NT_SERVICE_NtQueryInformationThread, v);
  if (status < 0) return status;
  struct Narrow *out = (struct Narrow *)buffer;
  out->ExitStatus = wide.ExitStatus;
  out->TebBaseAddress = wide.TebBaseAddress ? (PVOID)((ULONG_PTR)wide.TebBaseAddress + 0x2000) : NULL;      /* the 32-bit TEB follows the one the kernel names */
  out->UniqueProcess = (ULONG_PTR)wide.UniqueProcess;
  out->UniqueThread = (ULONG_PTR)wide.UniqueThread;
  out->AffinityMask = (ULONG_PTR)wide.AffinityMask;
  out->Priority = wide.Priority;
  out->BasePriority = wide.BasePriority;
  if (returned) *returned = sizeof(struct Narrow);
  return status;
}

/* Passed as it is: the buffers hold no pointers in the classes these libraries ask for. (The classes that do are not converted yet.) */
EXPORT NTSTATUS NTAPI NtQuerySystemInformation(ULONG information_class, PVOID buffer, ULONG size, PULONG returned) {
  const ULONG64 v[4] = {information_class, WOW_POINTER(buffer), size, WOW_POINTER(returned)};
  return wow_service(NT_SERVICE_NtQuerySystemInformation, v);
}
/* An object's name (class 1) and type (class 2) begin with a UNICODE_STRING whose characters follow the structure: 16 bytes and then the text for
 * the kernel (104 and the text for a type), 8 here (and 96). The kernel fills a buffer of its layout, which is copied into the caller's: the string's
 * header narrowed, what follows it moved down by the 8 bytes the header lost. The other classes hold no pointers. */
#define WOW_OBJECT_INFORMATION 1024      /* (the kernel's longest: a name of 256 units and the structure) */
EXPORT NTSTATUS NTAPI NtQueryObject(HANDLE handle, ULONG information_class, PVOID buffer, ULONG size, PULONG returned) {
  if (information_class != 1 && information_class != 2) {
    const ULONG64 v[5] = {WOW_HANDLE(handle), information_class, WOW_POINTER(buffer), size, WOW_POINTER(returned)};
    return wow_service(NT_SERVICE_NtQueryObject, v);
  }
  const ULONG head = information_class == 1 ? 16 : 104;      /* (where the kernel's text begins) */
  BYTE wide[WOW_OBJECT_INFORMATION];
  ULONG need = 0;
  const ULONG wide_size = !buffer ? 0 : size > WOW_OBJECT_INFORMATION - 8 ? WOW_OBJECT_INFORMATION : size + 8;
  const ULONG64 v[5] = {WOW_HANDLE(handle), information_class, wide_size ? WOW_POINTER(wide) : 0, wide_size, WOW_POINTER(&need)};
  const NTSTATUS status = wow_service(NT_SERVICE_NtQueryObject, v);
  if (returned) *returned = need >= 8 ? need - 8 : need;
  if (status < 0 || !buffer) return status;
  if (need < head || need > wide_size) return (NTSTATUS)0xC0000004;      /* STATUS_INFO_LENGTH_MISMATCH (not what the kernel said it wrote) */
  BYTE *out = buffer;
  UNICODE_STRING *name = buffer;
  name->Length = *(const USHORT *)wide;
  name->MaximumLength = *(const USHORT *)(wide + 2);
  name->Buffer = *(const ULONG64 *)(wide + 8) ? (PWSTR)(out + head - 8) : NULL;
  for (ULONG i = 16; i < need; ++i) out[i - 8] = wide[i];
  return status;
}

/* ---- the start of a 32-bit process ------------------------------------------------------------------------------------------------------------------- */

/* The kernel wrote the PEB, the process parameters and the loader lists as a 64-bit program reads them (it reads them itself), and, as under WoW64, the
 * 32-bit PEB (the page after the PEB) and 32-bit process parameters with their own copies of the strings, which a 64-bit program looking at this one
 * finds there. A 32-bit program - and every line of these libraries, built for i386 - reads the 32-bit ones; what they still lack is made here, once,
 * before anything looks: the first thread calls this first thing. The loader lists are new (headers that point at the kernel's strings), and the parameters'
 * numbers and handles are taken again from the 64-bit ones, which the system may have set after it wrote both (the standard handles of the child). */
static ULONG64 wide_at(const BYTE *p) { return *(const ULONG64 *)p; }
static void narrow_string(UNICODE_STRING *out, const BYTE *in) {
  out->Length = *(const USHORT *)in;
  out->MaximumLength = *(const USHORT *)(in + 2);
  out->Buffer = (PWSTR)(ULONG_PTR)wide_at(in + 8);
}

static void wow64_start_process(const BYTE *peb64) {
  const BYTE *parameters64 = (const BYTE *)(ULONG_PTR)wide_at(peb64 + 0x20);
  const BYTE *ldr64 = (const BYTE *)(ULONG_PTR)wide_at(peb64 + 0x18);
  /* How many modules the kernel listed. */
  ULONG modules = 0;
  if (ldr64) {
    const BYTE *head = ldr64 + 0x10;
    for (const BYTE *e = (const BYTE *)(ULONG_PTR)wide_at(head); e != head && modules < 4096; e = (const BYTE *)(ULONG_PTR)wide_at(e)) ++modules;
  }
  const SIZE_T entry_bytes = (sizeof(LDR_DATA_TABLE_ENTRY) + 15) & ~(SIZE_T)15;
  PVOID base = NULL;
  SIZE_T size = sizeof(PEB_LDR_DATA) + 16 + (SIZE_T)modules * entry_bytes;
  if (NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &size, 0x3000, 4) < 0) NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)0xC0000017u);      /* MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE */
  PEB *peb = (PEB *)(peb64 + 0x1000);      /* the 32-bit PEB the kernel made */
  BYTE *block = (BYTE *)peb;
  PEB_LDR_DATA *ldr = (PEB_LDR_DATA *)base;
  LDR_DATA_TABLE_ENTRY *entries = (LDR_DATA_TABLE_ENTRY *)((BYTE *)ldr + ((sizeof(PEB_LDR_DATA) + 15) & ~(SIZE_T)15));

  /* The PEB: what may have changed since the kernel wrote it (a debugger that attached before this ran). */
  peb->BeingDebugged = peb64[2];
  *(ULONG *)(block + 0x68) = *(const ULONG *)(peb64 + 0xBC);       /* NtGlobalFlag */

  RTL_USER_PROCESS_PARAMETERS *parameters = peb->ProcessParameters;
  if (parameters64 && parameters) {
    parameters->Flags = *(const ULONG *)(parameters64 + 0x08);
    parameters->ConsoleHandle = (HANDLE)(ULONG_PTR)wide_at(parameters64 + 0x10);
    parameters->ConsoleFlags = *(const ULONG *)(parameters64 + 0x18);
    parameters->StandardInput = (HANDLE)(ULONG_PTR)wide_at(parameters64 + 0x20);
    parameters->StandardOutput = (HANDLE)(ULONG_PTR)wide_at(parameters64 + 0x28);
    parameters->StandardError = (HANDLE)(ULONG_PTR)wide_at(parameters64 + 0x30);
    parameters->CurrentDirectoryHandle = (HANDLE)(ULONG_PTR)wide_at(parameters64 + 0x48);
    if (!parameters->DllPath.Buffer) narrow_string(&parameters->DllPath, parameters64 + 0x50);
    parameters->Environment = (PVOID)(ULONG_PTR)wide_at(parameters64 + 0x80);
    const ULONG *numbers = (const ULONG *)(parameters64 + 0x88);      /* StartingX ... ShowWindowFlags */
    parameters->StartingX = numbers[0]; parameters->StartingY = numbers[1]; parameters->CountX = numbers[2]; parameters->CountY = numbers[3];
    parameters->CountCharsX = numbers[4]; parameters->CountCharsY = numbers[5]; parameters->FillAttribute = numbers[6];
    parameters->WindowFlags = numbers[7]; parameters->ShowWindowFlags = numbers[8];
    *(SIZE_T *)((BYTE *)parameters + PARAMS_ENVIRONMENT_SIZE) = (SIZE_T)wide_at(parameters64 + 0x3F0);
  }

  if (ldr64) {
    ldr->Length = sizeof(*ldr);
    ldr->Initialized = 1;
    LIST_ENTRY *load = &ldr->InLoadOrderModuleList, *memory = &ldr->InMemoryOrderModuleList, *init = &ldr->InInitializationOrderModuleList;
    load->Flink = load->Blink = load;
    memory->Flink = memory->Blink = memory;
    init->Flink = init->Blink = init;
    /* The modules in the order they were loaded (and the same order in memory). */
    const BYTE *head = ldr64 + 0x10;
    ULONG i = 0;
    for (const BYTE *e = (const BYTE *)(ULONG_PTR)wide_at(head); e != head && i < modules; e = (const BYTE *)(ULONG_PTR)wide_at(e), ++i) {
      LDR_DATA_TABLE_ENTRY *m = (LDR_DATA_TABLE_ENTRY *)((BYTE *)entries + i * entry_bytes);
      m->DllBase = (PVOID)(ULONG_PTR)wide_at(e + 0x30);
      m->EntryPoint = (PVOID)(ULONG_PTR)wide_at(e + 0x38);
      m->SizeOfImage = *(const ULONG *)(e + 0x40);
      narrow_string(&m->FullDllName, e + 0x48);
      narrow_string(&m->BaseDllName, e + 0x58);
      m->Flags = *(const ULONG *)(e + 0x68);
      m->LoadCount = *(const USHORT *)(e + 0x6C);
      m->TlsIndex = *(const USHORT *)(e + 0x6E);
      m->InLoadOrderLinks.Flink = load; m->InLoadOrderLinks.Blink = load->Blink; load->Blink->Flink = &m->InLoadOrderLinks; load->Blink = &m->InLoadOrderLinks;
      m->InMemoryOrderLinks.Flink = memory; m->InMemoryOrderLinks.Blink = memory->Blink; memory->Blink->Flink = &m->InMemoryOrderLinks; memory->Blink = &m->InMemoryOrderLinks;
      m->InInitializationOrderLinks.Flink = m->InInitializationOrderLinks.Blink = &m->InInitializationOrderLinks;      /* (not in that list unless the kernel put it there) */
    }
    /* The order their entry points run in: the kernel's list links the entries at +0x20; each is found again by its place in the load order. */
    const BYTE *init_head = ldr64 + 0x30;
    for (const BYTE *link = (const BYTE *)(ULONG_PTR)wide_at(init_head); link != init_head; link = (const BYTE *)(ULONG_PTR)wide_at(link)) {
      const BYTE *wanted = link - 0x20;
      ULONG k = 0;
      const BYTE *e = (const BYTE *)(ULONG_PTR)wide_at(head);
      for (; e != head && e != wanted && k < modules; e = (const BYTE *)(ULONG_PTR)wide_at(e)) ++k;
      if (e != wanted || k >= modules) continue;
      LDR_DATA_TABLE_ENTRY *m = (LDR_DATA_TABLE_ENTRY *)((BYTE *)entries + k * entry_bytes);
      m->InInitializationOrderLinks.Flink = init; m->InInitializationOrderLinks.Blink = init->Blink; init->Blink->Flink = &m->InInitializationOrderLinks; init->Blink = &m->InInitializationOrderLinks;
    }
    peb->Ldr = ldr;
  }
  g_wow_peb = peb;
  *(PEB **)TEB_BYTE(NtCurrentTeb(), 0x30) = peb;      /* TEB.ProcessEnvironmentBlock: NtCurrentPeb() from here on */
}

/* A thread made later finds the PEB the first one made. */
static void wow64_start_thread(void) { *(PEB **)TEB_BYTE(NtCurrentTeb(), 0x30) = g_wow_peb; }

/* LdrInitializeThunk of the 32-bit ntdll: the kernel starts a 32-bit thread in RtlUserThreadStart or TcosThreadStart directly (its WoW64 side has no 64-bit ntdll
 * to go through first), so nothing calls this; a program that calls it gets STATUS_NOT_IMPLEMENTED, as before it was a function of the 64-bit ntdll. */
EXPORT NTSTATUS NTAPI LdrInitializeThunk(void) { return STATUS_NOT_IMPLEMENTED; }
