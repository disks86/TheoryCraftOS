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

/* mfreadwrite.dll for TheoryCraftOS: the source reader and the sink writer of Media Foundation - the two objects with which a program reads the samples
 * of a media source, or writes samples to a media sink, without a media session.
 *
 * What is here (one .inc file an area):
 *  - transforms.inc: the chain of transforms (IMFTransform) between a stream and its reader or writer - finding one with MFTEnumEx, agreeing on its
 *    media types, and the ProcessInput / ProcessOutput loop with its stream changes and drains, for synchronous and for asynchronous transforms;
 *  - reader.inc: IMFSourceReader / IMFSourceReaderEx over any IMFMediaSource, driven by the source's events; synchronous and asynchronous
 *    (IMFSourceReaderCallback) reading; MFCreateSourceReaderFromURL / FromByteStream (through the source resolver of mfplat.dll) / FromMediaSource;
 *  - writer.inc: IMFSinkWriter / IMFSinkWriterEx over any IMFMediaSink, driven by the stream sinks' events and a presentation clock of this library;
 *    MFCreateSinkWriterFromMediaSink, and MFCreateSinkWriterFromURL for the containers the system has a sink for: WAVE (mfsrcsnk.dll);
 *  - this file: what they share, the presentation clock, and the class CLSID_MFReadWriteClassFactory (IMFReadWriteClassFactory; DllGetClassObject, which
 *    ole32.dll finds this library for).
 *
 * What is not here: IMFSinkWriterEncoderConfig (changing an encoder's output while it runs), and sinks for the other containers of
 * MFCreateSinkWriterFromURL (MPEG-4, ASF, MP3, AVI ...): the system has none, so the writer cannot be made (MF_E_NOT_FOUND).
 *
 * Built freestanding over kernel32.dll, ntdll.dll, ole32.dll (PROPVARIANTs, the task allocator) and mfplat.dll. */
#define COBJMACROS
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <mfreadwrite.h>
#include <cguid.h>

/* (cguid.h only declares it; the C runtime's uuid library, which defines it, is not linked) */
static const GUID kGuidNull;
#undef GUID_NULL
#define GUID_NULL kGuidNull

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */
#include "../tcos_memory.h"      /* (memcpy, memmove, memset: the DLL imports no C library) */

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *p = a, *q = b;
  for (; n; --n, ++p, ++q)
    if (*p != *q) return *p < *q ? -1 : 1;
  return 0;
}

#ifndef PRESENTATION_CURRENT_POSITION
#define PRESENTATION_CURRENT_POSITION 0x7fffffffffffffffll
#endif

/* ---- Small helpers shared by every area ---- */

static void *mf_calloc(SIZE_T bytes) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1); }
static void mf_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
/* A larger block for an array of `count` elements of `size` bytes, or NULL (the old block is kept) when that is too much. */
static void *mf_realloc_array(void *old, SIZE_T count, SIZE_T size) {
  if (size && count > (SIZE_T)-1 / size) return NULL;
  const SIZE_T bytes = count && size ? count * size : 1;
  return old ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, old, bytes) : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}
static BOOL guid_equal(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof(GUID)) == 0; }
static WCHAR wide_lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? (WCHAR)(c + 32) : c; }
static BOOL wide_equal_nocase(const WCHAR *a, const WCHAR *b) {
  for (; *a && *b; ++a, ++b)
    if (wide_lower(*a) != wide_lower(*b)) return FALSE;
  return *a == *b;
}

static LONG g_objects;      /* the objects of this library that are alive (DllCanUnloadNow) */

/* MFGetService (which is mf.dll's): the object's IMFGetService. */
static HRESULT get_service(IUnknown *object, REFGUID service, REFIID riid, void **out) {
  IMFGetService *provider = NULL;
  HRESULT hr;
  *out = NULL;
  if (FAILED(hr = IUnknown_QueryInterface(object, &IID_IMFGetService, (void **)&provider))) return hr;
  hr = IMFGetService_GetService(provider, service, riid, out);
  IMFGetService_Release(provider);
  return hr;
}
/* An object by a service or, for GUID_NULL, by its interfaces alone. */
static HRESULT object_service(IUnknown *object, REFGUID service, REFIID riid, void **out) {
  if (guid_equal(service, &GUID_NULL)) return IUnknown_QueryInterface(object, riid, out);
  return get_service(object, service, riid, out);
}

