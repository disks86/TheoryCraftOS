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

/* mfplat.dll for TheoryCraftOS: the platform of Media Foundation - the objects every Media Foundation program is built from. MFStartup succeeds, and what a
 * program then makes with the functions below works as Windows documents it.
 *
 * What is here (one .inc file an area):
 *  - the platform's lifetime (this file): MFStartup / MFShutdown / MFLockPlatform / MFUnlockPlatform, MFGetSystemTime, MFHeapAlloc / MFHeapFree, MFllMulDiv;
 *  - attributes.inc: MFCreateAttributes and IMFAttributes, the attribute blob (MFGetAttributesAsBlob(Size), MFInitAttributesFromBlob) and its stream form;
 *  - mediatype.inc: MFCreateMediaType and IMFMediaType / IMFVideoMediaType / IMFAudioMediaType, the conversions from and to WAVEFORMATEX, VIDEOINFOHEADER(2),
 *    MPEG1VIDEOINFO, MPEG2VIDEOINFO, AM_MEDIA_TYPE and MFVIDEOFORMAT, the table of uncompressed video formats with the image size, stride and plane size
 *    functions, MFCopyImage, the frame rate table, the DXGI / Direct3D 9 format maps, wrapped media types;
 *  - buffer.inc: memory buffers (plain, aligned, wrappers), 2D buffers (IMF2DBuffer, IMF2DBuffer2), buffers over a Direct3D 11 texture (IMFDXGIBuffer) and over a
 *    Direct3D 9 surface, MFCreateMediaBufferFromMediaType;
 *  - sample.inc: MFCreateSample and IMFSample, tracked samples, the video sample allocator (IMFVideoSampleAllocatorEx / IMFVideoSampleAllocatorCallback);
 *  - event.inc: MFCreateCollection, MFCreateMediaEvent, MFCreateEventQueue, MFCreateAsyncResult, MFInvokeCallback;
 *  - queue.inc: the work queues - the platform's own, a program's (standard, window, multithreaded, serial, shared), scheduled, waiting and periodic items, and
 *    their registration with the Multimedia Class Scheduler (avrt.dll). Callbacks run on threads of this library;
 *  - dxgi.inc: MFCreateDXGIDeviceManager (IMFDXGIDeviceManager) and the shared one (MFLockDXGIDeviceManager);
 *  - transform.inc: the registry of transforms (MFTRegister / MFTUnregister under HKCR\MediaFoundation\Transforms, the process's local registrations), their
 *    enumeration (MFTEnum, MFTEnumEx, MFTEnum2 with IMFActivate objects, MFTGetInfo). No transform comes with the system: an enumeration of what nobody
 *    registered has no results;
 *  - blob.inc: the readers of serialized data (the attribute blob, the cursor a serialized presentation is read with), which a host test runs too;
 *  - bytestream.inc: byte streams over files (MFCreateFile, MFCreateTempFile, MFBeginCreateFile) and over IStreams, their wrapper, and IStreams over them;
 *  - descriptor.inc: stream and presentation descriptors and the serialized presentation;
 *  - clock.inc: the system time source;
 *  - plugin.inc: the plug-in control (preferred and disabled classes);
 *  - resolver.inc: the source resolver, the scheme and byte stream handlers of the process and of the registry, MFGetSupportedSchemes / MimeTypes. The file:
 *    scheme is built in; no media source comes with this library, so a media source is made only by a handler somebody registered;
 *  - misc.inc: MFInitVideoFormat, MFGetMFTMerit, MFJoinWorkQueue / MFUnjoinWorkQueue (a file's I/O completions on a work queue).
 *
 * What is not here: sockets and name resolution, content protection, sensors, shared memory buffers, media extensions, MFSerializeEvent /
 * MFDeserializeEvent, the undocumented MFGetPlatformVersion / MFGetPlatformFlags / MFAppendCollection (the build's stubs, which answer E_NOTIMPL), and what
 * unimplemented.inc lists with its reasons: WIC bitmap buffers (no windowscodecs.dll), MFCombineSamples / MFSplitSample and the multiplexed-stream helpers
 * (Windows does not document what those objects hold). Each of these fails with E_NOTIMPL and its out-parameters cleared.
 *
 * Built freestanding over kernel32.dll, ntdll.dll, ole32.dll (the task allocator, PROPVARIANTs, CoCreateInstance, marshalling) and advapi32.dll (the registry);
 * avrt.dll and user32.dll are loaded when a work queue needs them. */
