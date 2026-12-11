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

/* mf.dll for TheoryCraftOS: the pipeline of Media Foundation - what a program builds a playback or capture graph from, over the objects of mfplat.dll
 * (attributes, media types, samples, events and their queues, the work queues, the registry of transforms), which this library imports.
 *
 * What is here (one .inc file an area):
 *  - shared.inc: what the areas share - the attribute methods of an object that keeps its attributes in a store of mfplat.dll, and the activation object
 *    (IMFActivate) the sample grabber and the capture devices hand out;
 *  - topology.inc: MFCreateTopology (IMFTopology) and MFCreateTopologyNode (IMFTopologyNode: the four kinds of node, their links and preferred types),
 *    MFGetTopoNodeCurrentType;
 *  - loader.inc: MFCreateTopoLoader (IMFTopoLoader): a partial topology becomes a full one - every link gets a media type both ends agree on, and where
 *    they do not agree, a converter or a decoder from the registry of transforms is put between them;
 *  - clock.inc: MFCreatePresentationClock (IMFPresentationClock, IMFRateControl, IMFTimer, IMFShutdown, IMFGetService): the clock of a presentation over a
 *    time source, its state sinks and its timers;
 *  - copier.inc: MFCreateSampleCopierMFT, the transform that copies each sample into a new one;
 *  - grabber.inc: MFCreateSampleGrabberSinkActivate: the media sink that hands every sample to the program's callback;
 *  - services.inc: MFGetService, MFShutdownObject, MFRequireProtectedEnvironment, MFCreateSimpleTypeHandler, MFCreateStandardQualityManager,
 *    MFCreateSequencerSegmentOffset;
 *  - the capture devices (this file): there are none - MFEnumDeviceSources gives an empty list, and a source for a device that is named does not exist;
 *  - unimplemented.inc: the documented functions that are not here, each failing with E_NOTIMPL and its out-parameters cleared.
 * MFCreateSourceResolver, MFGetSupportedMimeTypes and MFGetSupportedSchemes are forwarders to mfplat.dll (mf.def), as on Windows.
 *
 * What is not here: the media session (MFCreateMediaSession, MFCreatePMPMediaSession), the sequencer source, the audio and video renderers, ASF (content
 * information, profiles, the splitter, multiplexer, indexer and sinks), the media sinks for files (MP3, MPEG-4, 3GP, AC-3, ADTS, the fragmented MPEG-4 and
 * multiplexing sinks), transcoding (profiles, topologies, the sink activation object, the Windows Media encoders), the aggregate source, the network
 * and protected-path objects (the scheme plug-ins, credential cache, proxy locator, PMP server, the system and local identifiers, signed libraries, the
 * remote desktop plug-in). The topology, its loader and the clock are what a session is built from: the loader keeps the identifier of the topology it
 * resolves and takes the previous full topology to reuse its transforms, and the clock keeps the order of its sinks' notifications.
 *
 * Built freestanding over kernel32.dll, ntdll.dll, mfplat.dll and ole32.dll (the task allocator, PROPVARIANTs, CoCreateInstance for the transform a node
 * names by its class). */
#define COBJMACROS
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mmreg.h>
#include <d3d9.h>
#include <dxva2api.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <evr.h>
#include <cguid.h>

/* (cguid.h only declares it; the C runtime's uuid library, which defines it, is not linked) */
static const GUID kGuidNull;
#undef GUID_NULL
#define GUID_NULL kGuidNull

/* ---- What this mingw-w64's headers do not declare (the values are Windows') ---- */
DEFINE_GUID(MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET, 0x62e3d776, 0x8100, 0x4e03, 0xa6, 0xe8, 0xbd, 0x38, 0x57, 0xac, 0x9c, 0x47);
DEFINE_GUID(MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, 0x6248c36d, 0x5d0b, 0x4f40, 0xa0, 0xbb, 0xb0, 0xb3, 0x05, 0xf7, 0x76, 0x98);
DEFINE_GUID(MF_TOPOLOGY_DXVA_MODE, 0x1e8d34f6, 0xf5ab, 0x4e23, 0xbb, 0x88, 0x87, 0x4a, 0xa3, 0xa1, 0xa7, 0x4d);
DEFINE_GUID(MF_TOPOLOGY_HARDWARE_MODE, 0xd2d362fd, 0x4e4f, 0x4191, 0xa5, 0x79, 0xc6, 0x18, 0xb6, 0x67, 0x06, 0xaf);
DEFINE_GUID(MF_QUALITY_NOTIFY_PROCESSING_LATENCY, 0xf6b44af8, 0x604d, 0x46fe, 0xa9, 0x5d, 0x45, 0x47, 0x9b, 0x10, 0xc9, 0xbc);
DEFINE_GUID(MF_QUALITY_NOTIFY_SAMPLE_LAG, 0x30d15206, 0xed2a, 0x4760, 0xbe, 0x17, 0xeb, 0x4a, 0x9f, 0x12, 0x29, 0x5c);
/* (MFTOPOLOGY_DXVA_MODE and MFTOPOLOGY_HARDWARE_MODE) */
enum { kDxvaDefault = 0, kDxvaNone = 1, kDxvaFull = 2 };
enum { kHardwareSoftwareOnly = 0, kHardwareUse = 1, kHardwareOnly = 2 };