/* A media type with the attributes of another: what is handed out is never the type something else holds. */
static HRESULT type_clone(IMFMediaType *source, IMFMediaType **copy) {
  HRESULT hr;
  *copy = NULL;
  if (FAILED(hr = MFCreateMediaType(copy))) return hr;
  if (FAILED(hr = IMFMediaType_CopyAllItems(source, (IMFAttributes *)*copy))) {
    IMFMediaType_Release(*copy);
    *copy = NULL;
  }
  return hr;
}
static BOOL type_major(IMFMediaType *type, GUID *major) { return SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, major)); }
static BOOL type_subtype(IMFMediaType *type, GUID *subtype) { return SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, subtype)); }
/* Whether everything `wanted` says is true of `candidate` (a partial type matches every type that completes it). */
static BOOL type_within(IMFMediaType *wanted, IMFMediaType *candidate) {
  BOOL match = FALSE;
  return SUCCEEDED(IMFMediaType_Compare(wanted, (IMFAttributes *)candidate, MF_ATTRIBUTES_MATCH_OUR_ITEMS, &match)) && match;
}
/* Whether two types name the same format: the same major type and subtype, and no attribute both have with different values. */
static BOOL types_agree(IMFMediaType *a, IMFMediaType *b) {
  GUID major_a, major_b, sub_a, sub_b;
  BOOL match = FALSE;
  if (!type_major(a, &major_a) || !type_major(b, &major_b) || !guid_equal(&major_a, &major_b)) return FALSE;
  if (!type_subtype(a, &sub_a) || !type_subtype(b, &sub_b) || !guid_equal(&sub_a, &sub_b)) return FALSE;
  return SUCCEEDED(IMFMediaType_Compare(a, (IMFAttributes *)b, MF_ATTRIBUTES_MATCH_INTERSECTION, &match)) && match;
}
static UINT32 attribute_u32(IMFAttributes *attributes, const GUID *key, UINT32 fallback) {
  UINT32 value = fallback;
  if (!attributes || FAILED(IMFAttributes_GetUINT32(attributes, key, &value))) return fallback;
  return value;
}

/* ---- A callback that waits: for the one asynchronous call of a sink (BeginFinalize) made by a synchronous method ---- */