#define COBJMACROS
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mmreg.h>
#include <d3d9.h>
#include <d3d11.h>
#include <dxva2api.h>
#include <strmif.h>
#include <amvideo.h>
#include <dvdmedia.h>
#include <uuids.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <evr.h>
#include <cguid.h>
#include <ks.h>
#include <ksmedia.h>

/* (cguid.h only declares it; the C runtime's uuid library, which defines it, is not linked) */
static const GUID kGuidNull;
#undef GUID_NULL
#define GUID_NULL kGuidNull

#ifndef AMCOPYPROTECT_RestrictDuplication
#define AMCOPYPROTECT_RestrictDuplication 0x00000001
#endif

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */
#include "../tcos_memory.h"      /* (memcpy, memmove, memset: the DLL imports no C library) */

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *p = a, *q = b;
  for (; n; --n, ++p, ++q)
    if (*p != *q) return *p < *q ? -1 : 1;
  return 0;
}

/* ---- Small helpers shared by every area ---- */

static void *mf_alloc(SIZE_T bytes) { return HeapAlloc(GetProcessHeap(), 0, bytes ? bytes : 1); }
static void *mf_calloc(SIZE_T bytes) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1); }
static void mf_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
/* A larger block for an array of `count` elements of `size` bytes, or NULL (the old block is kept) when that is too much. */
static void *mf_realloc_array(void *old, SIZE_T count, SIZE_T size) {
  if (size && count > (SIZE_T)-1 / size) return NULL;
  const SIZE_T bytes = count && size ? count * size : 1;
  return old ? HeapReAlloc(GetProcessHeap(), 0, old, bytes) : HeapAlloc(GetProcessHeap(), 0, bytes);
}
static BOOL guid_equal(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof(GUID)) == 0; }
static SIZE_T wide_length(const WCHAR *s) { SIZE_T n = 0; while (s[n]) ++n; return n; }
static WCHAR wide_lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? (WCHAR)(c + 32) : c; }
static BOOL wide_equal_nocase(const WCHAR *a, const WCHAR *b) {
  for (; *a && *b; ++a, ++b)
    if (wide_lower(*a) != wide_lower(*b)) return FALSE;
  return *a == *b;
}

static HINSTANCE g_module;

/* The methods of IMFAttributes in the virtual table of an interface that derives from it (IMFMediaType, IMFSample ...): the one implementation in attributes.inc,
 * cast to the method's type in that interface (they differ in the type of `this` alone). Every such interface pointer is a Face. */
#define ATTR_METHOD(I, m) (__typeof__(((I##Vtbl *)0)->m))(void (*)(void))attr_##m
#define ATTR_METHODS(I) \
  ATTR_METHOD(I, GetItem), ATTR_METHOD(I, GetItemType), ATTR_METHOD(I, CompareItem), ATTR_METHOD(I, Compare), ATTR_METHOD(I, GetUINT32), ATTR_METHOD(I, GetUINT64), \
  ATTR_METHOD(I, GetDouble), ATTR_METHOD(I, GetGUID), ATTR_METHOD(I, GetStringLength), ATTR_METHOD(I, GetString), ATTR_METHOD(I, GetAllocatedString), \
  ATTR_METHOD(I, GetBlobSize), ATTR_METHOD(I, GetBlob), ATTR_METHOD(I, GetAllocatedBlob), ATTR_METHOD(I, GetUnknown), ATTR_METHOD(I, SetItem), \
  ATTR_METHOD(I, DeleteItem), ATTR_METHOD(I, DeleteAllItems), ATTR_METHOD(I, SetUINT32), ATTR_METHOD(I, SetUINT64), ATTR_METHOD(I, SetDouble), \
  ATTR_METHOD(I, SetGUID), ATTR_METHOD(I, SetString), ATTR_METHOD(I, SetBlob), ATTR_METHOD(I, SetUnknown), ATTR_METHOD(I, LockStore), ATTR_METHOD(I, UnlockStore), \
  ATTR_METHOD(I, GetCount), ATTR_METHOD(I, GetItemByIndex), ATTR_METHOD(I, CopyAllItems)