/* IMFSampleGrabberSinkCallback2: the callback of the sample grabber that also gets the sample's attributes. */
DEFINE_GUID(IID_IMFSampleGrabberSinkCallback2, 0xca86aa50, 0xc46e, 0x429e, 0xab, 0x27, 0x16, 0xd6, 0xac, 0x68, 0x44, 0xcb);
typedef struct IMFSampleGrabberSinkCallback2 IMFSampleGrabberSinkCallback2;
typedef struct IMFSampleGrabberSinkCallback2Vtbl {
  HRESULT (WINAPI *QueryInterface)(IMFSampleGrabberSinkCallback2 *, REFIID, void **);
  ULONG (WINAPI *AddRef)(IMFSampleGrabberSinkCallback2 *);
  ULONG (WINAPI *Release)(IMFSampleGrabberSinkCallback2 *);
  HRESULT (WINAPI *OnClockStart)(IMFSampleGrabberSinkCallback2 *, MFTIME, LONGLONG);
  HRESULT (WINAPI *OnClockStop)(IMFSampleGrabberSinkCallback2 *, MFTIME);
  HRESULT (WINAPI *OnClockPause)(IMFSampleGrabberSinkCallback2 *, MFTIME);
  HRESULT (WINAPI *OnClockRestart)(IMFSampleGrabberSinkCallback2 *, MFTIME);
  HRESULT (WINAPI *OnClockSetRate)(IMFSampleGrabberSinkCallback2 *, MFTIME, float);
  HRESULT (WINAPI *OnSetPresentationClock)(IMFSampleGrabberSinkCallback2 *, IMFPresentationClock *);
  HRESULT (WINAPI *OnProcessSample)(IMFSampleGrabberSinkCallback2 *, REFGUID, DWORD, LONGLONG, LONGLONG, const BYTE *, DWORD);
  HRESULT (WINAPI *OnShutdown)(IMFSampleGrabberSinkCallback2 *);
  HRESULT (WINAPI *OnProcessSampleEx)(IMFSampleGrabberSinkCallback2 *, REFGUID, DWORD, LONGLONG, LONGLONG, const BYTE *, DWORD, IMFAttributes *);
} IMFSampleGrabberSinkCallback2Vtbl;
struct IMFSampleGrabberSinkCallback2 { const IMFSampleGrabberSinkCallback2Vtbl *lpVtbl; };

/* IMFQualityAdvise: what a component of the pipeline that can trade quality for speed (a decoder that can skip frames) answers to. */
DEFINE_GUID(IID_IMFQualityAdvise, 0xec15e2e9, 0xe36b, 0x4f7c, 0x87, 0x58, 0x77, 0xd4, 0x52, 0xef, 0x4c, 0xe7);
typedef struct IMFQualityAdvise IMFQualityAdvise;
typedef struct IMFQualityAdviseVtbl {
  HRESULT (WINAPI *QueryInterface)(IMFQualityAdvise *, REFIID, void **);
  ULONG (WINAPI *AddRef)(IMFQualityAdvise *);
  ULONG (WINAPI *Release)(IMFQualityAdvise *);
  HRESULT (WINAPI *SetDropMode)(IMFQualityAdvise *, MF_QUALITY_DROP_MODE);
  HRESULT (WINAPI *SetQualityLevel)(IMFQualityAdvise *, MF_QUALITY_LEVEL);
  HRESULT (WINAPI *GetDropMode)(IMFQualityAdvise *, MF_QUALITY_DROP_MODE *);
  HRESULT (WINAPI *GetQualityLevel)(IMFQualityAdvise *, MF_QUALITY_LEVEL *);
  HRESULT (WINAPI *DropTime)(IMFQualityAdvise *, LONGLONG);
} IMFQualityAdviseVtbl;
struct IMFQualityAdvise { const IMFQualityAdviseVtbl *lpVtbl; };

/* IMFQualityManager (the headers only name it). */
DEFINE_GUID(IID_IMFQualityManager, 0x8d009d86, 0x5b9f, 0x4115, 0xb1, 0xfc, 0x9f, 0x80, 0xd5, 0x2a, 0xb8, 0xab);
typedef struct IMFQualityManagerVtbl {
  HRESULT (WINAPI *QueryInterface)(IMFQualityManager *, REFIID, void **);
  ULONG (WINAPI *AddRef)(IMFQualityManager *);
  ULONG (WINAPI *Release)(IMFQualityManager *);
  HRESULT (WINAPI *NotifyTopology)(IMFQualityManager *, IMFTopology *);
  HRESULT (WINAPI *NotifyPresentationClock)(IMFQualityManager *, IMFPresentationClock *);
  HRESULT (WINAPI *NotifyProcessInput)(IMFQualityManager *, IMFTopologyNode *, LONG, IMFSample *);
  HRESULT (WINAPI *NotifyProcessOutput)(IMFQualityManager *, IMFTopologyNode *, LONG, IMFSample *);
  HRESULT (WINAPI *NotifyQualityEvent)(IMFQualityManager *, IUnknown *, IMFMediaEvent *);
  HRESULT (WINAPI *Shutdown)(IMFQualityManager *);
} IMFQualityManagerVtbl;
struct IMFQualityManager { const IMFQualityManagerVtbl *lpVtbl; };