typedef struct Waiter {
  IMFAsyncCallback IMFAsyncCallback_iface;
  LONG ref;
  HANDLE done;
  IMFAsyncResult *result;      /* (written once, before `done` is set) */
} Waiter;
static HRESULT WINAPI waiter_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI waiter_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Waiter, IMFAsyncCallback_iface)->ref); }
static ULONG WINAPI waiter_Release(IMFAsyncCallback *iface) {
  Waiter *me = CONTAINING_RECORD(iface, Waiter, IMFAsyncCallback_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->result) IMFAsyncResult_Release(me->result);
    CloseHandle(me->done);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* (on the multithreaded queue: the thread that waits may be the standard queue's own) */
static HRESULT WINAPI waiter_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) {
  if (!flags || !queue) return E_POINTER;
  *flags = 0;
  *queue = MFASYNC_CALLBACK_QUEUE_MULTITHREADED;
  return S_OK;
}
static HRESULT WINAPI waiter_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Waiter *me = CONTAINING_RECORD(iface, Waiter, IMFAsyncCallback_iface);
  if (result && !InterlockedCompareExchangePointer((void **)&me->result, result, NULL)) {
    IMFAsyncResult_AddRef(result);
    SetEvent(me->done);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl waiter_vtbl = {waiter_QueryInterface, waiter_AddRef, waiter_Release, waiter_GetParameters, waiter_Invoke};
static Waiter *waiter_new(void) {
  Waiter *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  if (!(me->done = CreateEventW(NULL, TRUE, FALSE, NULL))) {
    mf_free(me);
    return NULL;
  }
  me->IMFAsyncCallback_iface.lpVtbl = (IMFAsyncCallbackVtbl *)&waiter_vtbl;
  me->ref = 1;
  return me;
}
/* The end of a wait: the result (which holds the waiter as its callback) is let go of, or neither would be freed. */
static void waiter_finish(Waiter *me) {
  IMFAsyncResult *result = InterlockedExchangePointer((void **)&me->result, NULL);
  if (result) IMFAsyncResult_Release(result);
  waiter_Release(&me->IMFAsyncCallback_iface);
}

#include "transforms.inc"
#include "clock.inc"
#include "reader.inc"
#include "writer.inc"

/* ---- IMFReadWriteClassFactory: readers and writers by class ---- */

static HRESULT WINAPI rwfactory_QueryInterface(IMFReadWriteClassFactory *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFReadWriteClassFactory) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
/* (the one factory is a part of the library) */
static ULONG WINAPI rwfactory_AddRef(IMFReadWriteClassFactory *iface) { return 2; }
static ULONG WINAPI rwfactory_Release(IMFReadWriteClassFactory *iface) { return 1; }
/* A reader of a URL, or a writer to one. */
static HRESULT WINAPI rwfactory_CreateInstanceFromURL(IMFReadWriteClassFactory *iface, REFCLSID clsid, const WCHAR *url, IMFAttributes *attributes, REFIID riid, void **out) {
  IUnknown *object = NULL;
  HRESULT hr;
  if (!out) return E_POINTER;
  *out = NULL;
  if (!clsid || !riid) return E_INVALIDARG;
  if (guid_equal(clsid, &CLSID_MFSourceReader)) hr = MFCreateSourceReaderFromURL(url, attributes, (IMFSourceReader **)&object);
  else if (guid_equal(clsid, &CLSID_MFSinkWriter)) hr = MFCreateSinkWriterFromURL(url, NULL, attributes, (IMFSinkWriter **)&object);
  else return CLASS_E_CLASSNOTAVAILABLE;
  if (FAILED(hr)) return hr;
  hr = IUnknown_QueryInterface(object, riid, out);
  IUnknown_Release(object);
  return hr;
}
/* A reader of a byte stream or of a media source; a writer to a byte stream (whose container the attributes name) or to a media sink. */
static HRESULT WINAPI rwfactory_CreateInstanceFromObject(IMFReadWriteClassFactory *iface, REFCLSID clsid, IUnknown *source, IMFAttributes *attributes, REFIID riid,
                                                         void **out) {
  IUnknown *object = NULL, *as = NULL;
  HRESULT hr = E_INVALIDARG;
  if (!out) return E_POINTER;
  *out = NULL;
  if (!clsid || !riid || !source) return E_INVALIDARG;
  if (guid_equal(clsid, &CLSID_MFSourceReader)) {
    if (SUCCEEDED(IUnknown_QueryInterface(source, &IID_IMFByteStream, (void **)&as))) hr = MFCreateSourceReaderFromByteStream((IMFByteStream *)as, attributes, (IMFSourceReader **)&object);
    else if (SUCCEEDED(IUnknown_QueryInterface(source, &IID_IMFMediaSource, (void **)&as))) hr = MFCreateSourceReaderFromMediaSource((IMFMediaSource *)as, attributes, (IMFSourceReader **)&object);
  } else if (guid_equal(clsid, &CLSID_MFSinkWriter)) {
    if (SUCCEEDED(IUnknown_QueryInterface(source, &IID_IMFByteStream, (void **)&as))) hr = MFCreateSinkWriterFromURL(NULL, (IMFByteStream *)as, attributes, (IMFSinkWriter **)&object);
    else if (SUCCEEDED(IUnknown_QueryInterface(source, &IID_IMFMediaSink, (void **)&as))) hr = MFCreateSinkWriterFromMediaSink((IMFMediaSink *)as, attributes, (IMFSinkWriter **)&object);
  } else return CLASS_E_CLASSNOTAVAILABLE;
  if (as) IUnknown_Release(as);
  if (FAILED(hr)) return hr;
  hr = IUnknown_QueryInterface(object, riid, out);
  IUnknown_Release(object);
  return hr;
}
static const IMFReadWriteClassFactoryVtbl rwfactory_vtbl = {
  rwfactory_QueryInterface, rwfactory_AddRef, rwfactory_Release, rwfactory_CreateInstanceFromURL, rwfactory_CreateInstanceFromObject,
};
static IMFReadWriteClassFactory g_rwfactory = {(IMFReadWriteClassFactoryVtbl *)&rwfactory_vtbl};

static HRESULT WINAPI classfactory_QueryInterface(IClassFactory *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IClassFactory) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI classfactory_AddRef(IClassFactory *iface) { return 2; }
static ULONG WINAPI classfactory_Release(IClassFactory *iface) { return 1; }
static HRESULT WINAPI classfactory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (outer) return CLASS_E_NOAGGREGATION;
  return rwfactory_QueryInterface(&g_rwfactory, riid, out);
}
static HRESULT WINAPI classfactory_LockServer(IClassFactory *iface, BOOL lock) {
  if (lock) InterlockedIncrement(&g_objects);
  else InterlockedDecrement(&g_objects);
  return S_OK;
}
static const IClassFactoryVtbl classfactory_vtbl = {
  classfactory_QueryInterface, classfactory_AddRef, classfactory_Release, classfactory_CreateInstance, classfactory_LockServer,
};
static IClassFactory g_classfactory = {(IClassFactoryVtbl *)&classfactory_vtbl};

EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID *out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!clsid || !riid) return E_INVALIDARG;
  if (!guid_equal(clsid, &CLSID_MFReadWriteClassFactory)) return CLASS_E_CLASSNOTAVAILABLE;
  return classfactory_QueryInterface(&g_classfactory, riid, out);
}
EXPORT HRESULT WINAPI DllCanUnloadNow(void) { return g_objects ? S_FALSE : S_OK; }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}