/* What the areas use of each other. */
static HRESULT platform_lock(void);
static void platform_unlock(void);
static BOOL platform_running(void);
static void queues_start(void);
static void queues_stop(void);
static HRESULT invoke_callback(IMFAsyncResult *result);
static HRESULT queue_put(DWORD queue, LONG priority, IMFAsyncResult *result);
EXPORT HRESULT WINAPI MFCreateAttributes(IMFAttributes **attributes, UINT32 size);
EXPORT HRESULT WINAPI MFCreateMediaType(IMFMediaType **type);
EXPORT HRESULT WINAPI MFCreateMemoryBuffer(DWORD max_length, IMFMediaBuffer **buffer);
EXPORT HRESULT WINAPI MFCreate2DMediaBuffer(DWORD width, DWORD height, DWORD fourcc, BOOL bottom_up, IMFMediaBuffer **buffer);
EXPORT HRESULT WINAPI MFCreateDXGISurfaceBuffer(REFIID riid, IUnknown *surface, UINT subresource, BOOL bottom_up, IMFMediaBuffer **buffer);
EXPORT HRESULT WINAPI MFCreateAsyncResult(IUnknown *object, IMFAsyncCallback *callback, IUnknown *state, IMFAsyncResult **result);
EXPORT HRESULT WINAPI MFCreateMediaEvent(MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value, IMFMediaEvent **event);
EXPORT HRESULT WINAPI MFCreateTrackedSample(IMFTrackedSample **sample);
EXPORT HRESULT WINAPI MFCreateDXGIDeviceManager(UINT *token, IMFDXGIDeviceManager **manager);
EXPORT HRESULT WINAPI MFGetAttributesAsBlobSize(IMFAttributes *attributes, UINT32 *size);
EXPORT HRESULT WINAPI MFGetAttributesAsBlob(IMFAttributes *attributes, UINT8 *buffer, UINT size);
EXPORT HRESULT WINAPI MFInitAttributesFromBlob(IMFAttributes *attributes, const UINT8 *buffer, UINT size);
EXPORT LONGLONG WINAPI MFGetSystemTime(void);
static BOOL plugin_disabled(DWORD type, const CLSID *clsid);

#include "blob.inc"
#include "attributes.inc"
#include "mediatype.inc"
#include "buffer.inc"
#include "event.inc"
#include "sample.inc"
#include "queue.inc"
#include "dxgi.inc"
#include "transform.inc"
#include "bytestream.inc"
#include "descriptor.inc"
#include "clock.inc"
#include "plugin.inc"
#include "resolver.inc"
#include "misc.inc"
#include "unimplemented.inc"

/* ---- The platform's lifetime ----
 * One count, as Windows keeps it: MFStartup and MFLockPlatform add to it, MFShutdown and MFUnlockPlatform take from it, and an asynchronous result holds one
 * for as long as it lives. The work queues run while it is above zero; when it reaches zero they stop, and the functions that need them answer MF_E_SHUTDOWN
 * until it is raised again. */
static CRITICAL_SECTION g_platform_cs;
static LONG g_platform_locks;      /* (under g_platform_cs) */

static HRESULT platform_lock(void) {
  EnterCriticalSection(&g_platform_cs);
  if (++g_platform_locks == 1) queues_start();
  LeaveCriticalSection(&g_platform_cs);
  return S_OK;
}
static void platform_unlock(void) {
  BOOL stop = FALSE;
  EnterCriticalSection(&g_platform_cs);
  if (g_platform_locks > 0 && --g_platform_locks == 0) stop = TRUE;
  LeaveCriticalSection(&g_platform_cs);
  /* (outside the lock: stopping waits for the queues' threads, and one of them may be asking for the count) */
  if (stop) queues_stop();
}
static BOOL platform_running(void) {
  EnterCriticalSection(&g_platform_cs);
  const BOOL running = g_platform_locks > 0;
  LeaveCriticalSection(&g_platform_cs);
  return running;
}

/* MF_VERSION is MF_SDK_VERSION << 16 | MF_API_VERSION: 0x0001 (Windows Vista) or 0x0002 (Windows 7 and later) over 0x0070. The flags (MFSTARTUP_NOSOCKET,
 * MFSTARTUP_LITE, MFSTARTUP_FULL) choose whether the sockets library is started: nothing here uses it, so they change nothing. */