HRESULT WINAPI MFCreateCollection(IMFCollection **collection);
#ifndef PRESENTATION_CURRENT_POSITION
#define PRESENTATION_CURRENT_POSITION 0x7fffffffffffffffll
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

static void *mf_calloc(SIZE_T bytes) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1); }
static void mf_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
/* A larger block for an array of `count` elements of `size` bytes, or NULL (the old block is kept) when that is too much. */
static void *mf_realloc_array(void *old, SIZE_T count, SIZE_T size) {
  if (size && count > (SIZE_T)-1 / size) return NULL;
  const SIZE_T bytes = count && size ? count * size : 1;
  return old ? HeapReAlloc(GetProcessHeap(), 0, old, bytes) : HeapAlloc(GetProcessHeap(), 0, bytes);
}
static BOOL guid_equal(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof(GUID)) == 0; }
#define CLEAR_OUT(p) do { if (p) *(p) = NULL; } while (0)
/* The object an interface pointer is a member of. */
#define OBJECT_OF(Type, member, pointer) ((Type *)((char *)(pointer) - offsetof(Type, member)))
/* Puts `value` (with a reference of its own) where `*slot` was. */
static void set_unknown(void *slot_pointer, void *value) {
  IUnknown **slot = slot_pointer, *old = *slot;
  if (value) IUnknown_AddRef((IUnknown *)value);
  *slot = value;
  if (old) IUnknown_Release(old);
}

EXPORT HRESULT WINAPI MFGetService(IUnknown *object, REFGUID service, REFIID riid, void **out);

#include "shared.inc"
#include "topology.inc"
#include "loader.inc"
#include "clock.inc"
#include "copier.inc"
#include "grabber.inc"
#include "services.inc"
#include "unimplemented.inc"

/* ---- The capture devices: none ----
 * The attributes name the kind of device (MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE: audio or video capture) and, for one device, which: a video device by its
 * symbolic link, an audio device by its endpoint identifier. No capture device exists here, so the enumeration is empty and no link or identifier names
 * a device: the source of one fails as Windows fails for a device that is not there (the file of the link is not found; the endpoint is not found). */
static HRESULT device_kind(IMFAttributes *attributes, BOOL *video) {
  GUID kind;
  HRESULT hr;
  if (!attributes) return E_INVALIDARG;
  if (FAILED(hr = IMFAttributes_GetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &kind))) return hr;
  if (guid_equal(&kind, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) *video = TRUE;
  else if (guid_equal(&kind, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID)) *video = FALSE;
  else return E_INVALIDARG;
  return S_OK;
}
/* The list is NULL and the count 0, which CoTaskMemFree(list) accepts. */
EXPORT HRESULT WINAPI MFEnumDeviceSources(IMFAttributes *attributes, IMFActivate ***sources, UINT32 *count) {
  BOOL video;
  if (!sources || !count) return E_INVALIDARG;
  *sources = NULL;
  *count = 0;
  return device_kind(attributes, &video);
}
static HRESULT device_source_create(IMFAttributes *attributes) {
  BOOL video;
  UINT32 length;
  HRESULT hr;
  if (FAILED(hr = device_kind(attributes, &video))) return hr;
  if (FAILED(hr = IMFAttributes_GetStringLength(attributes, video ? &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK
                                                                    : &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_ENDPOINT_ID, &length))) return hr;
  return video ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
EXPORT HRESULT WINAPI MFCreateDeviceSource(IMFAttributes *attributes, IMFMediaSource **source) {
  if (!source) return E_POINTER;
  *source = NULL;
  return device_source_create(attributes);
}
/* The activation object of a capture device: it carries a copy of the attributes, and makes the source when it is activated. */
static HRESULT device_activate_make(Activate *activate, IUnknown **object) {
  *object = NULL;
  return device_source_create(activate->attributes);
}
static void device_activate_shutdown(IUnknown *object) {
  IMFMediaSource *source;
  if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source))) {
    IMFMediaSource_Shutdown(source);
    IMFMediaSource_Release(source);
  }
}
static const ActivateKind device_activate_kind = {device_activate_make, device_activate_shutdown, NULL};
EXPORT HRESULT WINAPI MFCreateDeviceSourceActivate(IMFAttributes *attributes, IMFActivate **activate) {
  BOOL video;
  HRESULT hr;
  if (!activate) return E_POINTER;
  *activate = NULL;
  if (FAILED(hr = device_kind(attributes, &video))) return hr;
  if (FAILED(hr = activate_create(&device_activate_kind, NULL, activate))) return hr;
  if (FAILED(hr = IMFAttributes_CopyAllItems(attributes, (IMFAttributes *)*activate))) {
    IMFActivate_Release(*activate);
    *activate = NULL;
  }
  return hr;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) InitializeCriticalSection(&g_links_cs);
  return TRUE;
}