EXPORT HRESULT WINAPI MFStartup(ULONG version, DWORD flags) {
  (void)flags;
  if (version != MAKELONG(MF_API_VERSION, 0x0001) && version != MAKELONG(MF_API_VERSION, 0x0002)) return MF_E_BAD_STARTUP_VERSION;
  return platform_lock();
}
/* A shutdown with nothing started does nothing. */
EXPORT HRESULT WINAPI MFShutdown(void) {
  platform_unlock();
  return S_OK;
}
EXPORT HRESULT WINAPI MFLockPlatform(void) { return platform_lock(); }
EXPORT HRESULT WINAPI MFUnlockPlatform(void) {
  platform_unlock();
  return S_OK;
}

/* The system time of Media Foundation: 100 ns units of the performance counter. */
EXPORT LONGLONG WINAPI MFGetSystemTime(void) {
  LARGE_INTEGER counter, frequency;
  if (!QueryPerformanceCounter(&counter) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) return (LONGLONG)GetTickCount64() * 10000;
  const ULONGLONG c = (ULONGLONG)counter.QuadPart, f = (ULONGLONG)frequency.QuadPart;
  return (LONGLONG)((c / f) * 10000000ull + (c % f) * 10000000ull / f);      /* (split so that it cannot overflow) */
}

/* The platform's heap is the process's. The allocation type, file and line are for Windows' leak tracing. */
EXPORT void *WINAPI MFHeapAlloc(size_t size, ULONG flags, char *file, int line, EAllocationType type) {
  (void)file; (void)line; (void)type;
  return HeapAlloc(GetProcessHeap(), flags, size);
}
EXPORT void WINAPI MFHeapFree(void *p) {
  if (p) HeapFree(GetProcessHeap(), 0, p);
}

/* (a * b + c) / d with a 128-bit product, rounding towards zero; the largest or smallest 64-bit number when the quotient does not fit or d is zero. */
EXPORT LONGLONG WINAPI MFllMulDiv(LONGLONG a, LONGLONG b, LONGLONG d, LONGLONG c) {
  const BOOL negative = (a < 0) ^ (b < 0) ^ (d < 0);
  const LONGLONG overflow = negative ? (LONGLONG)0x8000000000000000ull : 0x7fffffffffffffffll;
  const ULONGLONG ua = a < 0 ? 0 - (ULONGLONG)a : (ULONGLONG)a, ub = b < 0 ? 0 - (ULONGLONG)b : (ULONGLONG)b, ud = d < 0 ? 0 - (ULONGLONG)d : (ULONGLONG)d;
  if (!ud) return overflow;
  /* The product, as high:low, from the four 32-bit partial products. */
  const ULONGLONG a0 = (DWORD)ua, a1 = ua >> 32, b0 = (DWORD)ub, b1 = ub >> 32;
  const ULONGLONG p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
  const ULONGLONG middle = (p00 >> 32) + (DWORD)p01 + (DWORD)p10;
  ULONGLONG low = (middle << 32) | (DWORD)p00, high = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
  /* The addend has the sign of the quotient's magnitude it is added to: a negative one takes from it. */
  const ULONGLONG uc = c < 0 ? 0 - (ULONGLONG)c : (ULONGLONG)c;
  if ((c < 0) == negative) {
    const ULONGLONG sum = low + uc;
    high += sum < low;
    low = sum;
  } else if (high || low >= uc) {
    high -= low < uc;
    low -= uc;
  } else {
    return 0;      /* (the addend outweighs the product: the quotient's magnitude is under one) */
  }
  if (high >= ud) return overflow;
  /* 128 by 64 bits, a bit at a time (the remainder stays below the divisor, so one extra bit is all that can carry out). */
  ULONGLONG remainder = high, quotient = 0;
  for (int bit = 63; bit >= 0; --bit) {
    const ULONGLONG carry = remainder >> 63;
    remainder = (remainder << 1) | ((low >> bit) & 1);
    if (carry || remainder >= ud) { remainder -= ud; quotient |= 1ull << bit; }
  }
  if (quotient > (negative ? 0x8000000000000000ull : 0x7fffffffffffffffull)) return overflow;
  return negative ? (LONGLONG)(0 - quotient) : (LONGLONG)quotient;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = instance;
    InitializeCriticalSection(&g_platform_cs);
    attributes_module_init();
    queues_module_init();
    dxgi_module_init();
    transforms_module_init();
    plugins_module_init();
    handlers_module_init();
    io_module_init();
  }
  return TRUE;
}
