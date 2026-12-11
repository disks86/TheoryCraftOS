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

/* Media Foundation's pipeline (mf.dll) on the real kernel: topologies and their nodes (identifiers, links and their re-linking rules, preferred types,
 * cloning), the topology loader (direct links, converters and decoders registered by this program, the connect methods, optional nodes and branches,
 * locked nodes, source type enumeration, Direct3D managers, the failure codes), the presentation clock over a time source of this program (state
 * changes and their errors, the order of the sinks' notifications, rates, timers, the rate service, shutdown), the sample copier transform, the sample
 * grabber sink (its activation object, stream, type handler, events, clocked and unclocked delivery, markers, flushing), the simple type handler, the
 * standard quality manager, the small helpers, the capture devices (none), the forwarders to mfplat.dll and the functions that are not implemented.
 * Built for both widths; ends with exit code 42 if every check passed. tests/mf_qemu.sh builds and runs it.
 *   x86_64-w64-mingw32-gcc -O1 -o mftest.exe tests/windows/mftest.c -lmf -lmfplat -lmfuuid -lole32 -luuid */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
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

/* ---- What this mingw-w64's headers do not declare ---- */
DEFINE_GUID(MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET, 0x62e3d776, 0x8100, 0x4e03, 0xa6, 0xe8, 0xbd, 0x38, 0x57, 0xac, 0x9c, 0x47);
DEFINE_GUID(MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, 0x6248c36d, 0x5d0b, 0x4f40, 0xa0, 0xbb, 0xb0, 0xb3, 0x05, 0xf7, 0x76, 0x98);
DEFINE_GUID(MF_TOPOLOGY_DXVA_MODE, 0x1e8d34f6, 0xf5ab, 0x4e23, 0xbb, 0x88, 0x87, 0x4a, 0xa3, 0xa1, 0xa7, 0x4d);
DEFINE_GUID(MF_QUALITY_NOTIFY_SAMPLE_LAG, 0x30d15206, 0xed2a, 0x4760, 0xbe, 0x17, 0xeb, 0x4a, 0x9f, 0x12, 0x29, 0x5c);
DEFINE_GUID(IID_IMFSampleGrabberSinkCallback2, 0xca86aa50, 0xc46e, 0x429e, 0xab, 0x27, 0x16, 0xd6, 0xac, 0x68, 0x44, 0xcb);
DEFINE_GUID(IID_IMFQualityAdvise, 0xec15e2e9, 0xe36b, 0x4f7c, 0x87, 0x58, 0x77, 0xd4, 0x52, 0xef, 0x4c, 0xe7);
DEFINE_GUID(IID_IMFQualityManager, 0x8d009d86, 0x5b9f, 0x4115, 0xb1, 0xfc, 0x9f, 0x80, 0xd5, 0x2a, 0xb8, 0xab);
#ifndef PRESENTATION_CURRENT_POSITION
#define PRESENTATION_CURRENT_POSITION 0x7fffffffffffffffll
#endif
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
HRESULT WINAPI MFCreateSequencerSegmentOffset(MFSequencerElementId id, MFTIME offset, PROPVARIANT *value);
HRESULT WINAPI MFCreateDeviceSourceActivate(IMFAttributes *attributes, IMFActivate **activate);
HRESULT WINAPI MFGetSystemId(void **id);
HRESULT WINAPI MFGetLocalId(const BYTE *verifier, UINT32 size, LPWSTR *id);
HRESULT WINAPI MFCreateASFStreamSelector(IMFASFProfile *profile, void **selector);
HRESULT WINAPI MFCreateMuxSink(GUID subtype, IMFAttributes *attributes, IMFByteStream *stream, IMFMediaSink **sink);
HRESULT WINAPI MFCreateCredentialCache(void **cache);
HRESULT WINAPI MFCreateTranscodeTopologyFromByteStream(IMFMediaSource *source, IMFByteStream *stream, IMFTranscodeProfile *profile, IMFTopology **topology);
HRESULT WINAPI MFCreateFMPEG4MediaSink(IMFByteStream *stream, IMFMediaType *video, IMFMediaType *audio, IMFMediaSink **sink);
HRESULT WINAPI MFCreateAC3MediaSink(IMFByteStream *stream, IMFMediaType *audio, IMFMediaSink **sink);
HRESULT WINAPI MFCreateADTSMediaSink(IMFByteStream *stream, IMFMediaType *audio, IMFMediaSink **sink);
HRESULT WINAPI MFCreateASFStreamingMediaSink(IMFByteStream *stream, IMFMediaSink **sink);
HRESULT WINAPI MFCreateASFStreamingMediaSinkActivate(IMFActivate *stream_activate, IMFASFContentInfo *info, IMFActivate **activate);
HRESULT WINAPI MFCreateWMAEncoderActivate(IMFMediaType *type, IPropertyStore *properties, IMFActivate **activate);
HRESULT WINAPI MFCreateWMVEncoderActivate(IMFMediaType *type, IPropertyStore *properties, IMFActivate **activate);
HRESULT WINAPI MFCreateProtectedEnvironmentAccess(void **access);
HRESULT WINAPI MFLoadSignedLibrary(LPCWSTR name, void **library);
HRESULT WINAPI MFCreateEncryptedMediaExtensionsStoreActivate(void *host, IStream *stream, LPCWSTR class_id, IMFActivate **activate);

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "mftest: ok: %s\n" : "mftest: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}
/* A result that must be one value: says what it was when it is another. */
static void check_hr(HRESULT hr, HRESULT expected, const char *what) {
  if (hr != expected) printf("mftest:   (%s: got 0x%08lx, expected 0x%08lx)\n", what, (unsigned long)hr, (unsigned long)expected);
  check(hr == expected, what);
}
#define FOURCC4(a, b, c, d) ((DWORD)(a) | (DWORD)(b) << 8 | (DWORD)(c) << 16 | (DWORD)(d) << 24)
/* A compressed audio format and a compressed video format nobody but this program's decoders knows. */
static const GUID kCodedAudio = {FOURCC4('T', 'D', 'E', 'C'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kCodedVideo = {FOURCC4('T', 'V', 'I', 'D'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kOtherAudio = {FOURCC4('T', 'X', 'X', 'X'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kUserKey = {0x9a1b2c3d, 0x1111, 0x2222, {1, 2, 3, 4, 5, 6, 7, 8}};

static IMFMediaType *audio_type(const GUID *subtype, UINT32 rate) {
  IMFMediaType *type = NULL;
  MFCreateMediaType(&type);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, 2);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
  IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * 4);
  return type;
}
static IMFMediaType *video_type(const GUID *subtype, UINT32 width, UINT32 height) {
  IMFMediaType *type = NULL;
  MFCreateMediaType(&type);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype);
  IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)width << 32 | height);
  return type;
}
static BOOL same_type(IMFMediaType *a, IMFMediaType *b) {
  DWORD flags = 0;
  return a && b && IMFMediaType_IsEqual(a, b, &flags) == S_OK;
}
static UINT32 audio_rate(IMFMediaType *type) {
  UINT32 rate = 0;
  if (type) IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
  return rate;
}
static LONG g_sequence;      /* orders what happens across the objects below */

/* ---- The IMFAttributes methods of this program's objects that derive from it: each goes to a store of mfplat.dll ---- */
typedef struct AttrObject {
  const void *vtbl;
  IMFAttributes *attributes;
} AttrObject;
#define STORE(iface) (((AttrObject *)(iface))->attributes)
static HRESULT WINAPI fa_GetItem(IMFAttributes *i, REFGUID k, PROPVARIANT *v) { return IMFAttributes_GetItem(STORE(i), k, v); }
static HRESULT WINAPI fa_GetItemType(IMFAttributes *i, REFGUID k, MF_ATTRIBUTE_TYPE *t) { return IMFAttributes_GetItemType(STORE(i), k, t); }
static HRESULT WINAPI fa_CompareItem(IMFAttributes *i, REFGUID k, REFPROPVARIANT v, BOOL *r) { return IMFAttributes_CompareItem(STORE(i), k, v, r); }
static HRESULT WINAPI fa_Compare(IMFAttributes *i, IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL *r) { return IMFAttributes_Compare(STORE(i), o, t, r); }
static HRESULT WINAPI fa_GetUINT32(IMFAttributes *i, REFGUID k, UINT32 *v) { return IMFAttributes_GetUINT32(STORE(i), k, v); }
static HRESULT WINAPI fa_GetUINT64(IMFAttributes *i, REFGUID k, UINT64 *v) { return IMFAttributes_GetUINT64(STORE(i), k, v); }
static HRESULT WINAPI fa_GetDouble(IMFAttributes *i, REFGUID k, double *v) { return IMFAttributes_GetDouble(STORE(i), k, v); }
static HRESULT WINAPI fa_GetGUID(IMFAttributes *i, REFGUID k, GUID *v) { return IMFAttributes_GetGUID(STORE(i), k, v); }
static HRESULT WINAPI fa_GetStringLength(IMFAttributes *i, REFGUID k, UINT32 *l) { return IMFAttributes_GetStringLength(STORE(i), k, l); }
static HRESULT WINAPI fa_GetString(IMFAttributes *i, REFGUID k, LPWSTR v, UINT32 s, UINT32 *l) { return IMFAttributes_GetString(STORE(i), k, v, s, l); }
static HRESULT WINAPI fa_GetAllocatedString(IMFAttributes *i, REFGUID k, LPWSTR *v, UINT32 *l) { return IMFAttributes_GetAllocatedString(STORE(i), k, v, l); }
static HRESULT WINAPI fa_GetBlobSize(IMFAttributes *i, REFGUID k, UINT32 *s) { return IMFAttributes_GetBlobSize(STORE(i), k, s); }
static HRESULT WINAPI fa_GetBlob(IMFAttributes *i, REFGUID k, UINT8 *b, UINT32 s, UINT32 *w) { return IMFAttributes_GetBlob(STORE(i), k, b, s, w); }
static HRESULT WINAPI fa_GetAllocatedBlob(IMFAttributes *i, REFGUID k, UINT8 **b, UINT32 *s) { return IMFAttributes_GetAllocatedBlob(STORE(i), k, b, s); }
static HRESULT WINAPI fa_GetUnknown(IMFAttributes *i, REFGUID k, REFIID r, void **o) { return IMFAttributes_GetUnknown(STORE(i), k, r, o); }
static HRESULT WINAPI fa_SetItem(IMFAttributes *i, REFGUID k, REFPROPVARIANT v) { return IMFAttributes_SetItem(STORE(i), k, v); }
static HRESULT WINAPI fa_DeleteItem(IMFAttributes *i, REFGUID k) { return IMFAttributes_DeleteItem(STORE(i), k); }
static HRESULT WINAPI fa_DeleteAllItems(IMFAttributes *i) { return IMFAttributes_DeleteAllItems(STORE(i)); }
static HRESULT WINAPI fa_SetUINT32(IMFAttributes *i, REFGUID k, UINT32 v) { return IMFAttributes_SetUINT32(STORE(i), k, v); }
static HRESULT WINAPI fa_SetUINT64(IMFAttributes *i, REFGUID k, UINT64 v) { return IMFAttributes_SetUINT64(STORE(i), k, v); }
static HRESULT WINAPI fa_SetDouble(IMFAttributes *i, REFGUID k, double v) { return IMFAttributes_SetDouble(STORE(i), k, v); }
static HRESULT WINAPI fa_SetGUID(IMFAttributes *i, REFGUID k, REFGUID v) { return IMFAttributes_SetGUID(STORE(i), k, v); }
static HRESULT WINAPI fa_SetString(IMFAttributes *i, REFGUID k, LPCWSTR v) { return IMFAttributes_SetString(STORE(i), k, v); }
static HRESULT WINAPI fa_SetBlob(IMFAttributes *i, REFGUID k, const UINT8 *b, UINT32 s) { return IMFAttributes_SetBlob(STORE(i), k, b, s); }
static HRESULT WINAPI fa_SetUnknown(IMFAttributes *i, REFGUID k, IUnknown *u) { return IMFAttributes_SetUnknown(STORE(i), k, u); }
static HRESULT WINAPI fa_LockStore(IMFAttributes *i) { return IMFAttributes_LockStore(STORE(i)); }
static HRESULT WINAPI fa_UnlockStore(IMFAttributes *i) { return IMFAttributes_UnlockStore(STORE(i)); }
static HRESULT WINAPI fa_GetCount(IMFAttributes *i, UINT32 *c) { return IMFAttributes_GetCount(STORE(i), c); }
static HRESULT WINAPI fa_GetItemByIndex(IMFAttributes *i, UINT32 n, GUID *k, PROPVARIANT *v) { return IMFAttributes_GetItemByIndex(STORE(i), n, k, v); }
static HRESULT WINAPI fa_CopyAllItems(IMFAttributes *i, IMFAttributes *d) { return IMFAttributes_CopyAllItems(STORE(i), d); }
#define FA(I, m) (__typeof__(((I##Vtbl *)0)->m))(void (*)(void))fa_##m
#define FA_METHODS(I) \
  FA(I, GetItem), FA(I, GetItemType), FA(I, CompareItem), FA(I, Compare), FA(I, GetUINT32), FA(I, GetUINT64), FA(I, GetDouble), FA(I, GetGUID), \
  FA(I, GetStringLength), FA(I, GetString), FA(I, GetAllocatedString), FA(I, GetBlobSize), FA(I, GetBlob), FA(I, GetAllocatedBlob), FA(I, GetUnknown), \
  FA(I, SetItem), FA(I, DeleteItem), FA(I, DeleteAllItems), FA(I, SetUINT32), FA(I, SetUINT64), FA(I, SetDouble), FA(I, SetGUID), FA(I, SetString), \
  FA(I, SetBlob), FA(I, SetUnknown), FA(I, LockStore), FA(I, UnlockStore), FA(I, GetCount), FA(I, GetItemByIndex), FA(I, CopyAllItems)

/* (the objects of this program live until it ends: their reference counts are counted, and nothing is freed) */
#define OBJECT_OF(Type, member, pointer) ((Type *)((char *)(pointer) - offsetof(Type, member)))

/* ---- A media type handler with a list of types ---- */
typedef struct TestHandler {
  IMFMediaTypeHandler iface;
  LONG ref;
  IMFMediaType *types[4];
  DWORD count;
  IMFMediaType *current;
  int sets;
} TestHandler;
static HRESULT WINAPI handler_QueryInterface(IMFMediaTypeHandler *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFMediaTypeHandler) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaTypeHandler_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI handler_AddRef(IMFMediaTypeHandler *iface) { return (ULONG)InterlockedIncrement(&((TestHandler *)iface)->ref); }
static ULONG WINAPI handler_Release(IMFMediaTypeHandler *iface) { return (ULONG)InterlockedDecrement(&((TestHandler *)iface)->ref); }
static HRESULT WINAPI handler_IsMediaTypeSupported(IMFMediaTypeHandler *iface, IMFMediaType *type, IMFMediaType **closest) {
  TestHandler *me = (TestHandler *)iface;
  if (closest) *closest = NULL;
  for (DWORD i = 0; i < me->count; ++i)
    if (same_type(me->types[i], type)) return S_OK;
  return MF_E_INVALIDMEDIATYPE;
}
static HRESULT WINAPI handler_GetMediaTypeCount(IMFMediaTypeHandler *iface, DWORD *count) {
  *count = ((TestHandler *)iface)->count;
  return S_OK;
}
static HRESULT WINAPI handler_GetMediaTypeByIndex(IMFMediaTypeHandler *iface, DWORD index, IMFMediaType **type) {
  TestHandler *me = (TestHandler *)iface;
  *type = NULL;
  if (index >= me->count) return MF_E_NO_MORE_TYPES;
  *type = me->types[index];
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI handler_SetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType *type) {
  TestHandler *me = (TestHandler *)iface;
  if (type) IMFMediaType_AddRef(type);
  if (me->current) IMFMediaType_Release(me->current);
  me->current = type;
  ++me->sets;
  return S_OK;
}
static HRESULT WINAPI handler_GetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType **type) {
  TestHandler *me = (TestHandler *)iface;
  *type = NULL;
  if (!me->current) return MF_E_NOT_INITIALIZED;
  *type = me->current;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI handler_GetMajorType(IMFMediaTypeHandler *iface, GUID *major) {
  TestHandler *me = (TestHandler *)iface;
  return me->count ? IMFMediaType_GetMajorType(me->types[0], major) : MF_E_NOT_INITIALIZED;
}
static const IMFMediaTypeHandlerVtbl handler_vtbl = {
  handler_QueryInterface, handler_AddRef, handler_Release, handler_IsMediaTypeSupported, handler_GetMediaTypeCount, handler_GetMediaTypeByIndex,
  handler_SetCurrentMediaType, handler_GetCurrentMediaType, handler_GetMajorType,
};
static TestHandler *handler_new(IMFMediaType *first, IMFMediaType *second) {
  TestHandler *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFMediaTypeHandlerVtbl *)&handler_vtbl;
  me->ref = 1;
  if (first) me->types[me->count++] = first;
  if (second) me->types[me->count++] = second;
  return me;
}

/* ---- A stream descriptor (mfplat.dll's own is another part of the work): attributes, an identifier, a type handler ---- */
typedef struct TestDescriptor {
  IMFStreamDescriptor iface;
  IMFAttributes *attributes;
  LONG ref;
  TestHandler *handler;
} TestDescriptor;
static HRESULT WINAPI descriptor_QueryInterface(IMFStreamDescriptor *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFStreamDescriptor) || IsEqualGUID(riid, &IID_IMFAttributes) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFStreamDescriptor_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI descriptor_AddRef(IMFStreamDescriptor *iface) { return (ULONG)InterlockedIncrement(&((TestDescriptor *)iface)->ref); }
static ULONG WINAPI descriptor_Release(IMFStreamDescriptor *iface) { return (ULONG)InterlockedDecrement(&((TestDescriptor *)iface)->ref); }
static HRESULT WINAPI descriptor_GetStreamIdentifier(IMFStreamDescriptor *iface, DWORD *id) {
  *id = 1;
  return S_OK;
}
static HRESULT WINAPI descriptor_GetMediaTypeHandler(IMFStreamDescriptor *iface, IMFMediaTypeHandler **handler) {
  *handler = &((TestDescriptor *)iface)->handler->iface;
  IMFMediaTypeHandler_AddRef(*handler);
  return S_OK;
}
static const IMFStreamDescriptorVtbl descriptor_vtbl = {
  descriptor_QueryInterface, descriptor_AddRef, descriptor_Release, FA_METHODS(IMFStreamDescriptor), descriptor_GetStreamIdentifier, descriptor_GetMediaTypeHandler,
};
/* A descriptor whose handler lists the given types; `current` is made the current one. */
static TestDescriptor *descriptor_new(IMFMediaType *first, IMFMediaType *second, IMFMediaType *current) {
  TestDescriptor *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFStreamDescriptorVtbl *)&descriptor_vtbl;
  me->ref = 1;
  MFCreateAttributes(&me->attributes, 0);
  me->handler = handler_new(first, second);
  if (current) {
    me->handler->current = current;
    IMFMediaType_AddRef(current);
  }
  return me;
}

/* ---- A presentation descriptor over such stream descriptors (for MFRequireProtectedEnvironment) ---- */
typedef struct TestPresentation {
  IMFPresentationDescriptor iface;
  IMFAttributes *attributes;
  LONG ref;
  TestDescriptor *streams[3];
  DWORD count;
} TestPresentation;
static HRESULT WINAPI presentation_QueryInterface(IMFPresentationDescriptor *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFPresentationDescriptor) || IsEqualGUID(riid, &IID_IMFAttributes) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFPresentationDescriptor_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI presentation_AddRef(IMFPresentationDescriptor *iface) { return (ULONG)InterlockedIncrement(&((TestPresentation *)iface)->ref); }
static ULONG WINAPI presentation_Release(IMFPresentationDescriptor *iface) { return (ULONG)InterlockedDecrement(&((TestPresentation *)iface)->ref); }
static HRESULT WINAPI presentation_GetStreamDescriptorCount(IMFPresentationDescriptor *iface, DWORD *count) {
  *count = ((TestPresentation *)iface)->count;
  return S_OK;
}
static HRESULT WINAPI presentation_GetStreamDescriptorByIndex(IMFPresentationDescriptor *iface, DWORD index, BOOL *selected, IMFStreamDescriptor **descriptor) {
  TestPresentation *me = (TestPresentation *)iface;
  if (index >= me->count) return E_INVALIDARG;
  *selected = FALSE;
  *descriptor = &me->streams[index]->iface;
  IMFStreamDescriptor_AddRef(*descriptor);
  return S_OK;
}
static HRESULT WINAPI presentation_SelectStream(IMFPresentationDescriptor *iface, DWORD index) { return E_NOTIMPL; }
static HRESULT WINAPI presentation_DeselectStream(IMFPresentationDescriptor *iface, DWORD index) { return E_NOTIMPL; }
static HRESULT WINAPI presentation_Clone(IMFPresentationDescriptor *iface, IMFPresentationDescriptor **clone) { return E_NOTIMPL; }
static const IMFPresentationDescriptorVtbl presentation_vtbl = {
  presentation_QueryInterface, presentation_AddRef, presentation_Release, FA_METHODS(IMFPresentationDescriptor), presentation_GetStreamDescriptorCount,
  presentation_GetStreamDescriptorByIndex, presentation_SelectStream, presentation_DeselectStream, presentation_Clone,
};

/* ---- A stream sink for the loader: a type handler, and (if it has one) a Direct3D device manager to hand out ---- */
typedef struct TestSink {
  IMFStreamSink iface;
  IMFGetService service;
  LONG ref;
  TestHandler *handler;
  IUnknown *manager;
} TestSink;
static HRESULT WINAPI sink_QueryInterface(IMFStreamSink *iface, REFIID riid, void **out) {
  TestSink *me = (TestSink *)iface;
  if (IsEqualGUID(riid, &IID_IMFStreamSink) || IsEqualGUID(riid, &IID_IMFMediaEventGenerator) || IsEqualGUID(riid, &IID_IUnknown)) *out = iface;
  else if (IsEqualGUID(riid, &IID_IMFGetService)) *out = &me->service;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI sink_AddRef(IMFStreamSink *iface) { return (ULONG)InterlockedIncrement(&((TestSink *)iface)->ref); }
static ULONG WINAPI sink_Release(IMFStreamSink *iface) { return (ULONG)InterlockedDecrement(&((TestSink *)iface)->ref); }
static HRESULT WINAPI sink_GetEvent(IMFStreamSink *iface, DWORD flags, IMFMediaEvent **event) { return E_NOTIMPL; }
static HRESULT WINAPI sink_BeginGetEvent(IMFStreamSink *iface, IMFAsyncCallback *callback, IUnknown *state) { return E_NOTIMPL; }
static HRESULT WINAPI sink_EndGetEvent(IMFStreamSink *iface, IMFAsyncResult *result, IMFMediaEvent **event) { return E_NOTIMPL; }
static HRESULT WINAPI sink_QueueEvent(IMFStreamSink *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) { return E_NOTIMPL; }
static HRESULT WINAPI sink_GetMediaSink(IMFStreamSink *iface, IMFMediaSink **sink) { return E_NOTIMPL; }
static HRESULT WINAPI sink_GetIdentifier(IMFStreamSink *iface, DWORD *id) {
  *id = 0;
  return S_OK;
}
static HRESULT WINAPI sink_GetMediaTypeHandler(IMFStreamSink *iface, IMFMediaTypeHandler **handler) {
  *handler = &((TestSink *)iface)->handler->iface;
  IMFMediaTypeHandler_AddRef(*handler);
  return S_OK;
}
static HRESULT WINAPI sink_ProcessSample(IMFStreamSink *iface, IMFSample *sample) { return E_NOTIMPL; }
static HRESULT WINAPI sink_PlaceMarker(IMFStreamSink *iface, MFSTREAMSINK_MARKER_TYPE type, const PROPVARIANT *value, const PROPVARIANT *context) { return E_NOTIMPL; }
static HRESULT WINAPI sink_Flush(IMFStreamSink *iface) { return E_NOTIMPL; }
static const IMFStreamSinkVtbl sink_vtbl = {
  sink_QueryInterface, sink_AddRef, sink_Release, sink_GetEvent, sink_BeginGetEvent, sink_EndGetEvent, sink_QueueEvent, sink_GetMediaSink, sink_GetIdentifier,
  sink_GetMediaTypeHandler, sink_ProcessSample, sink_PlaceMarker, sink_Flush,
};
#define SINK_OF_SERVICE(iface) OBJECT_OF(TestSink, service, iface)
static HRESULT WINAPI sink_service_QueryInterface(IMFGetService *iface, REFIID riid, void **out) { return sink_QueryInterface(&SINK_OF_SERVICE(iface)->iface, riid, out); }
static ULONG WINAPI sink_service_AddRef(IMFGetService *iface) { return (ULONG)InterlockedIncrement(&SINK_OF_SERVICE(iface)->ref); }
static ULONG WINAPI sink_service_Release(IMFGetService *iface) { return (ULONG)InterlockedDecrement(&SINK_OF_SERVICE(iface)->ref); }
static HRESULT WINAPI sink_service_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  TestSink *me = SINK_OF_SERVICE(iface);
  *out = NULL;
  if (!me->manager || !IsEqualGUID(service, &MR_VIDEO_ACCELERATION_SERVICE)) return MF_E_UNSUPPORTED_SERVICE;
  *out = me->manager;
  IUnknown_AddRef(me->manager);
  return S_OK;
}
static const IMFGetServiceVtbl sink_service_vtbl = {sink_service_QueryInterface, sink_service_AddRef, sink_service_Release, sink_service_GetService};
static TestSink *sink_new(IMFMediaType *first, IMFMediaType *second) {
  TestSink *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFStreamSinkVtbl *)&sink_vtbl;
  me->service.lpVtbl = (IMFGetServiceVtbl *)&sink_service_vtbl;
  me->ref = 1;
  me->handler = handler_new(first, second);
  return me;
}

/* A plain object to hand around (it stands for a Direct3D device manager, among other things). */
typedef struct Thing {
  IUnknown iface;
  LONG ref;
} Thing;
static HRESULT WINAPI thing_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI thing_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&((Thing *)iface)->ref); }
static ULONG WINAPI thing_Release(IUnknown *iface) { return (ULONG)InterlockedDecrement(&((Thing *)iface)->ref); }
static const IUnknownVtbl thing_vtbl = {thing_QueryInterface, thing_AddRef, thing_Release};
static void thing_init(Thing *t) {
  t->iface.lpVtbl = (IUnknownVtbl *)&thing_vtbl;
  t->ref = 1;
}

/* ---- A transform: it takes one major type and subtype, and gives the output types of its list. It also says what class it is (IPersist), takes
 * quality advice (IMFQualityAdvise), and remembers the Direct3D manager it is given ---- */
static const CLSID kTestTransformClass = {0x7e57c1a5, 0x0001, 0x4000, {0x80, 1, 2, 3, 4, 5, 6, 7}};
typedef struct TestTransform {
  IMFTransform iface;
  IMFQualityAdvise advise;
  IPersist persist;
  LONG ref;
  IMFAttributes *attributes;
  DWORD input_streams;
  GUID in_major, in_subtype;
  IMFMediaType *outputs[4];
  DWORD output_count;
  IMFMediaType *input, *output;
  ULONG_PTR d3d_manager;
  int d3d_messages;
  LONG d3d_sequence, input_sequence;
  MF_QUALITY_DROP_MODE drop;
  MF_QUALITY_LEVEL level;
} TestTransform;
static HRESULT WINAPI transform_QueryInterface(IMFTransform *iface, REFIID riid, void **out) {
  TestTransform *me = (TestTransform *)iface;
  if (IsEqualGUID(riid, &IID_IMFTransform) || IsEqualGUID(riid, &IID_IUnknown)) *out = iface;
  else if (IsEqualGUID(riid, &IID_IMFQualityAdvise)) *out = &me->advise;
  else if (IsEqualGUID(riid, &IID_IPersist)) *out = &me->persist;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI transform_AddRef(IMFTransform *iface) { return (ULONG)InterlockedIncrement(&((TestTransform *)iface)->ref); }
static ULONG WINAPI transform_Release(IMFTransform *iface) { return (ULONG)InterlockedDecrement(&((TestTransform *)iface)->ref); }
static HRESULT WINAPI transform_GetStreamLimits(IMFTransform *iface, DWORD *a, DWORD *b, DWORD *c, DWORD *d) {
  *a = *b = ((TestTransform *)iface)->input_streams;
  *c = *d = 1;
  return S_OK;
}
static HRESULT WINAPI transform_GetStreamCount(IMFTransform *iface, DWORD *inputs, DWORD *outputs) {
  *inputs = ((TestTransform *)iface)->input_streams;
  *outputs = 1;
  return S_OK;
}
static HRESULT WINAPI transform_GetStreamIDs(IMFTransform *iface, DWORD a, DWORD *b, DWORD c, DWORD *d) { return E_NOTIMPL; }
static HRESULT WINAPI transform_GetInputStreamInfo(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info) {
  memset(info, 0, sizeof *info);
  return S_OK;
}
static HRESULT WINAPI transform_GetOutputStreamInfo(IMFTransform *iface, DWORD id, MFT_OUTPUT_STREAM_INFO *info) {
  memset(info, 0, sizeof *info);
  return S_OK;
}
static HRESULT WINAPI transform_GetAttributes(IMFTransform *iface, IMFAttributes **attributes) {
  *attributes = ((TestTransform *)iface)->attributes;
  IMFAttributes_AddRef(*attributes);
  return S_OK;
}
static HRESULT WINAPI transform_GetInputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) { return E_NOTIMPL; }
static HRESULT WINAPI transform_GetOutputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) { return E_NOTIMPL; }
static HRESULT WINAPI transform_DeleteInputStream(IMFTransform *iface, DWORD id) { return E_NOTIMPL; }
static HRESULT WINAPI transform_AddInputStreams(IMFTransform *iface, DWORD count, DWORD *ids) { return E_NOTIMPL; }
static HRESULT WINAPI transform_GetInputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) { return MF_E_NO_MORE_TYPES; }
static HRESULT WINAPI transform_GetOutputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  *type = NULL;
  if (!me->input) return MF_E_TRANSFORM_TYPE_NOT_SET;
  if (index >= me->output_count) return MF_E_NO_MORE_TYPES;
  *type = me->outputs[index];
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI transform_SetInputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  TestTransform *me = (TestTransform *)iface;
  GUID major, subtype;
  if (id >= me->input_streams) return MF_E_INVALIDSTREAMNUMBER;
  if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return MF_E_INVALIDMEDIATYPE;
  if (!IsEqualGUID(&major, &me->in_major) || !IsEqualGUID(&subtype, &me->in_subtype)) return MF_E_INVALIDMEDIATYPE;
  if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;
  IMFMediaType_AddRef(type);
  if (me->input) IMFMediaType_Release(me->input);
  me->input = type;
  me->input_sequence = InterlockedIncrement(&g_sequence);
  return S_OK;
}
static HRESULT WINAPI transform_SetOutputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  TestTransform *me = (TestTransform *)iface;
  for (DWORD i = 0; i < me->output_count; ++i) {
    if (!same_type(me->outputs[i], type)) continue;
    if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;
    IMFMediaType_AddRef(type);
    if (me->output) IMFMediaType_Release(me->output);
    me->output = type;
    return S_OK;
  }
  return MF_E_INVALIDMEDIATYPE;
}
static HRESULT WINAPI transform_GetInputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  *type = NULL;
  if (!me->input) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *type = me->input;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI transform_GetOutputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  *type = NULL;
  if (!me->output) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *type = me->output;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI transform_GetInputStatus(IMFTransform *iface, DWORD id, DWORD *status) { return E_NOTIMPL; }
static HRESULT WINAPI transform_GetOutputStatus(IMFTransform *iface, DWORD *status) { return E_NOTIMPL; }
static HRESULT WINAPI transform_SetOutputBounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper) { return E_NOTIMPL; }
static HRESULT WINAPI transform_ProcessEvent(IMFTransform *iface, DWORD id, IMFMediaEvent *event) { return E_NOTIMPL; }
static HRESULT WINAPI transform_ProcessMessage(IMFTransform *iface, MFT_MESSAGE_TYPE message, ULONG_PTR parameter) {
  TestTransform *me = (TestTransform *)iface;
  if (message == MFT_MESSAGE_SET_D3D_MANAGER) {
    me->d3d_manager = parameter;
    ++me->d3d_messages;
    me->d3d_sequence = InterlockedIncrement(&g_sequence);
  }
  return S_OK;
}
static HRESULT WINAPI transform_ProcessInput(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags) { return E_NOTIMPL; }
static HRESULT WINAPI transform_ProcessOutput(IMFTransform *iface, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status) { return E_NOTIMPL; }
static const IMFTransformVtbl transform_vtbl = {
  transform_QueryInterface, transform_AddRef, transform_Release, transform_GetStreamLimits, transform_GetStreamCount, transform_GetStreamIDs,
  transform_GetInputStreamInfo, transform_GetOutputStreamInfo, transform_GetAttributes, transform_GetInputStreamAttributes, transform_GetOutputStreamAttributes,
  transform_DeleteInputStream, transform_AddInputStreams, transform_GetInputAvailableType, transform_GetOutputAvailableType, transform_SetInputType,
  transform_SetOutputType, transform_GetInputCurrentType, transform_GetOutputCurrentType, transform_GetInputStatus, transform_GetOutputStatus,
  transform_SetOutputBounds, transform_ProcessEvent, transform_ProcessMessage, transform_ProcessInput, transform_ProcessOutput,
};
#define TRANSFORM_OF_ADVISE(iface) OBJECT_OF(TestTransform, advise, iface)
static HRESULT WINAPI advise_QueryInterface(IMFQualityAdvise *iface, REFIID riid, void **out) { return transform_QueryInterface(&TRANSFORM_OF_ADVISE(iface)->iface, riid, out); }
static ULONG WINAPI advise_AddRef(IMFQualityAdvise *iface) { return (ULONG)InterlockedIncrement(&TRANSFORM_OF_ADVISE(iface)->ref); }
static ULONG WINAPI advise_Release(IMFQualityAdvise *iface) { return (ULONG)InterlockedDecrement(&TRANSFORM_OF_ADVISE(iface)->ref); }
static HRESULT WINAPI advise_SetDropMode(IMFQualityAdvise *iface, MF_QUALITY_DROP_MODE mode) {
  TRANSFORM_OF_ADVISE(iface)->drop = mode;
  return S_OK;
}
static HRESULT WINAPI advise_SetQualityLevel(IMFQualityAdvise *iface, MF_QUALITY_LEVEL level) {
  TRANSFORM_OF_ADVISE(iface)->level = level;
  return S_OK;
}
static HRESULT WINAPI advise_GetDropMode(IMFQualityAdvise *iface, MF_QUALITY_DROP_MODE *mode) {
  *mode = TRANSFORM_OF_ADVISE(iface)->drop;
  return S_OK;
}
static HRESULT WINAPI advise_GetQualityLevel(IMFQualityAdvise *iface, MF_QUALITY_LEVEL *level) {
  *level = TRANSFORM_OF_ADVISE(iface)->level;
  return S_OK;
}
static HRESULT WINAPI advise_DropTime(IMFQualityAdvise *iface, LONGLONG time) { return S_OK; }
static const IMFQualityAdviseVtbl advise_vtbl = {
  advise_QueryInterface, advise_AddRef, advise_Release, advise_SetDropMode, advise_SetQualityLevel, advise_GetDropMode, advise_GetQualityLevel, advise_DropTime,
};
#define TRANSFORM_OF_PERSIST(iface) OBJECT_OF(TestTransform, persist, iface)
static HRESULT WINAPI persist_QueryInterface(IPersist *iface, REFIID riid, void **out) { return transform_QueryInterface(&TRANSFORM_OF_PERSIST(iface)->iface, riid, out); }
static ULONG WINAPI persist_AddRef(IPersist *iface) { return (ULONG)InterlockedIncrement(&TRANSFORM_OF_PERSIST(iface)->ref); }
static ULONG WINAPI persist_Release(IPersist *iface) { return (ULONG)InterlockedDecrement(&TRANSFORM_OF_PERSIST(iface)->ref); }
static HRESULT WINAPI persist_GetClassID(IPersist *iface, CLSID *clsid) {
  *clsid = kTestTransformClass;
  return S_OK;
}
static const IPersistVtbl persist_vtbl = {persist_QueryInterface, persist_AddRef, persist_Release, persist_GetClassID};
static TestTransform *transform_new(const GUID *in_major, const GUID *in_subtype, IMFMediaType *first, IMFMediaType *second) {
  TestTransform *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFTransformVtbl *)&transform_vtbl;
  me->advise.lpVtbl = (IMFQualityAdviseVtbl *)&advise_vtbl;
  me->persist.lpVtbl = (IPersistVtbl *)&persist_vtbl;
  me->ref = 1;
  me->input_streams = 1;
  me->in_major = *in_major;
  me->in_subtype = *in_subtype;
  MFCreateAttributes(&me->attributes, 0);
  if (first) me->outputs[me->output_count++] = first;
  if (second) me->outputs[me->output_count++] = second;
  return me;
}

/* The class factories of the transforms this program registers: an audio decoder (the coded format to PCM at 44100 Hz), an audio converter (PCM to PCM
 * at 48000 Hz), and a video decoder that can work on Direct3D surfaces (the coded format to NV12). `made` is the last transform each one made. */
enum { kAudioDecoder, kAudioConverter, kVideoDecoder, kFactories };
typedef struct TestFactory {
  IClassFactory iface;
  LONG ref;
  int kind;
  TestTransform *made;
  int count;
} TestFactory;
static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IClassFactory) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IClassFactory_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI factory_AddRef(IClassFactory *iface) { return (ULONG)InterlockedIncrement(&((TestFactory *)iface)->ref); }
static ULONG WINAPI factory_Release(IClassFactory *iface) { return (ULONG)InterlockedDecrement(&((TestFactory *)iface)->ref); }
static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out) {
  TestFactory *me = (TestFactory *)iface;
  TestTransform *transform;
  if (me->kind == kAudioDecoder) transform = transform_new(&MFMediaType_Audio, &kCodedAudio, audio_type(&MFAudioFormat_PCM, 44100), NULL);
  else if (me->kind == kAudioConverter) transform = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, audio_type(&MFAudioFormat_PCM, 48000), NULL);
  else {
    transform = transform_new(&MFMediaType_Video, &kCodedVideo, video_type(&MFVideoFormat_NV12, 320, 240), NULL);
    IMFAttributes_SetUINT32(transform->attributes, &MF_SA_D3D_AWARE, 1);
  }
  me->made = transform;
  ++me->count;
  const HRESULT hr = IMFTransform_QueryInterface(&transform->iface, riid, out);
  IMFTransform_Release(&transform->iface);
  return hr;
}
static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock) { return S_OK; }
static const IClassFactoryVtbl factory_vtbl = {factory_QueryInterface, factory_AddRef, factory_Release, factory_CreateInstance, factory_LockServer};
static TestFactory g_factories[kFactories];

/* ---- A callback for everything asynchronous ---- */
typedef struct Callback {
  IMFAsyncCallback iface;
  LONG ref;
  HANDLE event;      /* set after each Invoke */
  LONG invoked;
  DWORD thread;
  IMFPresentationClock *clock;      /* if set: the clock's time is read at each Invoke */
  LONGLONG clock_time;
  IUnknown *state;      /* the state of the last result (not held) */
} Callback;
static HRESULT WINAPI callback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFAsyncCallback) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI callback_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&((Callback *)iface)->ref); }
static ULONG WINAPI callback_Release(IMFAsyncCallback *iface) { return (ULONG)InterlockedDecrement(&((Callback *)iface)->ref); }
static HRESULT WINAPI callback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI callback_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Callback *me = (Callback *)iface;
  IUnknown *state = NULL;
  me->thread = GetCurrentThreadId();
  if (me->clock) IMFPresentationClock_GetTime(me->clock, &me->clock_time);
  if (SUCCEEDED(IMFAsyncResult_GetState(result, &state)) && state) IUnknown_Release(state);
  me->state = state;
  InterlockedIncrement(&me->invoked);
  SetEvent(me->event);
  return S_OK;
}
static const IMFAsyncCallbackVtbl callback_vtbl = {callback_QueryInterface, callback_AddRef, callback_Release, callback_GetParameters, callback_Invoke};
static void callback_init(Callback *c) {
  memset(c, 0, sizeof *c);
  c->iface.lpVtbl = (IMFAsyncCallbackVtbl *)&callback_vtbl;
  c->ref = 1;
  c->event = CreateEventW(NULL, FALSE, FALSE, NULL);
}
static BOOL callback_wait(Callback *c, DWORD ms) { return WaitForSingleObject(c->event, ms) == WAIT_OBJECT_0; }

/* ---- 1. Topologies and nodes ---- */

static DWORD input_count(IMFTopologyNode *node) {
  DWORD count = 99;
  IMFTopologyNode_GetInputCount(node, &count);
  return count;
}
static DWORD output_count(IMFTopologyNode *node) {
  DWORD count = 99;
  IMFTopologyNode_GetOutputCount(node, &count);
  return count;
}
static TOPOID node_id(IMFTopologyNode *node) {
  TOPOID id = 0;
  IMFTopologyNode_GetTopoNodeID(node, &id);
  return id;
}
static WORD node_count(IMFTopology *topology) {
  WORD count = 99;
  IMFTopology_GetNodeCount(topology, &count);
  return count;
}
/* Whether output `output` of `node` leads into input `input` of `to`, and that input leads back. */
static BOOL linked(IMFTopologyNode *node, DWORD output, IMFTopologyNode *to, DWORD input) {
  IMFTopologyNode *peer = NULL, *back = NULL;
  DWORD peer_input = 99, back_output = 99;
  BOOL ok = IMFTopologyNode_GetOutput(node, output, &peer, &peer_input) == S_OK && peer == to && peer_input == input;
  ok = ok && IMFTopologyNode_GetInput(to, input, &back, &back_output) == S_OK && back == node && back_output == output;
  if (peer) IMFTopologyNode_Release(peer);
  if (back) IMFTopologyNode_Release(back);
  return ok;
}
static IMFTopologyNode *new_node(MF_TOPOLOGY_TYPE type) {
  IMFTopologyNode *node = NULL;
  MFCreateTopologyNode(type, &node);
  return node;
}
static ULONG ref_count(IUnknown *object) {
  IUnknown_AddRef(object);
  return IUnknown_Release(object);
}

static void test_topology(void) {
  static const char *const kind_names[] = {"an output node", "a source node", "a transform node", "a tee node"};
  IMFTopology *topology = NULL, *other = NULL;
  IMFTopologyNode *node = NULL, *peer = NULL, *source, *source2, *transform, *transform2, *output, *tee;
  IMFAttributes *attributes = NULL;
  IMFCollection *collection = NULL;
  IMFMediaType *type = audio_type(&MFAudioFormat_PCM, 44100), *type2 = audio_type(&MFAudioFormat_PCM, 48000), *got = NULL;
  IUnknown *unknown = NULL;
  TOPOID id = 0, id2 = 0, ids[4];
  MF_TOPOLOGY_TYPE kind;
  WORD count = 99;
  DWORD index = 99, elements = 99;
  UINT32 value = 0;
  GUID guid;
  Thing thing;
  char text[128];
  thing_init(&thing);

  check_hr(MFCreateTopology(NULL), E_POINTER, "MFCreateTopology without a place for the topology is E_POINTER");
  check_hr(MFCreateTopology(&topology), S_OK, "MFCreateTopology");
  check_hr(MFCreateTopology(&other), S_OK, "MFCreateTopology again");
  if (!topology || !other) return;
  check_hr(IMFTopology_GetTopologyID(topology, NULL), E_POINTER, "GetTopologyID(NULL) is E_POINTER");
  check(IMFTopology_GetTopologyID(topology, &id) == S_OK && IMFTopology_GetTopologyID(other, &id2) == S_OK && id && id2 && id != id2,
        "two topologies have two identifiers, neither zero");
  check(IMFTopology_QueryInterface(topology, &IID_IMFAttributes, (void **)&attributes) == S_OK && attributes == (IMFAttributes *)topology,
        "a topology is an attribute store");
  if (attributes) IMFAttributes_Release(attributes);
  check_hr(IMFTopology_QueryInterface(topology, &IID_IMFTopologyNode, (void **)&unknown), E_NOINTERFACE, "a topology is not a node");
  check(IMFTopology_SetUINT32(topology, &kUserKey, 77) == S_OK && IMFTopology_GetUINT32(topology, &kUserKey, &value) == S_OK && value == 77 &&
        IMFTopology_GetCount(topology, &value) == S_OK && value == 1, "a topology keeps attributes");
  check_hr(IMFTopology_GetNodeCount(topology, NULL), E_POINTER, "GetNodeCount(NULL) is E_POINTER");
  check(IMFTopology_GetNodeCount(topology, &count) == S_OK && count == 0, "a new topology has no nodes");
  check_hr(IMFTopology_GetNode(topology, 0, &node), MF_E_INVALIDINDEX, "GetNode past the end is MF_E_INVALIDINDEX");
  check_hr(IMFTopology_GetNode(topology, 0, NULL), E_POINTER, "GetNode without a place for the node is E_POINTER");
  check_hr(IMFTopology_AddNode(topology, NULL), E_POINTER, "AddNode(NULL) is E_POINTER");
  check_hr(IMFTopology_RemoveNode(topology, NULL), E_POINTER, "RemoveNode(NULL) is E_POINTER");
  check_hr(IMFTopology_GetNodeByID(topology, 12345, &node), MF_E_NOT_FOUND, "GetNodeByID of an identifier no node has is MF_E_NOT_FOUND");
  check(IMFTopology_GetSourceNodeCollection(topology, &collection) == S_OK && collection && IMFCollection_GetElementCount(collection, &elements) == S_OK && !elements,
        "the source nodes of an empty topology: an empty collection");
  if (collection) IMFCollection_Release(collection);
  check_hr(IMFTopology_GetOutputNodeCollection(topology, NULL), E_POINTER, "GetOutputNodeCollection(NULL) is E_POINTER");

  /* The four kinds of node. */
  check_hr(MFCreateTopologyNode(MF_TOPOLOGY_OUTPUT_NODE, NULL), E_POINTER, "MFCreateTopologyNode without a place for the node is E_POINTER");
  node = (IMFTopologyNode *)&thing;
  check(MFCreateTopologyNode((MF_TOPOLOGY_TYPE)4, &node) == E_INVALIDARG && !node, "MFCreateTopologyNode of a kind that does not exist is E_INVALIDARG");
  for (int k = 0; k < 4; ++k) {
    node = NULL;
    snprintf(text, sizeof text, "MFCreateTopologyNode makes %s, with no streams, no object and an identifier of its own", kind_names[k]);
    HRESULT hr = MFCreateTopologyNode((MF_TOPOLOGY_TYPE)k, &node);
    if (!node) { check_hr(hr, S_OK, text); return; }
    unknown = (IUnknown *)&thing;
    ids[k] = node_id(node);
    check(hr == S_OK && IMFTopologyNode_GetNodeType(node, &kind) == S_OK && kind == (MF_TOPOLOGY_TYPE)k && input_count(node) == 0 && output_count(node) == 0 &&
          IMFTopologyNode_GetObject(node, &unknown) == E_FAIL && !unknown && ids[k] && (!k || ids[k] != ids[k - 1]), text);
    IMFTopologyNode_Release(node);
  }
  source = new_node(MF_TOPOLOGY_SOURCESTREAM_NODE);
  source2 = new_node(MF_TOPOLOGY_SOURCESTREAM_NODE);
  transform = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  transform2 = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  output = new_node(MF_TOPOLOGY_OUTPUT_NODE);
  tee = new_node(MF_TOPOLOGY_TEE_NODE);
  check_hr(IMFTopologyNode_GetNodeType(source, NULL), E_POINTER, "GetNodeType(NULL) is E_POINTER");
  check_hr(IMFTopologyNode_GetTopoNodeID(source, NULL), E_POINTER, "GetTopoNodeID(NULL) is E_POINTER");
  check_hr(IMFTopologyNode_GetInputCount(source, NULL), E_POINTER, "GetInputCount(NULL) is E_POINTER");
  check_hr(IMFTopologyNode_GetOutputCount(source, NULL), E_POINTER, "GetOutputCount(NULL) is E_POINTER");
  check_hr(IMFTopologyNode_GetObject(source, NULL), E_POINTER, "GetObject(NULL) is E_POINTER");
  check(IMFTopologyNode_QueryInterface(source, &IID_IMFAttributes, (void **)&attributes) == S_OK && attributes == (IMFAttributes *)source, "a node is an attribute store");
  if (attributes) IMFAttributes_Release(attributes);
  check(IMFTopologyNode_SetUINT32(source, &kUserKey, 5) == S_OK && IMFTopologyNode_GetUINT32(source, &kUserKey, &value) == S_OK && value == 5, "a node keeps attributes");
  check(IMFTopologyNode_SetObject(source, &thing.iface) == S_OK && thing.ref == 2 && IMFTopologyNode_GetObject(source, &unknown) == S_OK && unknown == &thing.iface,
        "SetObject keeps the object, GetObject gives it back");
  if (unknown) IUnknown_Release(unknown);
  check(IMFTopologyNode_GetItem(source, &MF_TOPONODE_TRANSFORM_OBJECTID, NULL) == MF_E_ATTRIBUTENOTFOUND, "... and an object that cannot say its class leaves no class on the node");
  check(IMFTopologyNode_SetObject(source, NULL) == S_OK && thing.ref == 1 && IMFTopologyNode_GetObject(source, &unknown) == E_FAIL, "SetObject(NULL) lets the object go");
  TestTransform *persistent = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, NULL, NULL);
  check(IMFTopologyNode_SetObject(transform2, (IUnknown *)&persistent->iface) == S_OK &&
        IMFTopologyNode_GetGUID(transform2, &MF_TOPONODE_TRANSFORM_OBJECTID, &guid) == S_OK && IsEqualGUID(&guid, &kTestTransformClass),
        "SetObject of an object that says its class (IPersist) sets MF_TOPONODE_TRANSFORM_OBJECTID");
  check(IMFTopologyNode_SetTopoNodeID(transform2, 0x1234567890ull) == S_OK && node_id(transform2) == 0x1234567890ull, "SetTopoNodeID changes the identifier");

  /* Nodes in a topology. */
  check_hr(IMFTopology_AddNode(topology, source), S_OK, "AddNode");
  check_hr(IMFTopology_AddNode(topology, source), E_INVALIDARG, "AddNode of a node that is in the topology already is E_INVALIDARG");
  IMFTopologyNode_SetTopoNodeID(source2, node_id(source));
  check_hr(IMFTopology_AddNode(topology, source2), E_INVALIDARG, "AddNode of a node with the identifier of one in the topology is E_INVALIDARG");
  IMFTopologyNode_SetTopoNodeID(source2, 0x777);
  check(IMFTopology_AddNode(topology, source2) == S_OK && IMFTopology_AddNode(topology, transform) == S_OK && IMFTopology_AddNode(topology, output) == S_OK &&
        node_count(topology) == 4, "four nodes added");
  check(IMFTopology_GetNode(topology, 2, &node) == S_OK && node == transform, "GetNode gives the nodes in the order they were added");
  if (node) IMFTopologyNode_Release(node);
  check(IMFTopology_GetNodeByID(topology, 0x777, &node) == S_OK && node == source2, "GetNodeByID finds a node by its identifier");
  if (node) IMFTopologyNode_Release(node);
  check_hr(IMFTopology_GetNodeByID(topology, 0x777, NULL), E_POINTER, "GetNodeByID without a place for the node is E_POINTER");
  check_hr(IMFTopology_RemoveNode(topology, tee), E_INVALIDARG, "RemoveNode of a node that is not in the topology is E_INVALIDARG");
  collection = NULL;
  check(IMFTopology_GetSourceNodeCollection(topology, &collection) == S_OK && IMFCollection_GetElementCount(collection, &elements) == S_OK && elements == 2 &&
        IMFCollection_GetElement(collection, 0, &unknown) == S_OK && unknown == (IUnknown *)source, "GetSourceNodeCollection: the two source nodes");
  if (unknown) IUnknown_Release(unknown);
  if (collection) IMFCollection_Release(collection);
  collection = NULL;
  check(IMFTopology_GetOutputNodeCollection(topology, &collection) == S_OK && IMFCollection_GetElementCount(collection, &elements) == S_OK && elements == 1 &&
        IMFCollection_GetElement(collection, 0, &unknown) == S_OK && unknown == (IUnknown *)output, "GetOutputNodeCollection: the output node");
  if (unknown) IUnknown_Release(unknown);
  if (collection) IMFCollection_Release(collection);

  /* Links. */
  check_hr(IMFTopologyNode_ConnectOutput(source, 0, NULL, 0), E_POINTER, "ConnectOutput to no node is E_POINTER");
  check_hr(IMFTopologyNode_ConnectOutput(output, 0, transform, 0), E_FAIL, "an output node has no outputs to connect: E_FAIL");
  check_hr(IMFTopologyNode_ConnectOutput(transform, 0, source, 0), E_FAIL, "a source node has no inputs to connect to: E_FAIL");
  check(output_count(output) == 0 && input_count(source) == 0, "... and neither got a stream by the attempt");
  const ULONG before = ref_count((IUnknown *)transform);
  check_hr(IMFTopologyNode_ConnectOutput(source, 0, transform, 0), S_OK, "ConnectOutput: source to transform");
  check(output_count(source) == 1 && input_count(transform) == 1 && linked(source, 0, transform, 0), "... the two streams exist and name each other");
  check(ref_count((IUnknown *)transform) == before + 1, "... and the link holds the node downstream");
  check_hr(IMFTopologyNode_ConnectOutput(transform, 2, output, 1), S_OK, "ConnectOutput of output 2 to input 1");
  check(output_count(transform) == 3 && input_count(output) == 2 && linked(transform, 2, output, 1), "... makes the streams before them too");
  node = (IMFTopologyNode *)&thing;
  index = 99;
  check(IMFTopologyNode_GetOutput(transform, 0, &node, &index) == MF_E_NOT_FOUND && !node, "GetOutput of a stream that is not connected is MF_E_NOT_FOUND");
  check_hr(IMFTopologyNode_GetOutput(transform, 3, &node, &index), E_INVALIDARG, "GetOutput of a stream that does not exist is E_INVALIDARG");
  check_hr(IMFTopologyNode_GetInput(output, 0, &node, &index), MF_E_NOT_FOUND, "GetInput of a stream that is not connected is MF_E_NOT_FOUND");
  check_hr(IMFTopologyNode_GetInput(output, 2, &node, &index), E_INVALIDARG, "GetInput of a stream that does not exist is E_INVALIDARG");
  check_hr(IMFTopologyNode_GetInput(output, 1, NULL, &index), E_POINTER, "GetInput without a place for the node is E_POINTER");
  check_hr(IMFTopologyNode_DisconnectOutput(transform, 0), MF_E_NOT_FOUND, "DisconnectOutput of a stream that is not connected is MF_E_NOT_FOUND");
  check_hr(IMFTopologyNode_DisconnectOutput(transform, 3), E_INVALIDARG, "DisconnectOutput of a stream that does not exist is E_INVALIDARG");
  /* An output that is connected again lets go of where it led; an input that is connected to again lets go of where it came from. */
  const ULONG held = ref_count((IUnknown *)transform);
  check(IMFTopologyNode_ConnectOutput(source, 0, transform2, 0) == S_OK && linked(source, 0, transform2, 0) &&
        IMFTopologyNode_GetInput(transform, 0, &node, &index) == MF_E_NOT_FOUND && ref_count((IUnknown *)transform) == held - 1,
        "connecting an output again breaks its old link");
  check(IMFTopologyNode_ConnectOutput(source2, 0, transform2, 0) == S_OK && linked(source2, 0, transform2, 0) &&
        IMFTopologyNode_GetOutput(source, 0, &node, &index) == MF_E_NOT_FOUND, "connecting to an input that is taken breaks that input's old link");
  check(IMFTopologyNode_DisconnectOutput(source2, 0) == S_OK && IMFTopologyNode_GetOutput(source2, 0, &node, &index) == MF_E_NOT_FOUND &&
        IMFTopologyNode_GetInput(transform2, 0, &node, &index) == MF_E_NOT_FOUND && output_count(source2) == 1, "DisconnectOutput breaks the link and keeps the streams");

  /* Preferred types. */
  check_hr(IMFTopologyNode_SetInputPrefType(source, 0, type), E_NOTIMPL, "a source node has no preferred input type to set: E_NOTIMPL");
  check_hr(IMFTopologyNode_GetInputPrefType(source, 0, &got), E_NOTIMPL, "... nor to get");
  check_hr(IMFTopologyNode_SetOutputPrefType(output, 0, type), E_NOTIMPL, "an output node has no preferred output type to set: E_NOTIMPL");
  check_hr(IMFTopologyNode_GetOutputPrefType(output, 0, &got), E_NOTIMPL, "... nor to get");
  check(IMFTopologyNode_SetOutputPrefType(source2, 2, type) == S_OK && output_count(source2) == 3, "SetOutputPrefType of stream 2 makes three output streams");
  got = NULL;
  check(IMFTopologyNode_GetOutputPrefType(source2, 2, &got) == S_OK && got == type, "GetOutputPrefType gives the type back");
  if (got) IMFMediaType_Release(got);
  got = type;
  check(IMFTopologyNode_GetOutputPrefType(source2, 0, &got) == E_FAIL && !got, "GetOutputPrefType of a stream without one is E_FAIL");
  check_hr(IMFTopologyNode_GetOutputPrefType(source2, 3, &got), E_INVALIDARG, "GetOutputPrefType of a stream that does not exist is E_INVALIDARG");
  check_hr(IMFTopologyNode_GetOutputPrefType(source2, 2, NULL), E_POINTER, "GetOutputPrefType without a place for the type is E_POINTER");
  check(IMFTopologyNode_SetOutputPrefType(source2, 2, NULL) == S_OK && IMFTopologyNode_GetOutputPrefType(source2, 2, &got) == E_FAIL, "a null type takes the preference away");
  check(IMFTopologyNode_SetInputPrefType(output, 3, type2) == S_OK && input_count(output) == 4 && IMFTopologyNode_GetInputPrefType(output, 3, &got) == S_OK && got == type2,
        "SetInputPrefType of stream 3 makes four input streams, and GetInputPrefType gives the type back");
  if (got) IMFMediaType_Release(got);
  check_hr(IMFTopologyNode_GetInputPrefType(output, 0, &got), E_FAIL, "GetInputPrefType of a stream without one is E_FAIL");
  check_hr(IMFTopologyNode_GetInputPrefType(output, 4, &got), E_INVALIDARG, "GetInputPrefType of a stream that does not exist is E_INVALIDARG");
  /* A tee has one input, and its preferred type can be set before that input exists. */
  check_hr(IMFTopologyNode_GetInputPrefType(tee, 0, &got), E_INVALIDARG, "a new tee has no preferred input type");
  check_hr(IMFTopologyNode_SetInputPrefType(tee, 1, type), MF_E_INVALIDTYPE, "a tee has no input 1 to prefer a type on: MF_E_INVALIDTYPE");
  check(IMFTopologyNode_SetInputPrefType(tee, 0, type) == S_OK && input_count(tee) == 0 && IMFTopologyNode_GetInputPrefType(tee, 0, &got) == S_OK && got == type,
        "a tee's preferred input type is kept without making the input stream");
  if (got) IMFMediaType_Release(got);
  check(IMFTopologyNode_SetOutputPrefType(tee, 4, type2) == S_OK && output_count(tee) == 5 && input_count(tee) == 0, "a tee's preferred output type makes output streams only");
  check(IMFTopologyNode_ConnectOutput(source2, 1, tee, 0) == S_OK && input_count(tee) == 1 && IMFTopologyNode_GetInputPrefType(tee, 0, &got) == S_OK && got == type,
        "the tee's input stream, once connected, has the type that was preferred");
  if (got) IMFMediaType_Release(got);

  /* A node made a copy of another. */
  check_hr(IMFTopologyNode_CloneFrom(transform, NULL), E_POINTER, "CloneFrom(NULL) is E_POINTER");
  check_hr(IMFTopologyNode_CloneFrom(transform, source), MF_E_INVALIDTYPE, "CloneFrom a node of another kind is MF_E_INVALIDTYPE");
  IMFTopologyNode_SetObject(source2, &thing.iface);
  IMFTopologyNode_SetOutputPrefType(source2, 2, type2);
  IMFTopologyNode_SetUINT32(source2, &kUserKey, 31);
  node = new_node(MF_TOPOLOGY_SOURCESTREAM_NODE);
  IMFTopologyNode_SetUINT32(node, &MF_TOPONODE_STREAMID, 9);
  check_hr(IMFTopologyNode_CloneFrom(node, source2), S_OK, "CloneFrom a node of the same kind");
  unknown = NULL;
  got = NULL;
  check(node_id(node) == 0x777 && IMFTopologyNode_GetObject(node, &unknown) == S_OK && unknown == &thing.iface, "... copies the identifier and the object");
  if (unknown) IUnknown_Release(unknown);
  check(IMFTopologyNode_GetUINT32(node, &kUserKey, &value) == S_OK && value == 31 && IMFTopologyNode_GetItem(node, &MF_TOPONODE_STREAMID, NULL) == MF_E_ATTRIBUTENOTFOUND,
        "... replaces the attributes");
  check(output_count(node) == 3 && IMFTopologyNode_GetOutputPrefType(node, 2, &got) == S_OK && got == type2, "... copies the streams and their preferred types");
  if (got) IMFMediaType_Release(got);
  check(IMFTopologyNode_GetOutput(node, 1, &peer, &index) == MF_E_NOT_FOUND && linked(source2, 1, tee, 0), "... and not the links");
  IMFTopologyNode_Release(node);
  IMFTopologyNode_SetObject(source2, NULL);

  /* A topology made a copy of another. */
  IMFTopologyNode_ConnectOutput(source, 0, transform, 0);
  IMFTopologyNode_ConnectOutput(transform, 2, output, 1);
  IMFTopology_AddNode(other, tee);
  IMFTopology_GetTopologyID(other, &id2);
  check_hr(IMFTopology_CloneFrom(other, NULL), E_POINTER, "IMFTopology::CloneFrom(NULL) is E_POINTER");
  check_hr(IMFTopology_CloneFrom(other, topology), S_OK, "IMFTopology::CloneFrom");
  check(node_count(other) == 4 && IMFTopology_GetNodeByID(other, node_id(tee), &node) == MF_E_NOT_FOUND, "... the copy has the four nodes and none of its old ones");
  check(input_count(tee) == 1 && IMFTopologyNode_GetInput(tee, 0, &node, &index) == MF_E_NOT_FOUND, "... whose links it broke when it let them go");
  IMFTopologyNode *c_source = NULL, *c_transform = NULL, *c_output = NULL;
  IMFTopology_GetNodeByID(other, node_id(source), &c_source);
  IMFTopology_GetNodeByID(other, node_id(transform), &c_transform);
  IMFTopology_GetNodeByID(other, node_id(output), &c_output);
  check(c_source && c_transform && c_output && c_source != source && c_transform != transform && c_output != output,
        "... its nodes are new ones with the identifiers of the originals");
  if (c_source && c_transform && c_output) {
    check(IMFTopologyNode_GetNodeType(c_transform, &kind) == S_OK && kind == MF_TOPOLOGY_TRANSFORM_NODE && linked(c_source, 0, c_transform, 0) &&
          linked(c_transform, 2, c_output, 1), "... of the same kinds, linked as the originals are");
    check(linked(source, 0, transform, 0) && linked(transform, 2, output, 1), "... while the originals stay linked to each other");
    IMFTopologyNode_Release(c_source);
    IMFTopologyNode_Release(c_transform);
    IMFTopologyNode_Release(c_output);
  }
  check(IMFTopology_GetUINT32(other, &kUserKey, &value) == S_OK && value == 77, "... the attributes are copied");
  check(IMFTopology_GetTopologyID(other, &id) == S_OK && id == id2, "... and the copy keeps its own identifier");

  /* Leaving a topology. */
  check(IMFTopology_RemoveNode(topology, transform) == S_OK && node_count(topology) == 3, "RemoveNode");
  check(IMFTopologyNode_GetOutput(source, 0, &node, &index) == MF_E_NOT_FOUND && IMFTopologyNode_GetInput(output, 1, &node, &index) == MF_E_NOT_FOUND &&
        output_count(transform) == 3, "... breaks the node's links on both sides, and leaves the node whole");
  IMFTopologyNode_ConnectOutput(source, 0, output, 0);
  check(IMFTopology_Clear(topology) == S_OK && node_count(topology) == 0 && IMFTopologyNode_GetOutput(source, 0, &node, &index) == MF_E_NOT_FOUND,
        "Clear lets every node go and breaks their links");
  IMFTopology_Release(other);
  IMFTopology_Release(topology);
  check(ref_count((IUnknown *)source) == 1 && ref_count((IUnknown *)output) == 1, "the released topologies hold no node any more");

  /* What flows through a node. */
  got = type;
  check(MFGetTopoNodeCurrentType(NULL, 0, TRUE, &got) == E_POINTER && !got, "MFGetTopoNodeCurrentType of no node is E_POINTER");
  check_hr(MFGetTopoNodeCurrentType(source, 0, TRUE, NULL), E_POINTER, "MFGetTopoNodeCurrentType without a place for the type is E_POINTER");
  check_hr(MFGetTopoNodeCurrentType(source, 0, TRUE, &got), MF_E_ATTRIBUTENOTFOUND, "a source node without a stream descriptor: MF_E_ATTRIBUTENOTFOUND");
  check_hr(MFGetTopoNodeCurrentType(source, 0, FALSE, &got), MF_E_INVALIDSTREAMNUMBER, "a source node has no input: MF_E_INVALIDSTREAMNUMBER");
  check_hr(MFGetTopoNodeCurrentType(source, 1, TRUE, &got), MF_E_INVALIDSTREAMNUMBER, "a source node has no output 1: MF_E_INVALIDSTREAMNUMBER");
  TestDescriptor *descriptor = descriptor_new(type, type2, NULL);
  IMFTopologyNode_SetUnknown(source, &MF_TOPONODE_STREAM_DESCRIPTOR, (IUnknown *)&descriptor->iface);
  check_hr(MFGetTopoNodeCurrentType(source, 0, TRUE, &got), MF_E_NOT_INITIALIZED, "a source node whose descriptor has no current type: the handler's error");
  IMFMediaTypeHandler_SetCurrentMediaType(&descriptor->handler->iface, type2);
  check(MFGetTopoNodeCurrentType(source, 0, TRUE, &got) == S_OK && got == type2, "a source node: the current type of its stream descriptor");
  if (got) IMFMediaType_Release(got);
  check_hr(MFGetTopoNodeCurrentType(output, 0, FALSE, &got), E_FAIL, "an output node without an object: E_FAIL");
  TestSink *sink = sink_new(type, NULL);
  IMFTopologyNode_SetObject(output, (IUnknown *)&sink->iface);
  check_hr(MFGetTopoNodeCurrentType(output, 0, TRUE, &got), MF_E_INVALIDSTREAMNUMBER, "an output node has no output: MF_E_INVALIDSTREAMNUMBER");
  IMFMediaTypeHandler_SetCurrentMediaType(&sink->handler->iface, type);
  check(MFGetTopoNodeCurrentType(output, 0, FALSE, &got) == S_OK && got == type, "an output node: the current type of its stream sink");
  if (got) IMFMediaType_Release(got);
  IMFTransform *copier = NULL;
  MFCreateSampleCopierMFT(&copier);
  IMFTopologyNode_SetObject(transform, (IUnknown *)copier);
  check_hr(MFGetTopoNodeCurrentType(transform, 0, FALSE, &got), MF_E_TRANSFORM_TYPE_NOT_SET, "a transform node whose transform has no type yet: the transform's error");
  IMFTransform_SetInputType(copier, 0, type, 0);
  check(MFGetTopoNodeCurrentType(transform, 0, FALSE, &got) == S_OK && same_type(got, type), "a transform node: the transform's current input type");
  if (got) IMFMediaType_Release(got);
  check_hr(MFGetTopoNodeCurrentType(transform, 0, TRUE, &got), MF_E_TRANSFORM_TYPE_NOT_SET, "... and its output type, which is not set");
  check_hr(MFGetTopoNodeCurrentType(transform, 1, FALSE, &got), MF_E_INVALIDSTREAMNUMBER, "... a stream the transform has not: MF_E_INVALIDSTREAMNUMBER");
  IMFTransform_Release(copier);
  node = new_node(MF_TOPOLOGY_TEE_NODE);
  check_hr(MFGetTopoNodeCurrentType(node, 0, FALSE, &got), MF_E_NOT_INITIALIZED, "a tee with nothing leading into it and no preferred type: MF_E_NOT_INITIALIZED");
  check_hr(MFGetTopoNodeCurrentType(node, 0, TRUE, &got), MF_E_INVALIDSTREAMNUMBER, "a tee without outputs has no output 0");
  IMFTopologyNode_SetInputPrefType(node, 0, type);
  IMFTopologyNode_ConnectOutput(node, 1, output, 0);
  check(MFGetTopoNodeCurrentType(node, 1, TRUE, &got) == S_OK && got == type, "a tee alone: its preferred input type, on every output");
  if (got) IMFMediaType_Release(got);
  IMFTopologyNode_ConnectOutput(source, 0, node, 0);
  check(MFGetTopoNodeCurrentType(node, 0, FALSE, &got) == S_OK && got == type2, "a tee behind a source: what the source gives");
  if (got) IMFMediaType_Release(got);
  IMFTopologyNode_DisconnectOutput(source, 0);
  IMFTopologyNode_DisconnectOutput(node, 1);
  IMFTopologyNode_Release(node);
}

/* ---- 2. The topology loader ---- */

static IMFStreamSink *g_grabber_stream;      /* the stream sink of a sample grabber for audio/PCM (made in main) */

typedef struct Graph {
  IMFTopology *topology;
  IMFTopologyNode *source, *output;
  TestDescriptor *descriptor;
} Graph;
/* A partial topology of one source node (with a descriptor of the given types) linked to one output node (with the given stream sink). */
static Graph graph_new(IMFMediaType *first, IMFMediaType *second, IMFMediaType *current, IUnknown *sink) {
  Graph g;
  MFCreateTopology(&g.topology);
  g.source = new_node(MF_TOPOLOGY_SOURCESTREAM_NODE);
  g.output = new_node(MF_TOPOLOGY_OUTPUT_NODE);
  g.descriptor = descriptor_new(first, second, current);
  IMFTopologyNode_SetUnknown(g.source, &MF_TOPONODE_STREAM_DESCRIPTOR, (IUnknown *)&g.descriptor->iface);
  if (sink) IMFTopologyNode_SetObject(g.output, sink);
  IMFTopology_AddNode(g.topology, g.source);
  IMFTopology_AddNode(g.topology, g.output);
  IMFTopologyNode_ConnectOutput(g.source, 0, g.output, 0);
  return g;
}
static void graph_free(Graph *g) {
  IMFTopology_Release(g->topology);
  IMFTopologyNode_Release(g->source);
  IMFTopologyNode_Release(g->output);
}
/* The node of a full topology that a partial topology's node became. */
static IMFTopologyNode *full_node(IMFTopology *full, IMFTopologyNode *partial) {
  IMFTopologyNode *node = NULL;
  IMFTopology_GetNodeByID(full, node_id(partial), &node);
  if (node) IMFTopologyNode_Release(node);      /* (the topology holds it) */
  return node;
}
/* The node behind output 0 of a node. */
static IMFTopologyNode *next_node(IMFTopologyNode *node) {
  IMFTopologyNode *next = NULL;
  DWORD input;
  if (node && SUCCEEDED(IMFTopologyNode_GetOutput(node, 0, &next, &input))) IMFTopologyNode_Release(next);
  return next;
}
static TestTransform *node_transform(IMFTopologyNode *node) {
  IUnknown *object = NULL;
  IMFTransform *transform = NULL;
  if (!node || FAILED(IMFTopologyNode_GetObject(node, &object))) return NULL;
  if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFTransform, (void **)&transform))) IMFTransform_Release(transform);
  IUnknown_Release(object);
  return transform && transform->lpVtbl == &transform_vtbl ? (TestTransform *)transform : NULL;
}
static UINT32 node_uint(IMFTopologyNode *node, REFGUID key) {
  UINT32 value = 0xdead;
  if (node) IMFTopologyNode_GetUINT32(node, key, &value);
  return value;
}
static HRESULT load(IMFTopoLoader *loader, IMFTopology *partial, IMFTopology **full) {
  if (*full) IMFTopology_Release(*full);
  *full = (IMFTopology *)(ULONG_PTR)0x1;
  const HRESULT hr = IMFTopoLoader_Load(loader, partial, full, NULL);
  if (FAILED(hr) && *full) {
    check(0, "a failed Load leaves no topology behind");
    *full = NULL;
  }
  return hr;
}

static void test_loader(void) {
  static const MFT_REGISTER_TYPE_INFO coded_audio = {{0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}},
                                                     {FOURCC4('T', 'D', 'E', 'C'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}};
  static const MFT_REGISTER_TYPE_INFO pcm_audio = {{0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}},
                                                   {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}};
  static const MFT_REGISTER_TYPE_INFO coded_video = {{0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}},
                                                     {FOURCC4('T', 'V', 'I', 'D'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}};
  static const MFT_REGISTER_TYPE_INFO nv12_video = {{0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}},
                                                    {FOURCC4('N', 'V', '1', '2'), 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}};
  IMFTopoLoader *loader = NULL;
  IMFTopology *full = NULL, *topology = NULL;
  IMFTopologyNode *node, *middle, *tee, *second;
  IMFMediaType *pcm44 = audio_type(&MFAudioFormat_PCM, 44100), *pcm48 = audio_type(&MFAudioFormat_PCM, 48000), *pcm22 = audio_type(&MFAudioFormat_PCM, 22050);
  IMFMediaType *coded = audio_type(&kCodedAudio, 44100), *unknown_coded = audio_type(&kOtherAudio, 44100), *got = NULL;
  IUnknown *unknown = NULL;
  TOPOID id = 0, full_id = 0;
  UINT32 value = 0;
  GUID guid;
  Graph g;
  HRESULT hr;
  for (int i = 0; i < kFactories; ++i) {
    g_factories[i].iface.lpVtbl = (IClassFactoryVtbl *)&factory_vtbl;
    g_factories[i].ref = 1;
    g_factories[i].kind = i;
  }

  check_hr(MFCreateTopoLoader(NULL), E_POINTER, "MFCreateTopoLoader without a place for the loader is E_POINTER");
  check_hr(MFCreateTopoLoader(&loader), S_OK, "MFCreateTopoLoader");
  if (!loader) return;
  check(IMFTopoLoader_QueryInterface(loader, &IID_IUnknown, (void **)&unknown) == S_OK && unknown == (IUnknown *)loader, "the loader answers to IUnknown");
  if (unknown) IUnknown_Release(unknown);
  check_hr(IMFTopoLoader_QueryInterface(loader, &IID_IMFTopology, (void **)&unknown), E_NOINTERFACE, "... and is not a topology");

  /* What it refuses to start on. */
  MFCreateTopology(&topology);
  check_hr(IMFTopoLoader_Load(loader, topology, NULL, NULL), E_POINTER, "Load without a place for the full topology is E_POINTER");
  check_hr(load(loader, NULL, &full), E_POINTER, "Load of no topology is E_POINTER");
  check_hr(load(loader, topology, &full), MF_E_TOPO_UNSUPPORTED, "Load of an empty topology is MF_E_TOPO_UNSUPPORTED");
  node = new_node(MF_TOPOLOGY_SOURCESTREAM_NODE);
  IMFTopology_AddNode(topology, node);
  check_hr(load(loader, topology, &full), MF_E_ATTRIBUTENOTFOUND, "a source node without a stream descriptor: MF_E_ATTRIBUTENOTFOUND");
  TestDescriptor *lone = descriptor_new(pcm44, NULL, pcm44);
  IMFTopologyNode_SetUnknown(node, &MF_TOPONODE_STREAM_DESCRIPTOR, (IUnknown *)&lone->iface);
  check_hr(load(loader, topology, &full), MF_E_TOPO_UNSUPPORTED, "a source node that leads nowhere: MF_E_TOPO_UNSUPPORTED");
  IMFTopologyNode_Release(node);
  IMFTopology_Release(topology);

  g = graph_new(pcm44, NULL, pcm44, NULL);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_UNSUPPORTED, "an output node without a stream sink: MF_E_TOPO_UNSUPPORTED");
  IMFActivate *activate = NULL;
  MFCreateTransformActivate(&activate);
  IMFTopologyNode_SetObject(g.output, (IUnknown *)activate);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_SINK_ACTIVATES_UNSUPPORTED, "an output node with an activation object: MF_E_TOPO_SINK_ACTIVATES_UNSUPPORTED");
  if (activate) IMFActivate_Release(activate);
  IMFTopologyNode_SetObject(g.output, (IUnknown *)g_grabber_stream);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_AS_OPTIONAL);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_INVALID_OPTIONAL_NODE, "an output node marked optional: MF_E_TOPO_INVALID_OPTIONAL_NODE");
  IMFTopologyNode_DeleteItem(g.output, &MF_TOPONODE_CONNECT_METHOD);
  IMFTopologyNode_DisconnectOutput(g.source, 0);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_UNSUPPORTED, "nodes that are not linked: MF_E_TOPO_UNSUPPORTED");
  IMFTopologyNode_ConnectOutput(g.source, 0, g.output, 0);

  /* A direct link: PCM into the sample grabber, which takes any PCM. */
  IMFTopology_SetUINT32(g.topology, &kUserKey, 404);
  IMFTopologyNode_SetUINT32(g.source, &kUserKey, 505);
  IMFTopology_GetTopologyID(g.topology, &id);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: a source of PCM linked to a sink for PCM");
  if (full) {
    IMFTopologyNode *f_source = full_node(full, g.source), *f_output = full_node(full, g.output);
    check(full != g.topology && IMFTopology_GetTopologyID(full, &full_id) == S_OK && full_id == id, "the full topology is another object with the identifier of the partial one");
    check(node_count(full) == 2 && f_source && f_output && f_source != g.source && f_output != g.output && linked(f_source, 0, f_output, 0),
          "... with a node for each node of the partial one, by the same identifiers, linked the same way");
    check(IMFTopology_GetUINT32(full, &kUserKey, &value) == S_OK && value == 404 && node_uint(f_source, &kUserKey) == 505, "... and the attributes of the topology and its nodes");
    check(IMFTopology_GetUINT32(full, &MF_TOPOLOGY_RESOLUTION_STATUS, &value) == S_OK && value == MF_TOPOLOGY_RESOLUTION_SUCCEEDED,
          "... and MF_TOPOLOGY_RESOLUTION_STATUS saying that nothing was left out");
    IMFMediaTypeHandler *handler = NULL;
    IMFStreamSink_GetMediaTypeHandler(g_grabber_stream, &handler);
    check(handler && IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && got == pcm44, "the sink's current type is the source's type");
    if (got) IMFMediaType_Release(got);
    if (handler) IMFMediaTypeHandler_Release(handler);
    check(MFGetTopoNodeCurrentType(f_source, 0, TRUE, &got) == S_OK && got == pcm44, "MFGetTopoNodeCurrentType of the full topology's source node");
    if (got) IMFMediaType_Release(got);
    check(IMFTopologyNode_GetObject(f_output, &unknown) == S_OK && unknown == (IUnknown *)g_grabber_stream, "the full topology's output node has the partial one's stream sink");
    if (unknown) IUnknown_Release(unknown);
  }
  graph_free(&g);

  /* Types that do not fit, and nothing registered that could help. */
  g = graph_new(coded, NULL, coded, (IUnknown *)g_grabber_stream);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "a coded source into a PCM sink, MF_CONNECT_DIRECT: the sink's MF_E_INVALIDMEDIATYPE");
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_ALLOW_CONVERTER);
  check_hr(load(loader, g.topology, &full), MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION,
           "... MF_CONNECT_ALLOW_CONVERTER, no converter: MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION");
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_ALLOW_DECODER);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_CODEC_NOT_FOUND, "... MF_CONNECT_ALLOW_DECODER, no decoder: MF_E_TOPO_CODEC_NOT_FOUND");
  check(node_uint(g.source, &MF_TOPONODE_ERRORCODE) == (UINT32)MF_E_TOPO_CODEC_NOT_FOUND &&
        IMFTopologyNode_GetGUID(g.source, &MF_TOPONODE_ERROR_MAJORTYPE, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Audio) &&
        IMFTopologyNode_GetGUID(g.source, &MF_TOPONODE_ERROR_SUBTYPE, &guid) == S_OK && IsEqualGUID(&guid, &kCodedAudio),
        "... and the source node says what failed: the error, the major type and the subtype");
  IMFTopologyNode_DeleteItem(g.output, &MF_TOPONODE_CONNECT_METHOD);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_CODEC_NOT_FOUND, "... no connect method at all is MF_CONNECT_ALLOW_DECODER");

  /* A decoder this program registers for its coded format. */
  check_hr(MFTRegisterLocal(&g_factories[kAudioDecoder].iface, &MFT_CATEGORY_AUDIO_DECODER, L"test decoder", MFT_ENUM_FLAG_SYNCMFT, 1, &coded_audio, 1, &pcm_audio), S_OK,
           "MFTRegisterLocal: an audio decoder for the coded format");
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_ALLOW_CONVERTER);
  check_hr(load(loader, g.topology, &full), MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION, "MF_CONNECT_ALLOW_CONVERTER does not let the decoder in");
  IMFTopologyNode_DeleteItem(g.output, &MF_TOPONODE_CONNECT_METHOD);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the coded source into the PCM sink, with the decoder between them");
  if (full) {
    IMFTopologyNode *f_source = full_node(full, g.source), *f_output = full_node(full, g.output);
    middle = next_node(f_source);
    TestTransform *decoder = node_transform(middle);
    MF_TOPOLOGY_TYPE kind = MF_TOPOLOGY_MAX;
    check(node_count(full) == 3 && middle && middle != f_output && IMFTopologyNode_GetNodeType(middle, &kind) == S_OK && kind == MF_TOPOLOGY_TRANSFORM_NODE &&
          linked(f_source, 0, middle, 0) && linked(middle, 0, f_output, 0), "the full topology has a transform node between the source and the sink");
    check(decoder && decoder == g_factories[kAudioDecoder].made, "... whose object is the decoder the class factory made");
    check(node_uint(middle, &MF_TOPONODE_DECODER) == 1 && IMFTopologyNode_GetGUID(middle, &MF_TOPONODE_TRANSFORM_OBJECTID, &guid) == S_OK &&
          IsEqualGUID(&guid, &kTestTransformClass), "... marked MF_TOPONODE_DECODER, with the class of the transform");
    if (decoder) {
      check(decoder->input == coded && decoder->output && audio_rate(decoder->output) == 44100, "the decoder's input type is the source's, its output type its PCM");
      IMFMediaTypeHandler *handler = NULL;
      IMFStreamSink_GetMediaTypeHandler(g_grabber_stream, &handler);
      check(handler && IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && got == decoder->output, "... which is the sink's current type");
      if (got) IMFMediaType_Release(got);
      if (handler) IMFMediaTypeHandler_Release(handler);
      check(MFGetTopoNodeCurrentType(middle, 0, FALSE, &got) == S_OK && got == coded, "MFGetTopoNodeCurrentType of the decoder node's input");
      if (got) IMFMediaType_Release(got);
    }
    check(node_count(g.topology) == 2 && linked(g.source, 0, g.output, 0), "the partial topology is as it was");
  }
  graph_free(&g);
  g = graph_new(unknown_coded, NULL, unknown_coded, (IUnknown *)g_grabber_stream);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_CODEC_NOT_FOUND, "another coded format, which the decoder does not take: MF_E_TOPO_CODEC_NOT_FOUND");
  graph_free(&g);

  /* A converter: PCM at 44100 Hz into a sink that takes 48000 Hz only. */
  TestSink *sink48 = sink_new(pcm48, NULL);
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)&sink48->iface);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_ALLOW_CONVERTER);
  check_hr(load(loader, g.topology, &full), MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION, "PCM of another rate, no converter registered yet");
  check_hr(MFTRegisterLocal(&g_factories[kAudioConverter].iface, &MFT_CATEGORY_AUDIO_EFFECT, L"test converter", MFT_ENUM_FLAG_SYNCMFT, 1, &pcm_audio, 1, &pcm_audio), S_OK,
           "MFTRegisterLocal: an audio converter");
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "MF_CONNECT_DIRECT does not let the converter in");
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_ALLOW_CONVERTER);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: MF_CONNECT_ALLOW_CONVERTER puts the converter between them");
  if (full) {
    middle = next_node(full_node(full, g.source));
    TestTransform *converter = node_transform(middle);
    check(node_count(full) == 3 && converter && converter == g_factories[kAudioConverter].made && linked(middle, 0, full_node(full, g.output), 0),
          "the full topology has the converter's node");
    check(IMFTopologyNode_GetItem(middle, &MF_TOPONODE_DECODER, NULL) == MF_E_ATTRIBUTENOTFOUND, "... which is not marked as a decoder");
    check(converter && converter->input == pcm44 && audio_rate(converter->output) == 48000 && audio_rate(sink48->handler->current) == 48000,
          "the converter takes the source's type and gives the sink 48000 Hz");
  }
  graph_free(&g);

  /* A decoder and a converter: the coded format into the 48000 Hz sink. */
  g = graph_new(coded, NULL, coded, (IUnknown *)&sink48->iface);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the coded source into the 48000 Hz sink");
  if (full) {
    middle = next_node(full_node(full, g.source));
    second = next_node(middle);
    check(node_count(full) == 4 && node_transform(middle) == g_factories[kAudioDecoder].made && node_transform(second) == g_factories[kAudioConverter].made &&
          next_node(second) == full_node(full, g.output), "the full topology has the decoder and then the converter");
    check(node_uint(middle, &MF_TOPONODE_DECODER) == 1 && node_uint(second, &MF_TOPONODE_DECODER) == 0xdead, "... the decoder marked, the converter not");
    check(node_transform(second) && audio_rate(node_transform(second)->input) == 44100 && audio_rate(sink48->handler->current) == 48000,
          "... the converter between the decoder's 44100 Hz and the sink's 48000 Hz");
  }
  graph_free(&g);

  /* Which of a source's types are tried. */
  g = graph_new(pcm22, pcm48, pcm22, (IUnknown *)&sink48->iface);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "the source's current type does not fit, and its other type is not tried");
  IMFTopology_SetUINT32(g.topology, &MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, 1);
  check_hr(load(loader, g.topology, &full), S_OK, "Load with MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES tries every type of the source");
  check(full && node_count(full) == 2 && g.descriptor->handler->current == pcm48, "... and makes the type that fits the source's current type");
  graph_free(&g);
  /* (all types directly first; or, for a source that asks for it, each type every way before the next) */
  g = graph_new(coded, pcm48, coded, (IUnknown *)&sink48->iface);
  IMFTopology_SetUINT32(g.topology, &MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, 1);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: a source of the coded format and of PCM, every type tried");
  check(full && node_count(full) == 2 && g.descriptor->handler->current == pcm48, "... the PCM type's direct link wins over a decoder for the first type");
  IMFTopologyNode_SetUINT32(g.source, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_RESOLVE_INDEPENDENT_OUTPUTTYPES);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the same with MF_CONNECT_RESOLVE_INDEPENDENT_OUTPUTTYPES on the source node");
  check(full && node_count(full) == 4 && g.descriptor->handler->current == coded, "... the first type is taken, with the decoder and converter it needs");
  graph_free(&g);

  /* A locked node keeps its type. */
  TestSink *locked = sink_new(pcm44, pcm48);
  IMFMediaTypeHandler_SetCurrentMediaType(&locked->handler->iface, pcm48);
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)&locked->iface);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_LOCKED, 1);
  IMFTopologyNode_SetUINT32(g.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "a locked sink whose current type is another one, though it could take the source's");
  IMFMediaTypeHandler_SetCurrentMediaType(&locked->handler->iface, pcm44);
  locked->handler->sets = 0;
  check(load(loader, g.topology, &full) == S_OK && locked->handler->sets == 0, "a locked sink whose current type is the source's: linked, and its type is not set again");
  graph_free(&g);

  /* The program's own transform between source and sink: the sample copier. */
  IMFTransform *copier = NULL;
  MFCreateSampleCopierMFT(&copier);
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)g_grabber_stream);
  middle = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  IMFTopologyNode_SetObject(middle, (IUnknown *)copier);
  IMFTopology_AddNode(g.topology, middle);
  IMFTopologyNode_ConnectOutput(g.source, 0, middle, 0);
  IMFTopologyNode_ConnectOutput(middle, 0, g.output, 0);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: source, the program's transform node (the sample copier), sink");
  if (full) {
    IMFTopologyNode *f_middle = full_node(full, middle);
    check(node_count(full) == 3 && linked(full_node(full, g.source), 0, f_middle, 0) && linked(f_middle, 0, full_node(full, g.output), 0), "the three nodes are linked");
    check(IMFTransform_GetInputCurrentType(copier, 0, &got) == S_OK && same_type(got, pcm44), "the transform's input type is set");
    if (got) IMFMediaType_Release(got);
    check(MFGetTopoNodeCurrentType(f_middle, 0, TRUE, &got) == S_OK && same_type(got, pcm44), "... and its output type");
    if (got) IMFMediaType_Release(got);
    check(IMFTopology_GetUINT32(full, &MF_TOPOLOGY_RESOLUTION_STATUS, &value) == S_OK && value == 0, "nothing was left out");
  }
  /* The same node as an optional one: it is kept when it fits. */
  IMFTopologyNode_SetUINT32(middle, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_AS_OPTIONAL);
  IMFTransform_SetInputType(copier, 0, NULL, 0);
  IMFTransform_SetOutputType(copier, 0, NULL, 0);
  check(load(loader, g.topology, &full) == S_OK && full && node_count(full) == 3 && linked(full_node(full, middle), 0, full_node(full, g.output), 0),
        "an optional transform node that fits is linked in");
  /* A transform node without an object: by its class (which nobody registered), or the transform of the previous full topology. */
  IMFTopologyNode_SetObject(middle, NULL);
  IMFTopologyNode_DeleteItem(middle, &MF_TOPONODE_CONNECT_METHOD);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_UNSUPPORTED, "a transform node with neither an object nor a class: MF_E_TOPO_UNSUPPORTED");
  IMFTopologyNode_SetGUID(middle, &MF_TOPONODE_TRANSFORM_OBJECTID, &kTestTransformClass);
  hr = load(loader, g.topology, &full);
  check(FAILED(hr) && hr != MF_E_TOPO_UNSUPPORTED, "a transform node with a class that is not registered: CoCreateInstance's error");
  {
    IMFTopology *previous = NULL, *reloaded = NULL;
    IMFTopologyNode *p_middle = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
    TestTransform *kept = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, pcm44, NULL);
    MFCreateTopology(&previous);
    IMFTopologyNode_SetTopoNodeID(p_middle, node_id(middle));
    IMFTopologyNode_SetObject(p_middle, (IUnknown *)&kept->iface);      /* (and with it the class, from IPersist) */
    IMFTopology_AddNode(previous, p_middle);
    check_hr(IMFTopoLoader_Load(loader, g.topology, &reloaded, previous), S_OK, "Load with the previous full topology, which has the node with its transform");
    check(reloaded && node_transform(full_node(reloaded, middle)) == kept && kept->input == pcm44 && kept->output == pcm44, "... takes that transform for the node, and sets its types");
    if (reloaded) IMFTopology_Release(reloaded);
    IMFTopology_Release(previous);
    IMFTopologyNode_Release(p_middle);
  }
  /* A transform node with an activation object (one MFTEnumEx gave for the registered decoder). */
  {
    IMFActivate **activates = NULL;
    UINT32 found = 0;
    Graph coded_graph = graph_new(coded, NULL, coded, (IUnknown *)g_grabber_stream);
    IMFTopologyNode *made = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
    MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT, &coded_audio, NULL, &activates, &found);
    check(found == 1, "MFTEnumEx finds the registered decoder");
    if (found) {
      IMFTopologyNode_SetObject(made, (IUnknown *)activates[0]);
      IMFTopologyNode_SetUINT32(coded_graph.output, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
      IMFTopology_AddNode(coded_graph.topology, made);
      IMFTopologyNode_ConnectOutput(coded_graph.source, 0, made, 0);
      IMFTopologyNode_ConnectOutput(made, 0, coded_graph.output, 0);
      const int before = g_factories[kAudioDecoder].count;
      check_hr(load(loader, coded_graph.topology, &full), S_OK, "Load: a transform node with an activation object");
      check(full && g_factories[kAudioDecoder].count == before + 1 && node_transform(full_node(full, made)) == g_factories[kAudioDecoder].made &&
            g_factories[kAudioDecoder].made->input == coded, "... activates it, and the node of the full topology has the transform");
      for (UINT32 i = 0; i < found; ++i) IMFActivate_Release(activates[i]);
    }
    CoTaskMemFree(activates);
    IMFTopologyNode_Release(made);
    graph_free(&coded_graph);
  }
  IMFTopologyNode_Release(middle);
  graph_free(&g);
  IMFTransform_Release(copier);

  /* An optional node that does not fit is left out. */
  TestTransform *misfit = transform_new(&MFMediaType_Audio, &kOtherAudio, pcm44, NULL);
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)g_grabber_stream);
  middle = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  IMFTopologyNode_SetObject(middle, (IUnknown *)&misfit->iface);
  IMFTopology_AddNode(g.topology, middle);
  IMFTopologyNode_ConnectOutput(g.source, 0, middle, 0);
  IMFTopologyNode_ConnectOutput(middle, 0, g.output, 0);
  IMFTopologyNode_SetUINT32(middle, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "a transform node that does not take the source's type: the transform's error");
  IMFTopologyNode_SetUINT32(middle, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_AS_OPTIONAL);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the same node marked MF_CONNECT_AS_OPTIONAL");
  if (full) {
    check(node_count(full) == 2 && !full_node(full, middle) && linked(full_node(full, g.source), 0, full_node(full, g.output), 0),
          "the full topology leaves the node out and links the source to the sink");
    check(IMFTopology_GetUINT32(full, &MF_TOPOLOGY_RESOLUTION_STATUS, &value) == S_OK && value == MF_OPTIONAL_NODE_REJECTED_MEDIA_TYPE,
          "... and MF_TOPOLOGY_RESOLUTION_STATUS says an optional node rejected the type");
  }
  /* An optional node needs one way in and one way out. */
  IMFTopologyNode_DisconnectOutput(middle, 0);
  IMFTopologyNode_ConnectOutput(g.source, 0, g.output, 0);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_INVALID_OPTIONAL_NODE, "an optional node that is not linked on both sides: MF_E_TOPO_INVALID_OPTIONAL_NODE");
  IMFTopologyNode_Release(middle);
  graph_free(&g);

  /* A tee with two branches; one of them optional. */
  TestSink *sink44 = sink_new(pcm44, NULL);
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)&sink44->iface);
  tee = new_node(MF_TOPOLOGY_TEE_NODE);
  second = new_node(MF_TOPOLOGY_OUTPUT_NODE);
  IMFTopologyNode_SetObject(second, (IUnknown *)g_grabber_stream);
  IMFTopology_AddNode(g.topology, tee);
  IMFTopology_AddNode(g.topology, second);
  IMFTopologyNode_ConnectOutput(g.source, 0, tee, 0);
  IMFTopologyNode_ConnectOutput(tee, 0, g.output, 0);
  IMFTopologyNode_ConnectOutput(tee, 1, second, 0);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: a source, a tee and two sinks");
  if (full) {
    IMFTopologyNode *f_tee = full_node(full, tee);
    check(node_count(full) == 4 && linked(full_node(full, g.source), 0, f_tee, 0) && linked(f_tee, 0, full_node(full, g.output), 0) &&
          linked(f_tee, 1, full_node(full, second), 0), "the tee is linked to the source and to both sinks");
    check(sink44->handler->current == pcm44 && f_tee && IMFTopologyNode_GetInputPrefType(f_tee, 0, &got) == S_OK && got == pcm44,
          "both sinks got the source's type, and the tee's node says what it carries");
    if (got) IMFMediaType_Release(got);
    check(MFGetTopoNodeCurrentType(f_tee, 1, TRUE, &got) == S_OK && got == pcm44, "MFGetTopoNodeCurrentType of the tee's second output");
    if (got) IMFMediaType_Release(got);
  }
  IMFTopologyNode_SetObject(second, (IUnknown *)&sink48->iface);
  IMFTopologyNode_SetUINT32(second, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT);
  check_hr(load(loader, g.topology, &full), MF_E_INVALIDMEDIATYPE, "a branch whose sink does not take the type fails the whole topology");
  IMFTopologyNode_SetUINT32(second, &MF_TOPONODE_CONNECT_METHOD, MF_CONNECT_DIRECT | MF_CONNECT_AS_OPTIONAL_BRANCH);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the same branch marked MF_CONNECT_AS_OPTIONAL_BRANCH");
  check(full && node_count(full) == 3 && !full_node(full, second) && linked(full_node(full, tee), 0, full_node(full, g.output), 0),
        "... the full topology has the other branch alone");
  IMFTopologyNode_Release(tee);
  IMFTopologyNode_Release(second);
  graph_free(&g);

  /* A loop: a transform whose second input waits for its own output. */
  TestTransform *two = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, pcm44, NULL), *back = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, pcm44, NULL);
  two->input_streams = 2;
  g = graph_new(pcm44, NULL, pcm44, (IUnknown *)g_grabber_stream);
  middle = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  second = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
  tee = new_node(MF_TOPOLOGY_TEE_NODE);
  IMFTopologyNode_SetObject(middle, (IUnknown *)&two->iface);
  IMFTopologyNode_SetObject(second, (IUnknown *)&back->iface);
  IMFTopology_AddNode(g.topology, middle);
  IMFTopology_AddNode(g.topology, second);
  IMFTopology_AddNode(g.topology, tee);
  IMFTopologyNode_ConnectOutput(g.source, 0, middle, 0);
  IMFTopologyNode_ConnectOutput(middle, 0, tee, 0);
  IMFTopologyNode_ConnectOutput(tee, 0, g.output, 0);
  IMFTopologyNode_ConnectOutput(tee, 1, second, 0);
  IMFTopologyNode_ConnectOutput(second, 0, middle, 1);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_LOOPS_IN_TOPOLOGY, "a topology with a loop: MF_E_TOPO_LOOPS_IN_TOPOLOGY");
  IMFTopology_Clear(g.topology);
  IMFTopologyNode_Release(middle);
  IMFTopologyNode_Release(second);
  IMFTopologyNode_Release(tee);
  graph_free(&g);

  /* A Direct3D-aware decoder in front of a sink with a device manager gets the manager before its types. */
  Thing manager;
  thing_init(&manager);
  IMFMediaType *coded_picture = video_type(&kCodedVideo, 320, 240), *nv12 = video_type(&MFVideoFormat_NV12, 320, 240);
  TestSink *video_sink = sink_new(nv12, NULL);
  video_sink->manager = &manager.iface;
  check_hr(MFTRegisterLocal(&g_factories[kVideoDecoder].iface, &MFT_CATEGORY_VIDEO_DECODER, L"test video decoder", MFT_ENUM_FLAG_SYNCMFT, 1, &coded_video, 1, &nv12_video),
           S_OK, "MFTRegisterLocal: a video decoder that is Direct3D-aware");
  g = graph_new(coded_picture, NULL, coded_picture, (IUnknown *)&video_sink->iface);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: coded video into a sink that has a Direct3D device manager");
  if (full) {
    middle = next_node(full_node(full, g.source));
    TestTransform *decoder = node_transform(middle);
    check(decoder && decoder == g_factories[kVideoDecoder].made && decoder->d3d_messages == 1 && decoder->d3d_manager == (ULONG_PTR)&manager.iface,
          "the decoder is sent MFT_MESSAGE_SET_D3D_MANAGER with the sink's manager");
    check(decoder && decoder->d3d_sequence < decoder->input_sequence, "... before its input type is set");
    check(node_uint(middle, &MF_TOPONODE_D3DAWARE) == 1 && node_uint(middle, &MF_TOPONODE_DECODER) == 1, "... and its node is marked MF_TOPONODE_D3DAWARE");
    check(video_sink->handler->current && same_type(video_sink->handler->current, nv12), "the sink's type is the decoder's NV12");
  }
  IMFTopology_SetUINT32(g.topology, &MF_TOPOLOGY_DXVA_MODE, 1);
  check_hr(load(loader, g.topology, &full), S_OK, "Load: the same with MF_TOPOLOGY_DXVA_MODE saying no acceleration");
  if (full) {
    middle = next_node(full_node(full, g.source));
    check(node_transform(middle) && node_transform(middle)->d3d_messages == 0 && node_uint(middle, &MF_TOPONODE_D3DAWARE) == 0xdead, "... the decoder is not given the manager");
  }
  graph_free(&g);

  check_hr(MFTUnregisterLocal(&g_factories[kAudioDecoder].iface), S_OK, "MFTUnregisterLocal: the audio decoder");
  check_hr(MFTUnregisterLocal(&g_factories[kAudioConverter].iface), S_OK, "MFTUnregisterLocal: the audio converter");
  check_hr(MFTUnregisterLocal(&g_factories[kVideoDecoder].iface), S_OK, "MFTUnregisterLocal: the video decoder");
  g = graph_new(coded, NULL, coded, (IUnknown *)g_grabber_stream);
  check_hr(load(loader, g.topology, &full), MF_E_TOPO_CODEC_NOT_FOUND, "with the decoder unregistered there is no codec again");
  graph_free(&g);
  if (full) IMFTopology_Release(full);
  IMFTopoLoader_Release(loader);
}

/* ---- 3. The presentation clock ---- */

enum { kStart = 1, kStop, kPause, kRestart, kRate };
typedef struct Note {
  int what;
  LONGLONG offset;
  float rate;
  LONG sequence;
  DWORD thread;
} Note;
/* A clock state sink that writes down what it is told. */
typedef struct StateSink {
  IMFClockStateSink iface;
  LONG ref;
  Note notes[32];
  LONG count;
  HANDLE event;
} StateSink;
static void sink_note(Note *notes, LONG *count, int what, LONGLONG offset, float rate) {
  const LONG index = InterlockedIncrement(count) - 1;
  if (index >= 32) return;
  notes[index].what = what;
  notes[index].offset = offset;
  notes[index].rate = rate;
  notes[index].sequence = InterlockedIncrement(&g_sequence);
  notes[index].thread = GetCurrentThreadId();
}
static HRESULT WINAPI state_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFClockStateSink) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFClockStateSink_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI state_AddRef(IMFClockStateSink *iface) { return (ULONG)InterlockedIncrement(&((StateSink *)iface)->ref); }
static ULONG WINAPI state_Release(IMFClockStateSink *iface) { return (ULONG)InterlockedDecrement(&((StateSink *)iface)->ref); }
static HRESULT state_note(IMFClockStateSink *iface, int what, LONGLONG offset, float rate) {
  StateSink *me = (StateSink *)iface;
  sink_note(me->notes, &me->count, what, offset, rate);
  SetEvent(me->event);
  return S_OK;
}
static HRESULT WINAPI state_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG offset) { return state_note(iface, kStart, offset, 0); }
static HRESULT WINAPI state_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) { return state_note(iface, kStop, 0, 0); }
static HRESULT WINAPI state_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) { return state_note(iface, kPause, 0, 0); }
static HRESULT WINAPI state_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) { return state_note(iface, kRestart, 0, 0); }
static HRESULT WINAPI state_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) { return state_note(iface, kRate, 0, rate); }
static const IMFClockStateSinkVtbl state_vtbl = {
  state_QueryInterface, state_AddRef, state_Release, state_OnClockStart, state_OnClockStop, state_OnClockPause, state_OnClockRestart, state_OnClockSetRate,
};
static void state_init(StateSink *sink) {
  memset(sink, 0, sizeof *sink);
  sink->iface.lpVtbl = (IMFClockStateSinkVtbl *)&state_vtbl;
  sink->ref = 1;
  sink->event = CreateEventW(NULL, FALSE, FALSE, NULL);
}
/* Waits until the sink has been told `count` things. */
static BOOL state_wait(StateSink *sink, LONG count) {
  for (int i = 0; i < 500 && sink->count < count; ++i) WaitForSingleObject(sink->event, 10);
  return sink->count >= count;
}

/* A time source: it counts the system's time from where it was started, at its rate, while it runs. */
typedef struct TimeSource {
  IMFPresentationTimeSource iface;
  IMFClockStateSink sink;
  LONG ref;
  DWORD characteristics;
  CRITICAL_SECTION cs;
  BOOL running;
  LONGLONG base;      /* the clock's time when it last changed */
  MFTIME since;      /* the system's time then */
  float rate;
  HRESULT refuse;      /* what the next state change is answered with, once */
  Note notes[32];
  LONG count;
} TimeSource;
#define SOURCE_OF_SINK(iface) OBJECT_OF(TimeSource, sink, iface)
static LONGLONG source_now(TimeSource *me) {
  EnterCriticalSection(&me->cs);
  LONGLONG now = me->base;
  if (me->running) now += (LONGLONG)((double)(MFGetSystemTime() - me->since) * me->rate);
  LeaveCriticalSection(&me->cs);
  return now;
}
static HRESULT WINAPI source_QueryInterface(IMFPresentationTimeSource *iface, REFIID riid, void **out) {
  TimeSource *me = (TimeSource *)iface;
  if (IsEqualGUID(riid, &IID_IMFPresentationTimeSource) || IsEqualGUID(riid, &IID_IMFClock) || IsEqualGUID(riid, &IID_IUnknown)) *out = iface;
  else if (IsEqualGUID(riid, &IID_IMFClockStateSink)) *out = &me->sink;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI source_AddRef(IMFPresentationTimeSource *iface) { return (ULONG)InterlockedIncrement(&((TimeSource *)iface)->ref); }
static ULONG WINAPI source_Release(IMFPresentationTimeSource *iface) { return (ULONG)InterlockedDecrement(&((TimeSource *)iface)->ref); }
static HRESULT WINAPI source_GetClockCharacteristics(IMFPresentationTimeSource *iface, DWORD *characteristics) {
  *characteristics = ((TimeSource *)iface)->characteristics;
  return S_OK;
}
static HRESULT WINAPI source_GetCorrelatedTime(IMFPresentationTimeSource *iface, DWORD reserved, LONGLONG *clock_time, MFTIME *system_time) {
  *clock_time = source_now((TimeSource *)iface);
  *system_time = MFGetSystemTime();
  return S_OK;
}
static HRESULT WINAPI source_GetContinuityKey(IMFPresentationTimeSource *iface, DWORD *key) {
  *key = 1234;
  return S_OK;
}
static HRESULT WINAPI source_GetState(IMFPresentationTimeSource *iface, DWORD reserved, MFCLOCK_STATE *state) {
  *state = ((TimeSource *)iface)->running ? MFCLOCK_STATE_RUNNING : MFCLOCK_STATE_STOPPED;
  return S_OK;
}
static HRESULT WINAPI source_GetProperties(IMFPresentationTimeSource *iface, MFCLOCK_PROPERTIES *properties) {
  memset(properties, 0, sizeof *properties);
  properties->qwClockFrequency = 10000000;
  properties->dwClockTolerance = 4321;
  return S_OK;
}
static HRESULT WINAPI source_GetUnderlyingClock(IMFPresentationTimeSource *iface, IMFClock **clock) {
  *clock = NULL;
  return MF_E_NO_CLOCK;
}
static const IMFPresentationTimeSourceVtbl source_vtbl = {
  source_QueryInterface, source_AddRef, source_Release, source_GetClockCharacteristics, source_GetCorrelatedTime, source_GetContinuityKey, source_GetState,
  source_GetProperties, source_GetUnderlyingClock,
};
static HRESULT WINAPI source_sink_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) { return source_QueryInterface(&SOURCE_OF_SINK(iface)->iface, riid, out); }
static ULONG WINAPI source_sink_AddRef(IMFClockStateSink *iface) { return (ULONG)InterlockedIncrement(&SOURCE_OF_SINK(iface)->ref); }
static ULONG WINAPI source_sink_Release(IMFClockStateSink *iface) { return (ULONG)InterlockedDecrement(&SOURCE_OF_SINK(iface)->ref); }
static HRESULT source_change(TimeSource *me, int what, LONGLONG offset, float rate) {
  if (FAILED(me->refuse)) {
    const HRESULT hr = me->refuse;
    me->refuse = S_OK;
    return hr;
  }
  if (what == kRate && rate == 0.0f) return MF_E_UNSUPPORTED_RATE;
  const LONGLONG now = source_now(me);
  EnterCriticalSection(&me->cs);
  me->since = MFGetSystemTime();
  me->base = what == kStop ? 0 : what == kStart && offset != PRESENTATION_CURRENT_POSITION ? offset : now;
  if (what == kRate) me->rate = rate;
  else me->running = what == kStart || what == kRestart;
  LeaveCriticalSection(&me->cs);
  sink_note(me->notes, &me->count, what, offset, rate);
  return S_OK;
}
static HRESULT WINAPI source_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG offset) { return source_change(SOURCE_OF_SINK(iface), kStart, offset, 0); }
static HRESULT WINAPI source_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) { return source_change(SOURCE_OF_SINK(iface), kStop, 0, 0); }
static HRESULT WINAPI source_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) { return source_change(SOURCE_OF_SINK(iface), kPause, 0, 0); }
static HRESULT WINAPI source_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) { return source_change(SOURCE_OF_SINK(iface), kRestart, 0, 0); }
static HRESULT WINAPI source_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) { return source_change(SOURCE_OF_SINK(iface), kRate, 0, rate); }
static const IMFClockStateSinkVtbl source_sink_vtbl = {
  source_sink_QueryInterface, source_sink_AddRef, source_sink_Release, source_OnClockStart, source_OnClockStop, source_OnClockPause, source_OnClockRestart,
  source_OnClockSetRate,
};
static TimeSource *source_new(void) {
  TimeSource *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFPresentationTimeSourceVtbl *)&source_vtbl;
  me->sink.lpVtbl = (IMFClockStateSinkVtbl *)&source_sink_vtbl;
  me->ref = 1;
  me->characteristics = MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ;
  me->rate = 1.0f;
  InitializeCriticalSection(&me->cs);
  return me;
}
static MFCLOCK_STATE clock_state(IMFPresentationClock *clock) {
  MFCLOCK_STATE state = (MFCLOCK_STATE)99;
  IMFPresentationClock_GetState(clock, 0, &state);
  return state;
}

static void test_clock(void) {
  IMFPresentationClock *clock = NULL;
  IMFRateControl *rate_control = NULL;
  IMFTimer *timer = NULL;
  IMFShutdown *shutdown = NULL;
  IMFGetService *service = NULL;
  IMFClock *plain = NULL;
  IMFPresentationTimeSource *got_source = NULL;
  IUnknown *unknown = NULL, *key = NULL, *key2 = NULL;
  TimeSource *source = source_new(), *coarse = source_new();
  StateSink first, second;
  Callback fired, fired2, fired3;
  MFCLOCK_PROPERTIES properties;
  MFSHUTDOWN_STATUS status = (MFSHUTDOWN_STATUS)99;
  MFCLOCK_STATE state = (MFCLOCK_STATE)99;
  MFTIME time = -1, system_time = -1;
  DWORD flags = 99;
  BOOL thin = TRUE;
  float rate = 0;
  state_init(&first);
  state_init(&second);
  callback_init(&fired);
  callback_init(&fired2);
  callback_init(&fired3);

  check_hr(MFCreatePresentationClock(NULL), E_POINTER, "MFCreatePresentationClock without a place for the clock is E_POINTER");
  check_hr(MFCreatePresentationClock(&clock), S_OK, "MFCreatePresentationClock");
  if (!clock) return;
  check(IMFPresentationClock_QueryInterface(clock, &IID_IMFRateControl, (void **)&rate_control) == S_OK &&
        IMFPresentationClock_QueryInterface(clock, &IID_IMFTimer, (void **)&timer) == S_OK &&
        IMFPresentationClock_QueryInterface(clock, &IID_IMFShutdown, (void **)&shutdown) == S_OK &&
        IMFPresentationClock_QueryInterface(clock, &IID_IMFGetService, (void **)&service) == S_OK &&
        IMFPresentationClock_QueryInterface(clock, &IID_IMFClock, (void **)&plain) == S_OK && plain == (IMFClock *)clock,
        "the clock is an IMFClock, an IMFRateControl, an IMFTimer, an IMFShutdown and an IMFGetService");
  if (!rate_control || !timer || !shutdown || !service) return;
  check(IMFTimer_QueryInterface(timer, &IID_IUnknown, (void **)&unknown) == S_OK && unknown == (IUnknown *)clock, "... one object, whichever interface is asked");
  if (unknown) IUnknown_Release(unknown);
  check_hr(IMFPresentationClock_QueryInterface(clock, &IID_IMFPresentationTimeSource, (void **)&unknown), E_NOINTERFACE, "... and no time source itself");

  /* Without a time source. */
  check(IMFPresentationClock_GetState(clock, 0, &state) == S_OK && state == MFCLOCK_STATE_INVALID, "a new clock's state is MFCLOCK_STATE_INVALID");
  check_hr(IMFPresentationClock_GetState(clock, 0, NULL), E_POINTER, "GetState(NULL) is E_POINTER");
  check_hr(IMFPresentationClock_GetTime(clock, &time), MF_E_CLOCK_NO_TIME_SOURCE, "GetTime without a time source is MF_E_CLOCK_NO_TIME_SOURCE");
  check_hr(IMFPresentationClock_GetTime(clock, NULL), E_POINTER, "GetTime(NULL) is E_POINTER");
  check_hr(IMFPresentationClock_GetProperties(clock, &properties), MF_E_CLOCK_NO_TIME_SOURCE, "GetProperties without a time source");
  check_hr(IMFPresentationClock_GetClockCharacteristics(clock, &flags), MF_E_CLOCK_NO_TIME_SOURCE, "GetClockCharacteristics without a time source");
  check_hr(IMFPresentationClock_GetCorrelatedTime(clock, 0, &time, &system_time), MF_E_CLOCK_NO_TIME_SOURCE, "GetCorrelatedTime without a time source");
  got_source = &source->iface;
  check(IMFPresentationClock_GetTimeSource(clock, &got_source) == MF_E_CLOCK_NO_TIME_SOURCE && !got_source, "GetTimeSource without a time source");
  check_hr(IMFPresentationClock_GetTimeSource(clock, NULL), E_INVALIDARG, "GetTimeSource(NULL) is E_INVALIDARG");
  check(IMFPresentationClock_GetContinuityKey(clock, &flags) == S_OK && flags == 0, "GetContinuityKey: 0");
  check_hr(IMFPresentationClock_Start(clock, 0), MF_E_CLOCK_NO_TIME_SOURCE, "Start without a time source is MF_E_CLOCK_NO_TIME_SOURCE");
  check_hr(IMFPresentationClock_Stop(clock), MF_E_CLOCK_NO_TIME_SOURCE, "Stop without a time source");
  check_hr(IMFPresentationClock_Pause(clock), MF_E_CLOCK_NO_TIME_SOURCE, "Pause without a time source");
  check_hr(IMFRateControl_SetRate(rate_control, FALSE, 2.0f), MF_E_CLOCK_NO_TIME_SOURCE, "SetRate without a time source");
  check(IMFRateControl_GetRate(rate_control, &thin, &rate) == S_OK && !thin && rate == 1.0f, "GetRate: 1.0, not thinned");
  check_hr(IMFRateControl_GetRate(rate_control, &thin, NULL), E_INVALIDARG, "GetRate without a place for the rate is E_INVALIDARG");
  check(IMFRateControl_GetRate(rate_control, NULL, &rate) == S_OK && rate == 1.0f, "GetRate without a place for the thinning flag");

  /* The time source. */
  check_hr(IMFPresentationClock_SetTimeSource(clock, NULL), E_INVALIDARG, "SetTimeSource(NULL) is E_INVALIDARG");
  coarse->characteristics = 0;
  check_hr(IMFPresentationClock_SetTimeSource(clock, &coarse->iface), MF_E_CLOCK_NOT_SIMPLE, "a time source that does not count in 100 ns units: MF_E_CLOCK_NOT_SIMPLE");
  check_hr(IMFPresentationClock_SetTimeSource(clock, &source->iface), S_OK, "SetTimeSource");
  check(IMFPresentationClock_GetTimeSource(clock, &got_source) == S_OK && got_source == &source->iface, "GetTimeSource gives it back");
  if (got_source) IMFPresentationTimeSource_Release(got_source);
  check(IMFPresentationClock_GetClockCharacteristics(clock, &flags) == S_OK && flags == MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ,
        "GetClockCharacteristics: the time source's");
  check(IMFPresentationClock_GetProperties(clock, &properties) == S_OK && properties.qwClockFrequency == 10000000 && properties.dwClockTolerance == 4321,
        "GetProperties: the time source's");
  check_hr(IMFPresentationClock_GetProperties(clock, NULL), E_POINTER, "GetProperties(NULL) is E_POINTER");
  check(IMFPresentationClock_GetTime(clock, &time) == S_OK && time == 0, "GetTime: the time source's time");
  check(clock_state(clock) == MFCLOCK_STATE_INVALID, "the state is still MFCLOCK_STATE_INVALID");

  /* Sinks. */
  check_hr(IMFPresentationClock_AddClockStateSink(clock, NULL), E_INVALIDARG, "AddClockStateSink(NULL) is E_INVALIDARG");
  check_hr(IMFPresentationClock_AddClockStateSink(clock, &first.iface), S_OK, "AddClockStateSink");
  check_hr(IMFPresentationClock_AddClockStateSink(clock, &first.iface), E_INVALIDARG, "AddClockStateSink of a sink that is added already is E_INVALIDARG");
  check_hr(IMFPresentationClock_AddClockStateSink(clock, &second.iface), S_OK, "AddClockStateSink of a second sink");
  check_hr(IMFPresentationClock_RemoveClockStateSink(clock, NULL), E_INVALIDARG, "RemoveClockStateSink(NULL) is E_INVALIDARG");

  /* The states, and what each change is allowed from. */
  check(IMFPresentationClock_Stop(clock) == S_OK && clock_state(clock) == MFCLOCK_STATE_STOPPED, "Stop from the invalid state");
  check(source->count == 1 && source->notes[0].what == kStop && source->notes[0].thread == GetCurrentThreadId(),
        "... the time source is told at once, on the caller's thread");
  check_hr(IMFPresentationClock_Stop(clock), MF_E_CLOCK_STATE_ALREADY_SET, "Stop when stopped is MF_E_CLOCK_STATE_ALREADY_SET");
  check_hr(IMFPresentationClock_Pause(clock), MF_E_INVALIDREQUEST, "Pause when stopped is MF_E_INVALIDREQUEST");
  check(source->count == 1, "... and neither reaches the time source");
  check(IMFPresentationClock_Start(clock, 5000000) == S_OK && clock_state(clock) == MFCLOCK_STATE_RUNNING, "Start at half a second");
  check(IMFPresentationClock_GetTime(clock, &time) == S_OK && time >= 5000000 && time < 5000000 + 20000000, "... GetTime counts from there");
  check(IMFPresentationClock_GetCorrelatedTime(clock, 0, &time, &system_time) == S_OK && time >= 5000000 && system_time > 0, "GetCorrelatedTime: the time source's");
  check_hr(IMFPresentationClock_GetCorrelatedTime(clock, 0, NULL, &system_time), E_POINTER, "GetCorrelatedTime(NULL) is E_POINTER");
  check(IMFPresentationClock_Start(clock, 0) == S_OK && clock_state(clock) == MFCLOCK_STATE_RUNNING, "Start when running starts at the new position");
  check(IMFPresentationClock_Pause(clock) == S_OK && clock_state(clock) == MFCLOCK_STATE_PAUSED, "Pause");
  check_hr(IMFPresentationClock_Pause(clock), MF_E_CLOCK_STATE_ALREADY_SET, "Pause when paused is MF_E_CLOCK_STATE_ALREADY_SET");
  check(IMFPresentationClock_Start(clock, PRESENTATION_CURRENT_POSITION) == S_OK && clock_state(clock) == MFCLOCK_STATE_RUNNING, "Start at the current position when paused");
  check(IMFPresentationClock_Pause(clock) == S_OK && IMFPresentationClock_Start(clock, 30000000) == S_OK, "Pause, then Start at a position");
  check(IMFRateControl_SetRate(rate_control, FALSE, 2.0f) == S_OK && IMFRateControl_GetRate(rate_control, &thin, &rate) == S_OK && rate == 2.0f && !thin, "SetRate(2.0)");
  check(IMFPresentationClock_Stop(clock) == S_OK && clock_state(clock) == MFCLOCK_STATE_STOPPED, "Stop");
  /* stop, start 0.5 s, start 0, pause, restart, pause, start 3 s, rate, stop */
  static const int expected[] = {kStop, kStart, kStart, kPause, kRestart, kPause, kStart, kRate, kStop};
  const LONG changes = sizeof expected / sizeof *expected;
  BOOL source_ok = source->count == changes;
  for (LONG i = 0; i < changes && source_ok; ++i) source_ok = source->notes[i].what == expected[i];
  check(source_ok && source->notes[1].offset == 5000000 && source->notes[6].offset == 30000000 && source->notes[7].rate == 2.0f,
        "the time source was told every change: a start at the current position of a paused clock as a restart");
  check(state_wait(&first, changes) && state_wait(&second, changes), "both sinks are told every change");
  BOOL order_ok = first.count == changes && second.count == changes, threads_ok = TRUE;
  for (LONG i = 0; i < changes && order_ok; ++i) {
    order_ok = first.notes[i].what == expected[i] && second.notes[i].what == expected[i] && source->notes[i].sequence < first.notes[i].sequence &&
               first.notes[i].sequence < second.notes[i].sequence && (i == 0 || second.notes[i - 1].sequence < first.notes[i].sequence);
    threads_ok = threads_ok && first.notes[i].thread != GetCurrentThreadId();
  }
  check(order_ok, "... each change after the time source, the first sink before the second, and all of one change before the next");
  check(threads_ok, "... on a work queue's thread, not the caller's");
  check(first.notes[1].offset == 5000000 && first.notes[7].rate == 2.0f, "... with the start's position and the rate");

  /* A time source that refuses. */
  source->refuse = MF_E_INVALIDREQUEST;
  check(IMFPresentationClock_Start(clock, 0) == MF_E_INVALIDREQUEST && clock_state(clock) == MFCLOCK_STATE_STOPPED, "a change the time source refuses fails, and the state stays");
  check_hr(IMFRateControl_SetRate(rate_control, TRUE, 1.0f), MF_E_THINNING_UNSUPPORTED, "SetRate with thinning is MF_E_THINNING_UNSUPPORTED");
  check(IMFRateControl_SetRate(rate_control, FALSE, 0.0f) == MF_E_UNSUPPORTED_RATE && IMFRateControl_GetRate(rate_control, NULL, &rate) == S_OK && rate == 2.0f,
        "a rate the time source cannot run at: its MF_E_UNSUPPORTED_RATE, and the rate stays");
  Sleep(50);
  check(first.count == changes && second.count == changes, "... and no sink hears of a change that did not happen");
  check_hr(IMFRateControl_SetRate(rate_control, FALSE, 1.0f), S_OK, "SetRate(1.0) on a stopped clock");
  check(state_wait(&first, changes + 1) && first.notes[changes].what == kRate && first.notes[changes].rate == 1.0f && clock_state(clock) == MFCLOCK_STATE_STOPPED,
        "... tells the sinks and leaves the state");
  check_hr(IMFPresentationClock_RemoveClockStateSink(clock, &second.iface), S_OK, "RemoveClockStateSink");
  check_hr(IMFPresentationClock_RemoveClockStateSink(clock, &second.iface), S_OK, "RemoveClockStateSink of a sink that is not there succeeds");
  state_wait(&second, changes + 1);
  const LONG second_count = second.count;
  check(IMFPresentationClock_Start(clock, 0) == S_OK && state_wait(&first, changes + 2) && first.notes[changes + 1].what == kStart, "Start: the sink that stayed is told");
  Sleep(50);
  check(second.count == second_count, "... the removed one is not");

  /* The rate service. */
  unknown = NULL;
  check(IMFGetService_GetService(service, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateControl, (void **)&unknown) == S_OK && unknown == (IUnknown *)rate_control,
        "GetService(MF_RATE_CONTROL_SERVICE): the rate control");
  if (unknown) IUnknown_Release(unknown);
  unknown = (IUnknown *)clock;
  check(IMFGetService_GetService(service, &MR_VIDEO_ACCELERATION_SERVICE, &IID_IMFRateControl, (void **)&unknown) == MF_E_UNSUPPORTED_SERVICE && !unknown,
        "GetService of another service is MF_E_UNSUPPORTED_SERVICE");
  check_hr(IMFGetService_GetService(service, &MF_RATE_CONTROL_SERVICE, &IID_IMFTopology, (void **)&unknown), E_NOINTERFACE, "GetService for an interface the clock has not");
  unknown = NULL;
  check(MFGetService((IUnknown *)clock, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateControl, (void **)&unknown) == S_OK && unknown == (IUnknown *)rate_control,
        "MFGetService asks the object's IMFGetService");
  if (unknown) IUnknown_Release(unknown);
  unknown = (IUnknown *)clock;
  check(MFGetService(NULL, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateControl, (void **)&unknown) == E_POINTER && !unknown, "MFGetService of no object is E_POINTER");
  check_hr(MFGetService((IUnknown *)&first.iface, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateControl, (void **)&unknown), E_NOINTERFACE,
           "MFGetService of an object without services is E_NOINTERFACE");

  /* Timers. (The clock runs, at rate 1, from 0.) */
  fired.clock = fired2.clock = fired3.clock = clock;
  check_hr(IMFTimer_SetTimer(timer, 0, 0, NULL, NULL, &key), E_POINTER, "SetTimer without a callback is E_POINTER");
  check_hr(IMFTimer_SetTimer(timer, 0x10, 0, &fired.iface, NULL, &key), E_INVALIDARG, "SetTimer with flags that do not exist is E_INVALIDARG");
  IMFPresentationClock_GetTime(clock, &time);
  const MFTIME due = time + 600000;
  check(IMFTimer_SetTimer(timer, 0, due, &fired.iface, (IUnknown *)&first.iface, &key) == S_OK && key, "SetTimer for 60 ms from now, by its presentation time");
  check(callback_wait(&fired, 5000) && fired.clock_time >= due && fired.state == (IUnknown *)&first.iface && fired.thread != GetCurrentThreadId(),
        "the callback runs when the clock has reached the time, with the state, on a work queue's thread");
  check_hr(IMFTimer_CancelTimer(timer, key), S_OK, "CancelTimer of a timer that has fired succeeds");
  check_hr(IMFTimer_CancelTimer(timer, NULL), E_POINTER, "CancelTimer(NULL) is E_POINTER");
  if (key) IUnknown_Release(key);
  IMFPresentationClock_GetTime(clock, &time);
  check(IMFTimer_SetTimer(timer, MFTIMER_RELATIVE, 400000, &fired.iface, NULL, NULL) == S_OK && callback_wait(&fired, 5000) && fired.clock_time >= time + 400000,
        "a relative timer, without a key, fires that long after it was set");
  check(IMFTimer_SetTimer(timer, MFTIMER_RELATIVE, 0, &fired.iface, NULL, NULL) == S_OK && callback_wait(&fired, 5000), "a timer for now fires at once");
  /* A cancelled timer never fires; one of a paused clock waits for the clock. */
  check(IMFTimer_SetTimer(timer, MFTIMER_RELATIVE, 1000000, &fired2.iface, NULL, &key2) == S_OK && IMFTimer_CancelTimer(timer, key2) == S_OK, "SetTimer and CancelTimer");
  if (key2) IUnknown_Release(key2);
  check(IMFTimer_SetTimer(timer, MFTIMER_RELATIVE, 1000000, &fired3.iface, NULL, NULL) == S_OK && IMFPresentationClock_Pause(clock) == S_OK, "SetTimer for 100 ms, then Pause");
  check(!callback_wait(&fired3, 400) && !fired2.invoked, "neither the cancelled timer nor the paused clock's timer fires");
  IMFPresentationClock_GetTime(clock, &time);
  check(IMFPresentationClock_Start(clock, PRESENTATION_CURRENT_POSITION) == S_OK && callback_wait(&fired3, 5000) && fired3.clock_time >= time,
        "the paused clock's timer fires after the clock runs again");
  /* A stopped clock: the timer is kept, and SetTimer says so. */
  IMFPresentationClock_Stop(clock);
  check_hr(IMFTimer_SetTimer(timer, 0, 300000, &fired.iface, NULL, NULL), MF_S_CLOCK_STOPPED, "SetTimer on a stopped clock is MF_S_CLOCK_STOPPED");
  check(!callback_wait(&fired, 200), "... and the timer does not fire while the clock is stopped");
  check(IMFPresentationClock_Start(clock, 0) == S_OK && callback_wait(&fired, 5000) && fired.clock_time >= 300000, "... but when the clock, started, reaches its time");
  /* At twice the rate the clock reaches a time in half the time. */
  IMFRateControl_SetRate(rate_control, FALSE, 2.0f);
  IMFPresentationClock_GetTime(clock, &time);
  const MFTIME system_before = MFGetSystemTime();
  check(IMFTimer_SetTimer(timer, 0, time + 8000000, &fired.iface, NULL, NULL) == S_OK && callback_wait(&fired, 5000) && fired.clock_time >= time + 8000000,
        "a timer 0.8 s of presentation time ahead, at rate 2.0, fires when the clock is there");
  check(MFGetSystemTime() - system_before < 7000000, "... which is well before 0.8 s of the system's time have passed");
  IMFRateControl_SetRate(rate_control, FALSE, 1.0f);
  /* Starting at another position makes a waiting timer wait anew. */
  check(IMFTimer_SetTimer(timer, 0, 600000000, &fired.iface, NULL, NULL) == S_OK && !callback_wait(&fired, 100) && IMFPresentationClock_Start(clock, 599000000) == S_OK &&
        callback_wait(&fired, 5000) && fired.clock_time >= 600000000, "a timer a minute ahead fires soon after the clock is started just before its time");

  /* Shutdown. */
  check_hr(IMFShutdown_GetShutdownStatus(shutdown, NULL), E_INVALIDARG, "GetShutdownStatus(NULL) is E_INVALIDARG");
  check_hr(IMFShutdown_GetShutdownStatus(shutdown, &status), MF_E_INVALIDREQUEST, "GetShutdownStatus before Shutdown is MF_E_INVALIDREQUEST");
  check(IMFTimer_SetTimer(timer, MFTIMER_RELATIVE, 2000000, &fired2.iface, NULL, NULL) == S_OK, "a timer set before the shutdown");
  const LONG source_refs = source->ref;
  check_hr(IMFShutdown_Shutdown(shutdown), S_OK, "Shutdown");
  check(IMFShutdown_GetShutdownStatus(shutdown, &status) == S_OK && status == MFSHUTDOWN_COMPLETED, "GetShutdownStatus: MFSHUTDOWN_COMPLETED");
  check(source->ref < source_refs, "the clock let go of its time source");
  check_hr(IMFPresentationClock_Start(clock, 0), MF_E_SHUTDOWN, "Start after Shutdown is MF_E_SHUTDOWN");
  check_hr(IMFPresentationClock_GetTime(clock, &time), MF_E_SHUTDOWN, "GetTime after Shutdown");
  check_hr(IMFPresentationClock_GetState(clock, 0, &state), MF_E_SHUTDOWN, "GetState after Shutdown");
  check_hr(IMFPresentationClock_SetTimeSource(clock, &source->iface), MF_E_SHUTDOWN, "SetTimeSource after Shutdown");
  check_hr(IMFPresentationClock_AddClockStateSink(clock, &second.iface), MF_E_SHUTDOWN, "AddClockStateSink after Shutdown");
  check_hr(IMFTimer_SetTimer(timer, 0, 0, &fired.iface, NULL, NULL), MF_E_SHUTDOWN, "SetTimer after Shutdown");
  check_hr(IMFRateControl_SetRate(rate_control, FALSE, 1.0f), MF_E_SHUTDOWN, "SetRate after Shutdown");
  check(!callback_wait(&fired2, 400) && !fired2.invoked, "the timer of the shut down clock never fires");
  check_hr(IMFShutdown_Shutdown(shutdown), S_OK, "Shutdown again");
  IMFClock_Release(plain);
  IMFGetService_Release(service);
  IMFShutdown_Release(shutdown);
  IMFTimer_Release(timer);
  IMFRateControl_Release(rate_control);
  check(IMFPresentationClock_Release(clock) == 0, "the clock's last reference");

  /* MFShutdownObject. */
  clock = NULL;
  MFCreatePresentationClock(&clock);
  check_hr(MFShutdownObject((IUnknown *)clock), S_OK, "MFShutdownObject of a clock");
  check_hr(IMFPresentationClock_GetTime(clock, &time), MF_E_SHUTDOWN, "... shuts it down");
  check_hr(MFShutdownObject((IUnknown *)&first.iface), S_OK, "MFShutdownObject of an object that cannot be shut down succeeds");
  check_hr(MFShutdownObject(NULL), S_OK, "MFShutdownObject(NULL) succeeds");
  IMFPresentationClock_Release(clock);
}

/* ---- 4. The sample copier ---- */

static IMFSample *sample_of(const BYTE *bytes, DWORD size, LONGLONG time, LONGLONG duration) {
  IMFSample *sample = NULL;
  IMFMediaBuffer *buffer = NULL;
  BYTE *data = NULL;
  MFCreateSample(&sample);
  MFCreateMemoryBuffer(size ? size : 1, &buffer);
  IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
  memcpy(data, bytes, size);
  IMFMediaBuffer_Unlock(buffer);
  IMFMediaBuffer_SetCurrentLength(buffer, size);
  IMFSample_AddBuffer(sample, buffer);
  IMFMediaBuffer_Release(buffer);
  if (time >= 0) IMFSample_SetSampleTime(sample, time);
  if (duration >= 0) IMFSample_SetSampleDuration(sample, duration);
  return sample;
}

static void test_copier(void) {
  static const BYTE bytes[] = "sixteen bytes!!", more[] = "and eight";
  IMFTransform *copier = NULL;
  IMFAttributes *attributes = NULL, *attributes2 = NULL;
  IMFMediaType *type = NULL, *got = NULL, *empty = NULL, *video = video_type(&MFVideoFormat_RGB32, 16, 16), *audio = audio_type(&MFAudioFormat_PCM, 44100);
  MFT_INPUT_STREAM_INFO input_info;
  MFT_OUTPUT_STREAM_INFO output_info;
  MFT_OUTPUT_DATA_BUFFER output;
  DWORD a = 9, b = 9, c = 9, d = 9, status = 99, flags = 0, length = 0;
  GUID guid;
  UINT32 value = 0;
  LONGLONG time = 0;
  BYTE *data = NULL;

  check_hr(MFCreateSampleCopierMFT(NULL), E_POINTER, "MFCreateSampleCopierMFT without a place for the transform is E_POINTER");
  check_hr(MFCreateSampleCopierMFT(&copier), S_OK, "MFCreateSampleCopierMFT");
  if (!copier) return;
  check(IMFTransform_GetStreamLimits(copier, &a, &b, &c, &d) == S_OK && a == 1 && b == 1 && c == 1 && d == 1, "GetStreamLimits: one input, one output");
  check(IMFTransform_GetStreamCount(copier, &a, &b) == S_OK && a == 1 && b == 1, "GetStreamCount: one and one");
  check_hr(IMFTransform_GetStreamIDs(copier, 1, &a, 1, &b), E_NOTIMPL, "GetStreamIDs is E_NOTIMPL: the streams are numbered from zero");
  check(IMFTransform_GetAttributes(copier, &attributes) == S_OK && IMFTransform_GetAttributes(copier, &attributes2) == S_OK && attributes && attributes == attributes2 &&
        IMFAttributes_GetCount(attributes, &value) == S_OK && value == 0, "GetAttributes: one empty store");
  if (attributes) IMFAttributes_Release(attributes);
  if (attributes2) IMFAttributes_Release(attributes2);
  check_hr(IMFTransform_GetInputStreamAttributes(copier, 0, &attributes), E_NOTIMPL, "GetInputStreamAttributes is E_NOTIMPL");
  check_hr(IMFTransform_GetOutputStreamAttributes(copier, 0, &attributes), E_NOTIMPL, "GetOutputStreamAttributes is E_NOTIMPL");
  check_hr(IMFTransform_DeleteInputStream(copier, 0), E_NOTIMPL, "DeleteInputStream is E_NOTIMPL");
  check_hr(IMFTransform_AddInputStreams(copier, 1, &a), E_NOTIMPL, "AddInputStreams is E_NOTIMPL");
  check_hr(IMFTransform_SetOutputBounds(copier, 0, 0), E_NOTIMPL, "SetOutputBounds is E_NOTIMPL");
  check_hr(IMFTransform_ProcessEvent(copier, 0, NULL), E_NOTIMPL, "ProcessEvent is E_NOTIMPL");

  /* Types. */
  check(IMFTransform_GetInputAvailableType(copier, 0, 0, &type) == S_OK && type && IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &guid) == S_OK &&
        IsEqualGUID(&guid, &MFMediaType_Video) && IMFMediaType_GetCount(type, &value) == S_OK && value == 1, "the first input type: video, nothing more said");
  if (type) IMFMediaType_Release(type);
  check(IMFTransform_GetInputAvailableType(copier, 0, 1, &type) == S_OK && type && IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &guid) == S_OK &&
        IsEqualGUID(&guid, &MFMediaType_Audio), "the second input type: audio");
  if (type) IMFMediaType_Release(type);
  check_hr(IMFTransform_GetInputAvailableType(copier, 0, 2, &type), MF_E_NO_MORE_TYPES, "there is no third input type");
  check_hr(IMFTransform_GetInputAvailableType(copier, 1, 0, &type), MF_E_INVALIDSTREAMNUMBER, "input stream 1 does not exist");
  check_hr(IMFTransform_GetOutputAvailableType(copier, 0, 0, &type), MF_E_TRANSFORM_TYPE_NOT_SET, "no output type before a type is set");
  check_hr(IMFTransform_GetOutputAvailableType(copier, 0, 1, &type), MF_E_NO_MORE_TYPES, "... and never a second one");
  check_hr(IMFTransform_GetInputCurrentType(copier, 0, &type), MF_E_TRANSFORM_TYPE_NOT_SET, "GetInputCurrentType before a type is set");
  check_hr(IMFTransform_GetOutputCurrentType(copier, 0, &type), MF_E_TRANSFORM_TYPE_NOT_SET, "GetOutputCurrentType before a type is set");
  check_hr(IMFTransform_GetInputStatus(copier, 0, &status), MF_E_TRANSFORM_TYPE_NOT_SET, "GetInputStatus before a type is set");
  check_hr(IMFTransform_GetOutputStatus(copier, &status), MF_E_TRANSFORM_TYPE_NOT_SET, "GetOutputStatus before a type is set");
  MFCreateMediaType(&empty);
  check_hr(IMFTransform_SetOutputType(copier, 0, empty, 0), MF_E_ATTRIBUTENOTFOUND, "an empty type is not one: MF_E_ATTRIBUTENOTFOUND");
  IMFMediaType_SetGUID(empty, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(empty, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
  check_hr(IMFTransform_SetOutputType(copier, 0, empty, 0), MF_E_ATTRIBUTENOTFOUND, "a video type without a frame size does not say its buffer size");
  check_hr(IMFTransform_SetOutputType(copier, 1, video, 0), MF_E_INVALIDSTREAMNUMBER, "output stream 1 does not exist");
  check(IMFTransform_SetOutputType(copier, 0, video, MFT_SET_TYPE_TEST_ONLY) == S_OK && IMFTransform_GetOutputCurrentType(copier, 0, &type) == MF_E_TRANSFORM_TYPE_NOT_SET,
        "testing a type does not set it");
  check_hr(IMFTransform_SetOutputType(copier, 0, video, 0), S_OK, "SetOutputType: 16 by 16 RGB32");
  check(IMFTransform_GetOutputStreamInfo(copier, 0, &output_info) == S_OK && output_info.cbSize == 16 * 16 * 4 && output_info.dwFlags == 0,
        "GetOutputStreamInfo: a frame's size, and the caller brings the samples");
  check(IMFTransform_GetInputStreamInfo(copier, 0, &input_info) == S_OK && input_info.cbSize == 16 * 16 * 4, "GetInputStreamInfo: a frame's size");
  check_hr(IMFTransform_GetInputStreamInfo(copier, 1, &input_info), MF_E_INVALIDSTREAMNUMBER, "GetInputStreamInfo of stream 1");
  check(IMFTransform_GetOutputCurrentType(copier, 0, &got) == S_OK && got != video && same_type(got, video), "GetOutputCurrentType: a copy of the type");
  if (got) IMFMediaType_Release(got);
  check_hr(IMFTransform_GetInputCurrentType(copier, 0, &got), MF_E_TRANSFORM_TYPE_NOT_SET, "the input has no type yet");
  check(IMFTransform_GetOutputAvailableType(copier, 0, 0, &got) == S_OK && same_type(got, video), "the one available output type is the type that is set");
  if (got) IMFMediaType_Release(got);
  check_hr(IMFTransform_SetInputType(copier, 0, audio, 0), MF_E_INVALIDMEDIATYPE, "the input takes no other type than the output's");
  check_hr(IMFTransform_SetInputType(copier, 0, video, 0), S_OK, "SetInputType of the same type");
  check(IMFTransform_GetInputStatus(copier, 0, &status) == S_OK && status == MFT_INPUT_STATUS_ACCEPT_DATA, "GetInputStatus: it takes a sample");
  check(IMFTransform_GetOutputStatus(copier, &status) == S_OK && status == 0, "GetOutputStatus: none is ready");
  /* Both types taken away, the copier takes another type. */
  check(IMFTransform_SetInputType(copier, 0, NULL, 0) == S_OK && IMFTransform_SetOutputType(copier, 0, NULL, 0) == S_OK &&
        IMFTransform_GetOutputAvailableType(copier, 0, 0, &got) == MF_E_TRANSFORM_TYPE_NOT_SET, "null types take the types away");
  check(IMFTransform_SetInputType(copier, 0, audio, 0) == S_OK && IMFTransform_SetOutputType(copier, 0, audio, 0) == S_OK &&
        IMFTransform_GetInputStreamInfo(copier, 0, &input_info) == S_OK && input_info.cbSize == 4, "an audio type: the buffer size is a block");

  /* Samples. */
  IMFSample *in = sample_of(bytes, 16, 1234567, 7654321), *out = sample_of(bytes, 0, -1, -1), *small = NULL;
  IMFMediaBuffer *buffer = NULL, *extra = NULL;
  MFCreateMemoryBuffer(64, &buffer);
  IMFSample_RemoveAllBuffers(out);
  IMFSample_AddBuffer(out, buffer);
  MFCreateMemoryBuffer(16, &extra);
  IMFMediaBuffer_Lock(extra, &data, NULL, NULL);
  memcpy(data, more, 9);
  IMFMediaBuffer_Unlock(extra);
  IMFMediaBuffer_SetCurrentLength(extra, 9);
  IMFSample_AddBuffer(in, extra);
  IMFSample_SetSampleFlags(in, 0x55);
  IMFSample_SetUINT32(in, &kUserKey, 808);
  memset(&output, 0, sizeof output);
  output.pSample = out;
  check_hr(IMFTransform_ProcessOutput(copier, 0, 1, &output, &status), MF_E_TRANSFORM_NEED_MORE_INPUT, "ProcessOutput with nothing put in: MF_E_TRANSFORM_NEED_MORE_INPUT");
  check_hr(IMFTransform_ProcessInput(copier, 1, in, 0), MF_E_INVALIDSTREAMNUMBER, "ProcessInput on stream 1");
  check_hr(IMFTransform_ProcessInput(copier, 0, NULL, 0), E_POINTER, "ProcessInput of no sample is E_POINTER");
  check_hr(IMFTransform_ProcessInput(copier, 0, in, 0), S_OK, "ProcessInput");
  check_hr(IMFTransform_ProcessInput(copier, 0, in, 0), MF_E_NOTACCEPTING, "a second ProcessInput: MF_E_NOTACCEPTING");
  check(IMFTransform_GetInputStatus(copier, 0, &status) == S_OK && status == 0, "GetInputStatus: it takes no sample now");
  check(IMFTransform_GetOutputStatus(copier, &status) == S_OK && status == MFT_OUTPUT_STATUS_SAMPLE_READY, "GetOutputStatus: a sample is ready");
  check(IMFTransform_ProcessMessage(copier, MFT_MESSAGE_COMMAND_FLUSH, 0) == S_OK && IMFTransform_ProcessOutput(copier, 0, 1, &output, &status) == MF_E_TRANSFORM_NEED_MORE_INPUT,
        "a flush drops the sample");
  /* (an output buffer that is too small fails the copy and keeps the sample) */
  small = sample_of(bytes, 4, -1, -1);
  output.pSample = small;
  check(IMFTransform_ProcessInput(copier, 0, in, 0) == S_OK && FAILED(IMFTransform_ProcessOutput(copier, 0, 1, &output, &status)) &&
        IMFTransform_GetOutputStatus(copier, &status) == S_OK && status == MFT_OUTPUT_STATUS_SAMPLE_READY, "an output sample that is too small fails, and the input sample stays");
  output.pSample = out;
  check_hr(IMFTransform_ProcessOutput(copier, 0, 1, &output, &status), S_OK, "ProcessOutput into a sample with a large enough buffer");
  check(IMFSample_GetSampleTime(out, &time) == S_OK && time == 1234567 && IMFSample_GetSampleDuration(out, &time) == S_OK && time == 7654321, "the time and the duration are copied");
  check(IMFSample_GetSampleFlags(out, &flags) == S_OK && flags == 0x55 && IMFSample_GetUINT32(out, &kUserKey, &value) == S_OK && value == 808,
        "... the flags and the attributes");
  check(IMFMediaBuffer_GetCurrentLength(buffer, &length) == S_OK && length == 25 && IMFMediaBuffer_Lock(buffer, &data, NULL, NULL) == S_OK && !memcmp(data, bytes, 16) &&
        !memcmp(data + 16, more, 9), "... and the data of both input buffers, in the one output buffer");
  IMFMediaBuffer_Unlock(buffer);
  check_hr(IMFTransform_ProcessOutput(copier, 0, 1, &output, &status), MF_E_TRANSFORM_NEED_MORE_INPUT, "the sample is given out once");
  check_hr(IMFTransform_ProcessOutput(copier, 0, 2, &output, &status), E_INVALIDARG, "ProcessOutput for two streams is E_INVALIDARG");
  check_hr(IMFTransform_ProcessMessage(copier, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), S_OK, "any other message succeeds");
  IMFSample_Release(in);
  IMFSample_Release(out);
  IMFSample_Release(small);
  IMFMediaBuffer_Release(buffer);
  IMFMediaBuffer_Release(extra);
  IMFMediaType_Release(empty);
  check(IMFTransform_Release(copier) == 0, "the copier's last reference");
}

/* ---- 5. The sample grabber sink ---- */

typedef struct Grab {
  IMFSampleGrabberSinkCallback2 iface;
  LONG ref;
  BOOL extended;      /* answers to IMFSampleGrabberSinkCallback2 */
  HANDLE event;      /* set for every sample */
  LONG samples, extended_samples, starts, stops, pauses, restarts, rates, clocks, shutdowns;
  IMFPresentationClock *clock;      /* the last OnSetPresentationClock */
  HRESULT refuse_clock;
  LONGLONG start_offset;
  float rate;
  GUID major;
  DWORD flags, size, thread;
  LONGLONG time, duration, clock_time;
  BYTE data[64];
  UINT32 attribute;
} Grab;
static HRESULT WINAPI grab_QueryInterface(IMFSampleGrabberSinkCallback2 *iface, REFIID riid, void **out) {
  Grab *me = (Grab *)iface;
  if (IsEqualGUID(riid, &IID_IMFSampleGrabberSinkCallback) || IsEqualGUID(riid, &IID_IMFClockStateSink) || IsEqualGUID(riid, &IID_IUnknown) ||
      (me->extended && IsEqualGUID(riid, &IID_IMFSampleGrabberSinkCallback2))) {
    *out = iface;
    InterlockedIncrement(&me->ref);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI grab_AddRef(IMFSampleGrabberSinkCallback2 *iface) { return (ULONG)InterlockedIncrement(&((Grab *)iface)->ref); }
static ULONG WINAPI grab_Release(IMFSampleGrabberSinkCallback2 *iface) { return (ULONG)InterlockedDecrement(&((Grab *)iface)->ref); }
static HRESULT WINAPI grab_OnClockStart(IMFSampleGrabberSinkCallback2 *iface, MFTIME system_time, LONGLONG offset) {
  ((Grab *)iface)->start_offset = offset;
  InterlockedIncrement(&((Grab *)iface)->starts);
  return S_OK;
}
static HRESULT WINAPI grab_OnClockStop(IMFSampleGrabberSinkCallback2 *iface, MFTIME system_time) {
  InterlockedIncrement(&((Grab *)iface)->stops);
  return S_OK;
}
static HRESULT WINAPI grab_OnClockPause(IMFSampleGrabberSinkCallback2 *iface, MFTIME system_time) {
  InterlockedIncrement(&((Grab *)iface)->pauses);
  return S_OK;
}
static HRESULT WINAPI grab_OnClockRestart(IMFSampleGrabberSinkCallback2 *iface, MFTIME system_time) {
  InterlockedIncrement(&((Grab *)iface)->restarts);
  return S_OK;
}
static HRESULT WINAPI grab_OnClockSetRate(IMFSampleGrabberSinkCallback2 *iface, MFTIME system_time, float rate) {
  ((Grab *)iface)->rate = rate;
  InterlockedIncrement(&((Grab *)iface)->rates);
  return S_OK;
}
static HRESULT WINAPI grab_OnSetPresentationClock(IMFSampleGrabberSinkCallback2 *iface, IMFPresentationClock *clock) {
  Grab *me = (Grab *)iface;
  if (FAILED(me->refuse_clock)) return me->refuse_clock;
  me->clock = clock;
  InterlockedIncrement(&me->clocks);
  return S_OK;
}
static HRESULT WINAPI grab_OnProcessSample(IMFSampleGrabberSinkCallback2 *iface, REFGUID major, DWORD flags, LONGLONG time, LONGLONG duration, const BYTE *data,
                                           DWORD size) {
  Grab *me = (Grab *)iface;
  me->major = *major;
  me->flags = flags;
  me->time = time;
  me->duration = duration;
  me->size = size;
  me->thread = GetCurrentThreadId();
  memcpy(me->data, data, size < sizeof me->data ? size : sizeof me->data);
  if (me->clock) IMFPresentationClock_GetTime(me->clock, &me->clock_time);
  InterlockedIncrement(&me->samples);
  SetEvent(me->event);
  return S_OK;
}
static HRESULT WINAPI grab_OnShutdown(IMFSampleGrabberSinkCallback2 *iface) {
  InterlockedIncrement(&((Grab *)iface)->shutdowns);
  return S_OK;
}
static HRESULT WINAPI grab_OnProcessSampleEx(IMFSampleGrabberSinkCallback2 *iface, REFGUID major, DWORD flags, LONGLONG time, LONGLONG duration, const BYTE *data,
                                             DWORD size, IMFAttributes *attributes) {
  Grab *me = (Grab *)iface;
  me->attribute = 0;
  if (attributes) IMFAttributes_GetUINT32(attributes, &kUserKey, &me->attribute);
  InterlockedIncrement(&me->extended_samples);
  return grab_OnProcessSample(iface, major, flags, time, duration, data, size);
}
static const IMFSampleGrabberSinkCallback2Vtbl grab_vtbl = {
  grab_QueryInterface, grab_AddRef, grab_Release, grab_OnClockStart, grab_OnClockStop, grab_OnClockPause, grab_OnClockRestart, grab_OnClockSetRate,
  grab_OnSetPresentationClock, grab_OnProcessSample, grab_OnShutdown, grab_OnProcessSampleEx,
};
static void grab_init(Grab *grab, BOOL extended) {
  memset(grab, 0, sizeof *grab);
  grab->iface.lpVtbl = &grab_vtbl;
  grab->ref = 1;
  grab->extended = extended;
  grab->event = CreateEventW(NULL, FALSE, FALSE, NULL);
}
static BOOL grab_wait(Grab *grab, DWORD ms) { return WaitForSingleObject(grab->event, ms) == WAIT_OBJECT_0; }

/* The next event of a stream sink, waiting up to two seconds for it; MEUnknown if none comes. */
static MediaEventType next_event(IMFStreamSink *stream, HRESULT *status, PROPVARIANT *value) {
  IMFMediaEvent *event = NULL;
  MediaEventType type = MEUnknown;
  for (int i = 0; i < 400; ++i) {
    if (IMFStreamSink_GetEvent(stream, MF_EVENT_FLAG_NO_WAIT, &event) == S_OK) break;
    Sleep(5);
  }
  if (!event) return MEUnknown;
  IMFMediaEvent_GetType(event, &type);
  if (status) IMFMediaEvent_GetStatus(event, status);
  if (value) IMFMediaEvent_GetValue(event, value);
  IMFMediaEvent_Release(event);
  return type;
}
/* The next event that is not a request for a sample (how many of those are outstanding depends on what was flushed and dropped before). */
static MediaEventType next_state_event(IMFStreamSink *stream, HRESULT *status, PROPVARIANT *value) {
  MediaEventType type;
  while ((type = next_event(stream, status, value)) == MEStreamSinkRequestSample) {}
  return type;
}
/* Whether the stream sink has no event waiting (after a moment for one to come). */
static BOOL no_event(IMFStreamSink *stream) {
  IMFMediaEvent *event = NULL;
  Sleep(60);
  const HRESULT hr = IMFStreamSink_GetEvent(stream, MF_EVENT_FLAG_NO_WAIT, &event);
  if (event) IMFMediaEvent_Release(event);
  return hr == MF_E_NO_EVENTS_AVAILABLE;
}
static int count_requests(IMFStreamSink *stream, int expected) {
  int count = 0;
  while (count < expected && next_event(stream, NULL, NULL) == MEStreamSinkRequestSample) ++count;
  return count;
}

static void test_grabber(void) {
  static const BYTE bytes[] = "0123456789abcdef", more[] = "ghij";
  IMFMediaType *partial = NULL, *pcm = audio_type(&MFAudioFormat_PCM, 44100), *pcm48 = audio_type(&MFAudioFormat_PCM, 48000), *coded = audio_type(&kCodedAudio, 44100);
  IMFMediaType *got = NULL;
  IMFActivate *activate = NULL;
  IMFMediaSink *sink = NULL, *sink2 = NULL;
  IMFStreamSink *stream = NULL, *stream2 = NULL;
  IMFMediaTypeHandler *handler = NULL;
  IMFClockStateSink *clock_sink = NULL;
  IMFMediaEventGenerator *events = NULL;
  IMFRateSupport *rates = NULL;
  IMFPresentationClock *clock = NULL, *got_clock = NULL;
  IMFAttributes *attributes = NULL;
  IMFMediaEvent *event = NULL;
  IUnknown *unknown = NULL;
  TimeSource *source = source_new();
  Grab grab, grab2;
  PROPVARIANT value, context;
  HRESULT status = E_FAIL;
  DWORD flags = 99, count = 99, id = 99;
  UINT32 number = 0;
  GUID guid;
  float rate = 1;
  MFTIME time = 0;
  grab_init(&grab, FALSE);
  grab_init(&grab2, TRUE);
  MFCreateMediaType(&partial);
  IMFMediaType_SetGUID(partial, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  IMFMediaType_SetGUID(partial, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);

  activate = (IMFActivate *)&grab;
  check(MFCreateSampleGrabberSinkActivate(NULL, (IMFSampleGrabberSinkCallback *)&grab.iface, &activate) == E_POINTER && !activate,
        "MFCreateSampleGrabberSinkActivate without a media type is E_POINTER");
  check_hr(MFCreateSampleGrabberSinkActivate(partial, NULL, &activate), E_POINTER, "... without a callback");
  check_hr(MFCreateSampleGrabberSinkActivate(partial, (IMFSampleGrabberSinkCallback *)&grab.iface, NULL), E_POINTER, "... without a place for the activation object");
  check_hr(MFCreateSampleGrabberSinkActivate(partial, (IMFSampleGrabberSinkCallback *)&grab.iface, &activate), S_OK, "MFCreateSampleGrabberSinkActivate");
  if (!activate) return;
  check(IMFActivate_QueryInterface(activate, &IID_IMFAttributes, (void **)&attributes) == S_OK && attributes == (IMFAttributes *)activate &&
        IMFActivate_GetCount(activate, &number) == S_OK && number == 0, "the activation object is an attribute store, empty at first");
  if (attributes) IMFAttributes_Release(attributes);
  check_hr(IMFActivate_SetUINT64(activate, &MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET, 500000), S_OK, "the program sets MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET (50 ms)");
  check_hr(IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, NULL), E_POINTER, "ActivateObject without a place for the object is E_POINTER");
  check_hr(IMFActivate_ActivateObject(activate, &IID_IMFTopology, (void **)&unknown), E_NOINTERFACE, "ActivateObject for an interface the sink has not");
  check_hr(IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, (void **)&sink), S_OK, "ActivateObject makes the media sink");
  check(IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, (void **)&sink2) == S_OK && sink2 == sink, "... and gives the same one each time");
  if (sink2) IMFMediaSink_Release(sink2);
  if (!sink) return;
  /* Detached, the sink lives on and the activation object makes another. */
  sink2 = NULL;
  check(IMFActivate_DetachObject(activate) == S_OK && IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, (void **)&sink2) == S_OK && sink2 && sink2 != sink &&
        IMFMediaSink_GetCharacteristics(sink, &flags) == S_OK, "DetachObject: the next ActivateObject makes a new sink, and the old one is not shut down");
  check(IMFActivate_ShutdownObject(activate) == S_OK && sink2 && IMFMediaSink_GetCharacteristics(sink2, &flags) == MF_E_SHUTDOWN && grab.shutdowns == 1,
        "ShutdownObject shuts the sink down (and the callback hears it)");
  if (sink2) IMFMediaSink_Release(sink2);

  /* The sink. */
  check(IMFMediaSink_GetCharacteristics(sink, &flags) == S_OK && flags == MEDIASINK_FIXED_STREAMS, "GetCharacteristics: MEDIASINK_FIXED_STREAMS");
  check(IMFMediaSink_QueryInterface(sink, &IID_IMFClockStateSink, (void **)&clock_sink) == S_OK && IMFMediaSink_QueryInterface(sink, &IID_IMFMediaEventGenerator, (void **)&events) == S_OK,
        "the sink is an IMFClockStateSink and an IMFMediaEventGenerator");
  stream = (IMFStreamSink *)&grab;
  check(IMFMediaSink_AddStreamSink(sink, 1, pcm, &stream) == MF_E_STREAMSINKS_FIXED && !stream, "AddStreamSink: MF_E_STREAMSINKS_FIXED");
  check_hr(IMFMediaSink_RemoveStreamSink(sink, 0), MF_E_STREAMSINKS_FIXED, "RemoveStreamSink: MF_E_STREAMSINKS_FIXED");
  check(IMFMediaSink_GetStreamSinkCount(sink, &count) == S_OK && count == 1, "GetStreamSinkCount: 1");
  check_hr(IMFMediaSink_GetStreamSinkByIndex(sink, 1, &stream), MF_E_INVALIDINDEX, "GetStreamSinkByIndex(1) is MF_E_INVALIDINDEX");
  check_hr(IMFMediaSink_GetStreamSinkById(sink, 1, &stream), MF_E_INVALIDSTREAMNUMBER, "GetStreamSinkById(1) is MF_E_INVALIDSTREAMNUMBER");
  check_hr(IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream), S_OK, "GetStreamSinkByIndex(0)");
  check(IMFMediaSink_GetStreamSinkById(sink, 0, &stream2) == S_OK && stream2 == stream, "GetStreamSinkById(0): the same stream");
  if (stream2) IMFStreamSink_Release(stream2);
  if (!stream) return;
  got_clock = (IMFPresentationClock *)&grab;
  check(IMFMediaSink_GetPresentationClock(sink, &got_clock) == MF_E_NO_CLOCK && !got_clock, "GetPresentationClock before one is set: MF_E_NO_CLOCK");
  check(MFGetService((IUnknown *)sink, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateSupport, (void **)&rates) == S_OK && rates, "the sink's rate service: IMFRateSupport");
  if (rates) {
    check(IMFRateSupport_GetSlowestRate(rates, MFRATE_FORWARD, FALSE, &rate) == S_OK && rate == 0.0f, "GetSlowestRate: 0");
    check(IMFRateSupport_GetFastestRate(rates, MFRATE_FORWARD, TRUE, &rate) == S_OK && rate > 1e38f, "GetFastestRate forward: the largest number");
    check(IMFRateSupport_GetFastestRate(rates, MFRATE_REVERSE, FALSE, &rate) == S_OK && rate < -1e38f, "GetFastestRate in reverse: the largest negative number");
    rate = 0;
    check(IMFRateSupport_IsRateSupported(rates, TRUE, -3.5f, &rate) == S_OK && rate == -3.5f && IMFRateSupport_IsRateSupported(rates, FALSE, 8.0f, NULL) == S_OK,
          "IsRateSupported: any rate, which is its own nearest");
    IMFRateSupport_Release(rates);
  }
  check_hr(MFGetService((IUnknown *)sink, &MR_VIDEO_ACCELERATION_SERVICE, &IID_IMFRateSupport, (void **)&unknown), MF_E_UNSUPPORTED_SERVICE, "the sink has no other service");

  /* The stream and its type handler. */
  check(IMFStreamSink_GetIdentifier(stream, &id) == S_OK && id == 0, "the stream's identifier is 0");
  check(IMFStreamSink_GetMediaSink(stream, &sink2) == S_OK && sink2 == sink, "GetMediaSink: the sink");
  if (sink2) IMFMediaSink_Release(sink2);
  check_hr(IMFStreamSink_GetMediaTypeHandler(stream, NULL), E_POINTER, "GetMediaTypeHandler(NULL) is E_POINTER");
  check_hr(IMFStreamSink_GetMediaTypeHandler(stream, &handler), S_OK, "GetMediaTypeHandler");
  if (!handler) return;
  check(IMFStreamSink_QueryInterface(stream, &IID_IMFMediaTypeHandler, (void **)&unknown) == S_OK && unknown == (IUnknown *)handler, "... which the stream also answers to");
  if (unknown) IUnknown_Release(unknown);
  check(IMFMediaTypeHandler_GetMediaTypeCount(handler, &count) == S_OK && count == 1, "the handler lists one type");
  check(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 0, &got) == S_OK && got && got != partial && same_type(got, partial), "... a copy of the type the sink was made for");
  if (got) IMFMediaType_Release(got);
  check_hr(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 1, &got), MF_E_NO_MORE_TYPES, "... and no second one");
  check(IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && same_type(got, partial), "the current type is that type at first");
  if (got) IMFMediaType_Release(got);
  check(IMFMediaTypeHandler_GetMajorType(handler, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Audio), "GetMajorType: audio");
  got = pcm;
  check(IMFMediaTypeHandler_IsMediaTypeSupported(handler, pcm, &got) == S_OK && !got, "a full PCM type is supported: it says all that the sink's type says");
  check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, pcm48, NULL), S_OK, "... at any rate");
  check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, coded, NULL), MF_E_INVALIDMEDIATYPE, "another subtype is MF_E_INVALIDMEDIATYPE");
  check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, NULL, NULL), E_POINTER, "IsMediaTypeSupported(NULL) is E_POINTER");
  check_hr(IMFMediaTypeHandler_SetCurrentMediaType(handler, coded), MF_E_INVALIDMEDIATYPE, "SetCurrentMediaType of a type that is not supported");
  check_hr(IMFMediaTypeHandler_SetCurrentMediaType(handler, NULL), E_POINTER, "SetCurrentMediaType(NULL) is E_POINTER");
  check(IMFMediaTypeHandler_SetCurrentMediaType(handler, pcm) == S_OK && IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && got == pcm,
        "SetCurrentMediaType of a supported type makes it the current one");
  if (got) IMFMediaType_Release(got);

  /* On a clock. */
  MFCreatePresentationClock(&clock);
  IMFPresentationClock_SetTimeSource(clock, &source->iface);
  grab.refuse_clock = E_ACCESSDENIED;
  check(IMFMediaSink_SetPresentationClock(sink, clock) == E_ACCESSDENIED && IMFMediaSink_GetPresentationClock(sink, &got_clock) == MF_E_NO_CLOCK,
        "a clock the callback refuses is not set");
  grab.refuse_clock = S_OK;
  check(IMFMediaSink_SetPresentationClock(sink, clock) == S_OK && grab.clock == clock && grab.clocks == 1, "SetPresentationClock: the callback hears of the clock");
  check(IMFMediaSink_GetPresentationClock(sink, &got_clock) == S_OK && got_clock == clock, "GetPresentationClock gives it back");
  if (got_clock) IMFPresentationClock_Release(got_clock);
  IMFSample *sample = sample_of(bytes, 16, 0, 333);
  check(IMFStreamSink_ProcessSample(stream, sample) == S_OK && !grab_wait(&grab, 100), "a sample for a stopped sink is dropped");
  check_hr(IMFStreamSink_ProcessSample(stream, NULL), S_OK, "ProcessSample of no sample succeeds");
  check(no_event(stream), "the stream has no event before the clock starts");
  check_hr(IMFPresentationClock_Start(clock, 0), S_OK, "the clock starts");
  check(next_event(stream, &status, NULL) == MEStreamSinkStarted && status == S_OK, "the stream says MEStreamSinkStarted");
  check(count_requests(stream, 4) == 4 && no_event(stream), "... and asks for four samples");
  check(grab.starts == 1 && grab.start_offset == 0, "the callback's OnClockStart");
  /* A sample is due at its time plus the offset: 0 + 50 ms. */
  IMFSample_SetSampleFlags(sample, 0x21);
  check_hr(IMFStreamSink_ProcessSample(stream, sample), S_OK, "ProcessSample: a sample for time 0");
  check(grab_wait(&grab, 5000) && grab.samples == 1, "the callback gets the sample");
  check(grab.clock_time >= 500000, "... when the clock has reached its time plus the sample time offset");
  check(grab.time == 0 && grab.duration == 333 && grab.flags == 0x21 && grab.size == 16 && !memcmp(grab.data, bytes, 16) && IsEqualGUID(&grab.major, &MFMediaType_Audio),
        "... with its time, duration, flags and data, and the major type");
  check(grab.thread != GetCurrentThreadId(), "... on a work queue's thread");
  check(next_event(stream, NULL, NULL) == MEStreamSinkRequestSample && no_event(stream), "the stream asks for one more sample");
  IMFSample_Release(sample);
  sample = sample_of(bytes, 4, -1, 10);
  check_hr(IMFStreamSink_ProcessSample(stream, sample), MF_E_NO_SAMPLE_TIMESTAMP, "a sample without a time: MF_E_NO_SAMPLE_TIMESTAMP");
  IMFSample_Release(sample);
  /* Markers. */
  PropVariantInit(&context);
  context.vt = VT_UI4;
  context.ulVal = 7;
  PropVariantInit(&value);
  check(IMFStreamSink_PlaceMarker(stream, MFSTREAMSINK_MARKER_DEFAULT, NULL, &context) == S_OK && next_event(stream, &status, &value) == MEStreamSinkMarker &&
        status == S_OK && value.vt == VT_UI4 && value.ulVal == 7, "a marker with no sample before it is answered at once, with its context value");
  PropVariantClear(&value);
  sample = sample_of(bytes, 16, 36000000000ll, 1);      /* (an hour ahead) */
  check_hr(IMFStreamSink_ProcessSample(stream, sample), S_OK, "ProcessSample: a sample for an hour ahead");
  IMFSample_Release(sample);
  context.ulVal = 8;
  check(IMFStreamSink_PlaceMarker(stream, MFSTREAMSINK_MARKER_ENDOFSEGMENT, NULL, &context) == S_OK && no_event(stream), "a marker behind a waiting sample waits too");
  check(IMFStreamSink_PlaceMarker(stream, MFSTREAMSINK_MARKER_TICK, NULL, NULL) == S_OK && no_event(stream), "... and one without a context value");
  check(IMFStreamSink_Flush(stream) == S_OK && next_event(stream, &status, &value) == MEStreamSinkMarker && status == E_ABORT && value.vt == VT_UI4 && value.ulVal == 8,
        "Flush: the first marker is answered with E_ABORT");
  PropVariantClear(&value);
  check(next_event(stream, &status, &value) == MEStreamSinkMarker && status == E_ABORT && value.vt == VT_EMPTY && no_event(stream), "... and the second, in order");
  check(grab.samples == 1, "... and the flushed sample never reaches the callback");
  /* Pause, restart, rate, a waiting sample across a pause, stop. */
  IMFPresentationClock_GetTime(clock, &time);
  sample = sample_of(more, 4, time + 1500000, 5);
  check(IMFStreamSink_ProcessSample(stream, sample) == S_OK && IMFPresentationClock_Pause(clock) == S_OK, "a sample for 150 ms ahead, then the clock pauses");
  IMFSample_Release(sample);
  check(next_event(stream, &status, NULL) == MEStreamSinkPaused && grab.pauses == 1, "the stream says MEStreamSinkPaused, and the callback's OnClockPause");
  check(!grab_wait(&grab, 400), "the sample waits while the clock is paused");
  check_hr(IMFPresentationClock_Start(clock, PRESENTATION_CURRENT_POSITION), S_OK, "the clock runs again");
  check(next_event(stream, NULL, NULL) == MEStreamSinkStarted, "the stream says MEStreamSinkStarted again");
  check(grab_wait(&grab, 5000) && grab.samples == 2 && grab.size == 4 && !memcmp(grab.data, more, 4) && grab.restarts == 1 && grab.starts == 1,
        "the sample arrives, and the callback heard OnClockRestart");
  check(next_event(stream, NULL, NULL) == MEStreamSinkRequestSample, "... and one more sample is asked for");
  IMFRateControl *rate_control = NULL;
  IMFPresentationClock_QueryInterface(clock, &IID_IMFRateControl, (void **)&rate_control);
  check(IMFRateControl_SetRate(rate_control, FALSE, 1.5f) == S_OK && next_state_event(stream, NULL, NULL) == MEStreamSinkRateChanged && grab.rates == 1 && grab.rate == 1.5f,
        "a new rate: MEStreamSinkRateChanged and the callback's OnClockSetRate");
  IMFRateControl_Release(rate_control);
  check(IMFPresentationClock_Stop(clock) == S_OK && next_state_event(stream, NULL, NULL) == MEStreamSinkStopped && grab.stops == 1,
        "the clock stops: MEStreamSinkStopped and the callback's OnClockStop");
  /* The stream's own events, and the sink's. */
  PropVariantInit(&value);
  check(IMFStreamSink_QueueEvent(stream, MEExtendedType, &kUserKey, S_FALSE, NULL) == S_OK && next_state_event(stream, &status, NULL) == MEExtendedType && status == S_FALSE,
        "QueueEvent on the stream, GetEvent gives it");
  check(IMFMediaEventGenerator_QueueEvent(events, MEExtendedType, &kUserKey, S_OK, NULL) == S_OK &&
        IMFMediaEventGenerator_GetEvent(events, MF_EVENT_FLAG_NO_WAIT, &event) == S_OK && event, "QueueEvent on the sink, its own GetEvent gives it");
  if (event) IMFMediaEvent_Release(event);
  check_hr(IMFMediaEventGenerator_GetEvent(events, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_NO_EVENTS_AVAILABLE, "... and the sink has no other event");

  /* Shutdown. */
  check(IMFMediaSink_Shutdown(sink) == S_OK && grab.shutdowns == 2, "Shutdown: the callback's OnShutdown");
  check_hr(IMFMediaSink_Shutdown(sink), MF_E_SHUTDOWN, "Shutdown again is MF_E_SHUTDOWN");
  check_hr(IMFMediaSink_GetCharacteristics(sink, &flags), MF_E_SHUTDOWN, "GetCharacteristics after Shutdown");
  check_hr(IMFMediaSink_GetStreamSinkCount(sink, &count), MF_E_SHUTDOWN, "GetStreamSinkCount after Shutdown");
  check_hr(IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream2), MF_E_SHUTDOWN, "GetStreamSinkByIndex after Shutdown");
  check_hr(IMFMediaSink_AddStreamSink(sink, 1, pcm, &stream2), MF_E_SHUTDOWN, "AddStreamSink after Shutdown");
  check_hr(IMFMediaSink_SetPresentationClock(sink, NULL), MF_E_SHUTDOWN, "SetPresentationClock after Shutdown");
  check_hr(IMFMediaSink_GetPresentationClock(sink, &got_clock), MF_E_SHUTDOWN, "GetPresentationClock after Shutdown");
  check_hr(IMFClockStateSink_OnClockStart(clock_sink, 0, 0), MF_E_SHUTDOWN, "OnClockStart after Shutdown");
  check_hr(IMFStreamSink_GetIdentifier(stream, &id), MF_E_STREAMSINK_REMOVED, "the stream is gone: GetIdentifier is MF_E_STREAMSINK_REMOVED");
  check_hr(IMFStreamSink_GetMediaSink(stream, &sink2), MF_E_STREAMSINK_REMOVED, "... GetMediaSink");
  check_hr(IMFStreamSink_GetMediaTypeHandler(stream, &handler), MF_E_STREAMSINK_REMOVED, "... GetMediaTypeHandler");
  sample = sample_of(bytes, 4, 0, 0);
  check_hr(IMFStreamSink_ProcessSample(stream, sample), MF_E_STREAMSINK_REMOVED, "... ProcessSample");
  IMFSample_Release(sample);
  check_hr(IMFStreamSink_PlaceMarker(stream, MFSTREAMSINK_MARKER_DEFAULT, NULL, NULL), MF_E_STREAMSINK_REMOVED, "... PlaceMarker");
  check_hr(IMFStreamSink_Flush(stream), MF_E_STREAMSINK_REMOVED, "... Flush");
  check_hr(IMFStreamSink_GetEvent(stream, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_SHUTDOWN, "... and its event queue is shut down");
  handler = NULL;
  IMFStreamSink_QueryInterface(stream, &IID_IMFMediaTypeHandler, (void **)&handler);
  check(handler && IMFMediaTypeHandler_GetMediaTypeCount(handler, &count) == MF_E_STREAMSINK_REMOVED &&
        IMFMediaTypeHandler_IsMediaTypeSupported(handler, pcm, NULL) == MF_E_STREAMSINK_REMOVED &&
        IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == MF_E_STREAMSINK_REMOVED, "... as is its type handler");
  if (handler) IMFMediaTypeHandler_Release(handler);
  const LONG starts = grab.starts;
  check(IMFPresentationClock_Start(clock, 0) == S_OK && (Sleep(100), grab.starts == starts), "the clock no longer tells the sink that was shut down");
  IMFPresentationClock_Stop(clock);
  IMFClockStateSink_Release(clock_sink);
  IMFMediaEventGenerator_Release(events);
  IMFStreamSink_Release(stream);
  IMFMediaSink_Release(sink);
  IMFActivate_Release(activate);

  /* Without the clock: every sample goes to the callback as it arrives. The callback is one that takes the sample's attributes. */
  activate = NULL;
  sink = NULL;
  stream = NULL;
  MFCreateSampleGrabberSinkActivate(partial, (IMFSampleGrabberSinkCallback *)&grab2.iface, &activate);
  IMFActivate_SetUINT32(activate, &MF_SAMPLEGRABBERSINK_IGNORE_CLOCK, 1);
  check(IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, (void **)&sink) == S_OK && sink && IMFMediaSink_GetCharacteristics(sink, &flags) == S_OK &&
        flags == (MEDIASINK_FIXED_STREAMS | MEDIASINK_RATELESS), "with MF_SAMPLEGRABBERSINK_IGNORE_CLOCK the sink is rateless");
  if (sink) {
    IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream);
    IMFMediaSink_QueryInterface(sink, &IID_IMFClockStateSink, (void **)&clock_sink);
    check(IMFClockStateSink_OnClockStart(clock_sink, 0, 1234) == S_OK && grab2.starts == 1 && grab2.start_offset == 1234 &&
          next_event(stream, NULL, NULL) == MEStreamSinkStarted && count_requests(stream, 4) == 4, "told to start, it says so and asks for four samples");
    sample = sample_of(bytes, 16, 99, -1);
    IMFMediaBuffer *extra = NULL;
    BYTE *data = NULL;
    MFCreateMemoryBuffer(8, &extra);
    IMFMediaBuffer_Lock(extra, &data, NULL, NULL);
    memcpy(data, more, 4);
    IMFMediaBuffer_Unlock(extra);
    IMFMediaBuffer_SetCurrentLength(extra, 4);
    IMFSample_AddBuffer(sample, extra);
    IMFMediaBuffer_Release(extra);
    IMFSample_SetUINT32(sample, &kUserKey, 606);
    check(IMFStreamSink_ProcessSample(stream, sample) == S_OK && grab2.samples == 1 && grab2.thread == GetCurrentThreadId(),
          "ProcessSample hands the sample to the callback before it returns");
    check(grab2.extended_samples == 1 && grab2.attribute == 606, "... through OnProcessSampleEx, with the sample's attributes");
    check(grab2.size == 20 && !memcmp(grab2.data, bytes, 16) && !memcmp(grab2.data + 16, more, 4) && grab2.time == 99 && grab2.duration == 0,
          "... the two buffers as one block, and a duration of zero for a sample that has none");
    check(next_event(stream, NULL, NULL) == MEStreamSinkRequestSample, "... and asks for the next sample");
    check(IMFClockStateSink_OnClockPause(clock_sink, 0) == S_OK && next_event(stream, NULL, NULL) == MEStreamSinkPaused && grab2.pauses == 1, "told to pause, it says so");
    check(IMFClockStateSink_OnClockRestart(clock_sink, 0) == S_OK && next_event(stream, NULL, NULL) == MEStreamSinkStarted && grab2.restarts == 1, "... and to restart");
    check(IMFClockStateSink_OnClockSetRate(clock_sink, 0, 2.0f) == S_OK && next_event(stream, NULL, NULL) == MEStreamSinkRateChanged && grab2.rate == 2.0f, "... and of a rate");
    check(IMFClockStateSink_OnClockStop(clock_sink, 0) == S_OK && next_event(stream, NULL, NULL) == MEStreamSinkStopped && grab2.stops == 1, "... and to stop");
    check(IMFClockStateSink_OnClockPause(clock_sink, 0) == S_OK && no_event(stream) && grab2.pauses == 1, "a stopped sink told to pause stays stopped");
    check(IMFStreamSink_ProcessSample(stream, sample) == S_OK && grab2.samples == 1, "... and drops the samples it is given");
    IMFSample_Release(sample);
    IMFClockStateSink_Release(clock_sink);
    IMFStreamSink_Release(stream);
    check(IMFActivate_ShutdownObject(activate) == S_OK && grab2.shutdowns == 1 && IMFMediaSink_Shutdown(sink) == MF_E_SHUTDOWN, "ShutdownObject shut this sink down too");
    IMFMediaSink_Release(sink);
  }
  IMFActivate_Release(activate);
  IMFPresentationClock_Release(clock);
}

/* ---- 6. The simple type handler, the quality manager and the small helpers ---- */

static void test_helpers(void) {
  IMFMediaTypeHandler *handler = NULL;
  IMFMediaType *pcm = audio_type(&MFAudioFormat_PCM, 44100), *pcm48 = audio_type(&MFAudioFormat_PCM, 48000), *coded = audio_type(&kCodedAudio, 44100), *got = NULL;
  IMFQualityManager *manager = NULL;
  IMFClockStateSink *clock_sink = NULL;
  IMFPresentationClock *clock = NULL;
  IMFTopology *topology = NULL;
  IMFTopologyNode *node = NULL;
  IMFMediaEvent *late = NULL, *early = NULL, *other = NULL;
  IUnknown *unknown = NULL;
  TimeSource *source = source_new();
  TestTransform *transform = transform_new(&MFMediaType_Audio, &MFAudioFormat_PCM, pcm, NULL);
  PROPVARIANT value;
  DWORD count = 0;
  GUID guid;

  /* MFCreateSimpleTypeHandler */
  check_hr(MFCreateSimpleTypeHandler(NULL), E_POINTER, "MFCreateSimpleTypeHandler without a place for the handler is E_POINTER");
  check_hr(MFCreateSimpleTypeHandler(&handler), S_OK, "MFCreateSimpleTypeHandler");
  if (handler) {
    check(IMFMediaTypeHandler_GetMediaTypeCount(handler, &count) == S_OK && count == 1, "the simple handler always lists one type");
    got = pcm;
    check(IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && !got, "... which is none at first: GetCurrentMediaType");
    got = pcm;
    check(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 0, &got) == S_OK && !got, "... and GetMediaTypeByIndex(0)");
    check_hr(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 1, &got), MF_E_NO_MORE_TYPES, "GetMediaTypeByIndex(1) is MF_E_NO_MORE_TYPES");
    check_hr(IMFMediaTypeHandler_GetMajorType(handler, &guid), MF_E_NOT_INITIALIZED, "GetMajorType without a type is MF_E_NOT_INITIALIZED");
    check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, pcm, NULL), MF_E_UNEXPECTED, "IsMediaTypeSupported without a type is MF_E_UNEXPECTED");
    check_hr(IMFMediaTypeHandler_SetCurrentMediaType(handler, pcm), S_OK, "SetCurrentMediaType");
    check(IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && got == pcm, "GetCurrentMediaType gives the type");
    if (got) IMFMediaType_Release(got);
    check(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 0, &got) == S_OK && got == pcm, "... and so does GetMediaTypeByIndex(0)");
    if (got) IMFMediaType_Release(got);
    check(IMFMediaTypeHandler_GetMajorType(handler, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Audio), "GetMajorType: the type's");
    got = pcm;
    check(IMFMediaTypeHandler_IsMediaTypeSupported(handler, pcm48, &got) == S_OK && !got, "a type of the same major type and subtype is supported");
    check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, coded, NULL), E_FAIL, "a type of another subtype is not: E_FAIL");
    check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, NULL, NULL), E_POINTER, "IsMediaTypeSupported(NULL) is E_POINTER");
    check(IMFMediaTypeHandler_SetCurrentMediaType(handler, NULL) == S_OK && IMFMediaTypeHandler_GetCurrentMediaType(handler, &got) == S_OK && !got, "a null type takes the type away");
    check(IMFMediaTypeHandler_Release(handler) == 0, "the handler's last reference");
  }

  /* MFCreateStandardQualityManager */
  check_hr(MFCreateStandardQualityManager(NULL), E_POINTER, "MFCreateStandardQualityManager without a place for the manager is E_POINTER");
  check_hr(MFCreateStandardQualityManager(&manager), S_OK, "MFCreateStandardQualityManager");
  if (manager) {
    check(manager->lpVtbl->QueryInterface(manager, &IID_IMFClockStateSink, (void **)&clock_sink) == S_OK && clock_sink, "the quality manager is a clock state sink");
    check(manager->lpVtbl->QueryInterface(manager, &IID_IMFQualityManager, (void **)&unknown) == S_OK && unknown == (IUnknown *)manager, "... and an IMFQualityManager");
    if (unknown) IUnknown_Release(unknown);
    MFCreateTopology(&topology);
    node = new_node(MF_TOPOLOGY_TRANSFORM_NODE);
    IMFTopologyNode_SetObject(node, (IUnknown *)&transform->iface);
    IMFTopology_AddNode(topology, node);
    MFCreatePresentationClock(&clock);
    IMFPresentationClock_SetTimeSource(clock, &source->iface);
    const ULONG topology_refs = ref_count((IUnknown *)topology);
    check(manager->lpVtbl->NotifyTopology(manager, topology) == S_OK && ref_count((IUnknown *)topology) == topology_refs + 1, "NotifyTopology keeps the topology");
    check_hr(manager->lpVtbl->NotifyPresentationClock(manager, clock), S_OK, "NotifyPresentationClock");
    check_hr(IMFPresentationClock_AddClockStateSink(clock, clock_sink), E_INVALIDARG, "... makes the manager a sink of the clock");
    check_hr(manager->lpVtbl->NotifyProcessInput(manager, node, 0, NULL), S_OK, "NotifyProcessInput");
    check_hr(manager->lpVtbl->NotifyProcessOutput(manager, node, 0, NULL), S_OK, "NotifyProcessOutput");
    PropVariantInit(&value);
    value.vt = VT_I8;
    value.hVal.QuadPart = 3000000;
    MFCreateMediaEvent(MEQualityNotify, &MF_QUALITY_NOTIFY_SAMPLE_LAG, S_OK, &value, &late);
    value.hVal.QuadPart = -100000;
    MFCreateMediaEvent(MEQualityNotify, &MF_QUALITY_NOTIFY_SAMPLE_LAG, S_OK, &value, &early);
    MFCreateMediaEvent(MEExtendedType, &kUserKey, S_OK, &value, &other);
    check_hr(manager->lpVtbl->NotifyQualityEvent(manager, NULL, NULL), E_POINTER, "NotifyQualityEvent of no event is E_POINTER");
    check(manager->lpVtbl->NotifyQualityEvent(manager, NULL, other) == S_OK && transform->drop == MF_DROP_MODE_NONE, "an event that is no quality notice changes nothing");
    check(manager->lpVtbl->NotifyQualityEvent(manager, NULL, late) == S_OK && transform->drop == MF_DROP_MODE_1 && transform->level == MF_QUALITY_NORMAL,
          "a late sample: the topology's transform is told to drop (MF_DROP_MODE_1)");
    for (int i = 0; i < 5; ++i) manager->lpVtbl->NotifyQualityEvent(manager, NULL, late);
    check(transform->drop == MF_DROP_MODE_5 && transform->level == MF_QUALITY_NORMAL_MINUS_1, "five more: every drop mode, then the first lower quality level");
    for (int i = 0; i < 9; ++i) manager->lpVtbl->NotifyQualityEvent(manager, NULL, late);
    check(transform->drop == MF_DROP_MODE_5 && transform->level == MF_QUALITY_NORMAL_MINUS_5, "... and no further than the last of both");
    check(manager->lpVtbl->NotifyQualityEvent(manager, NULL, early) == S_OK && transform->level == MF_QUALITY_NORMAL_MINUS_4, "an early sample takes one step back");
    check(IMFClockStateSink_OnClockStop(clock_sink, 0) == S_OK && transform->drop == MF_DROP_MODE_NONE && transform->level == MF_QUALITY_NORMAL,
          "a stop of the clock puts the transform back to everything");
    check(IMFClockStateSink_OnClockStart(clock_sink, 0, 0) == S_OK && IMFClockStateSink_OnClockPause(clock_sink, 0) == S_OK &&
          IMFClockStateSink_OnClockRestart(clock_sink, 0) == S_OK && IMFClockStateSink_OnClockSetRate(clock_sink, 0, 2.0f) == S_OK, "the other clock notices succeed");
    manager->lpVtbl->NotifyQualityEvent(manager, NULL, late);
    check(manager->lpVtbl->NotifyTopology(manager, NULL) == S_OK && transform->drop == MF_DROP_MODE_NONE && ref_count((IUnknown *)topology) == topology_refs,
          "NotifyTopology(NULL) lets the topology go, its transform back to everything");
    check(manager->lpVtbl->NotifyPresentationClock(manager, NULL) == S_OK && IMFPresentationClock_AddClockStateSink(clock, clock_sink) == S_OK,
          "NotifyPresentationClock(NULL) takes the manager off the clock");
    IMFPresentationClock_RemoveClockStateSink(clock, clock_sink);
    manager->lpVtbl->NotifyTopology(manager, topology);
    manager->lpVtbl->NotifyPresentationClock(manager, clock);
    manager->lpVtbl->NotifyQualityEvent(manager, NULL, late);
    check(manager->lpVtbl->Shutdown(manager) == S_OK && transform->drop == MF_DROP_MODE_NONE && ref_count((IUnknown *)topology) == topology_refs &&
          IMFPresentationClock_AddClockStateSink(clock, clock_sink) == S_OK, "Shutdown lets go of the topology and the clock");
    check_hr(manager->lpVtbl->NotifyTopology(manager, topology), MF_E_SHUTDOWN, "NotifyTopology after Shutdown is MF_E_SHUTDOWN");
    check_hr(manager->lpVtbl->NotifyPresentationClock(manager, clock), MF_E_SHUTDOWN, "NotifyPresentationClock after Shutdown");
    check_hr(manager->lpVtbl->NotifyQualityEvent(manager, NULL, late), MF_E_SHUTDOWN, "NotifyQualityEvent after Shutdown");
    check_hr(manager->lpVtbl->NotifyProcessInput(manager, node, 0, NULL), MF_E_SHUTDOWN, "NotifyProcessInput after Shutdown");
    IMFPresentationClock_RemoveClockStateSink(clock, clock_sink);
    IMFMediaEvent_Release(late);
    IMFMediaEvent_Release(early);
    IMFMediaEvent_Release(other);
    IMFClockStateSink_Release(clock_sink);
    check(manager->lpVtbl->Release(manager) == 0, "the manager's last reference");
    IMFPresentationClock_Release(clock);
    IMFTopologyNode_Release(node);
    IMFTopology_Release(topology);
  }

  /* MFCreateSequencerSegmentOffset */
  PropVariantInit(&value);
  check_hr(MFCreateSequencerSegmentOffset(3, 5000000, NULL), E_POINTER, "MFCreateSequencerSegmentOffset without a place for the value is E_POINTER");
  check(MFCreateSequencerSegmentOffset(3, 5000000, &value) == S_OK && value.vt == VT_UNKNOWN && value.punkVal, "MFCreateSequencerSegmentOffset: an object in a PROPVARIANT");
  check(value.vt == VT_UNKNOWN && value.punkVal && ref_count(value.punkVal) == 1 && PropVariantClear(&value) == S_OK, "... which PropVariantClear lets go of");

  /* MFRequireProtectedEnvironment */
  TestPresentation presentation;
  memset(&presentation, 0, sizeof presentation);
  presentation.iface.lpVtbl = (IMFPresentationDescriptorVtbl *)&presentation_vtbl;
  presentation.ref = 1;
  MFCreateAttributes(&presentation.attributes, 0);
  check_hr(MFRequireProtectedEnvironment(NULL), E_INVALIDARG, "MFRequireProtectedEnvironment of no presentation is E_INVALIDARG");
  check_hr(MFRequireProtectedEnvironment(&presentation.iface), S_FALSE, "a presentation without streams needs no protected environment: S_FALSE");
  presentation.streams[0] = descriptor_new(pcm, NULL, pcm);
  presentation.streams[1] = descriptor_new(pcm48, NULL, pcm48);
  presentation.count = 2;
  check_hr(MFRequireProtectedEnvironment(&presentation.iface), S_FALSE, "... nor does one with two plain streams");
  IMFStreamDescriptor_SetUINT32(&presentation.streams[1]->iface, &MF_SD_PROTECTED, 0);
  check_hr(MFRequireProtectedEnvironment(&presentation.iface), S_FALSE, "... nor with MF_SD_PROTECTED set to FALSE");
  IMFStreamDescriptor_SetUINT32(&presentation.streams[1]->iface, &MF_SD_PROTECTED, 1);
  check_hr(MFRequireProtectedEnvironment(&presentation.iface), S_OK, "one protected stream (MF_SD_PROTECTED): S_OK");
}

/* ---- 7. The capture devices, the forwarders and what is not implemented ---- */

static void test_rest(void) {
  IMFAttributes *attributes = NULL;
  IMFActivate **devices = (IMFActivate **)(ULONG_PTR)1, *activate = NULL;
  IMFMediaSource *source = (IMFMediaSource *)(ULONG_PTR)1;
  UINT32 count = 99;
  GUID guid;
  void *out;
  MFCreateAttributes(&attributes, 0);

  check_hr(MFEnumDeviceSources(NULL, &devices, &count), E_INVALIDARG, "MFEnumDeviceSources without attributes is E_INVALIDARG");
  check_hr(MFEnumDeviceSources(attributes, NULL, &count), E_INVALIDARG, "... without a place for the list");
  check_hr(MFEnumDeviceSources(attributes, &devices, &count), MF_E_ATTRIBUTENOTFOUND, "... without MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE: MF_E_ATTRIBUTENOTFOUND");
  IMFAttributes_SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MFMediaType_Audio);
  check_hr(MFEnumDeviceSources(attributes, &devices, &count), E_INVALIDARG, "... with a source type that is neither audio nor video capture: E_INVALIDARG");
  IMFAttributes_SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
  devices = (IMFActivate **)(ULONG_PTR)1;
  count = 99;
  check(MFEnumDeviceSources(attributes, &devices, &count) == S_OK && !devices && count == 0, "MFEnumDeviceSources for video capture: no devices");
  IMFAttributes_SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID);
  devices = (IMFActivate **)(ULONG_PTR)1;
  count = 99;
  check(MFEnumDeviceSources(attributes, &devices, &count) == S_OK && !devices && count == 0, "MFEnumDeviceSources for audio capture: no devices");
  check_hr(MFCreateDeviceSource(attributes, NULL), E_POINTER, "MFCreateDeviceSource without a place for the source is E_POINTER");
  check(MFCreateDeviceSource(attributes, &source) == MF_E_ATTRIBUTENOTFOUND && !source, "MFCreateDeviceSource for audio without an endpoint identifier: MF_E_ATTRIBUTENOTFOUND");
  IMFAttributes_SetString(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_ENDPOINT_ID, L"{0.0.1.00000000}.{nothing}");
  source = (IMFMediaSource *)(ULONG_PTR)1;
  check(MFCreateDeviceSource(attributes, &source) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && !source, "... for an endpoint that does not exist: the element is not found");
  IMFAttributes_SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
  check_hr(MFCreateDeviceSource(attributes, &source), MF_E_ATTRIBUTENOTFOUND, "MFCreateDeviceSource for video without a symbolic link: MF_E_ATTRIBUTENOTFOUND");
  IMFAttributes_SetString(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, L"\\\\?\\usb#vid_0000&pid_0000#nothing");
  check_hr(MFCreateDeviceSource(attributes, &source), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), "... for a link to a device that does not exist: the file is not found");
  check_hr(MFCreateDeviceSourceActivate(attributes, NULL), E_POINTER, "MFCreateDeviceSourceActivate without a place for the activation object is E_POINTER");
  check_hr(MFCreateDeviceSourceActivate(NULL, &activate), E_INVALIDARG, "... without attributes is E_INVALIDARG");
  check(MFCreateDeviceSourceActivate(attributes, &activate) == S_OK && activate, "MFCreateDeviceSourceActivate");
  if (activate) {
    check(IMFActivate_GetGUID(activate, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &guid) == S_OK && IsEqualGUID(&guid, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID),
          "... the activation object has the attributes");
    source = (IMFMediaSource *)(ULONG_PTR)1;
    check(IMFActivate_ActivateObject(activate, &IID_IMFMediaSource, (void **)&source) == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) && !source,
          "... and activating it fails as MFCreateDeviceSource does: the device does not exist");
    check(IMFActivate_ShutdownObject(activate) == S_OK && IMFActivate_DetachObject(activate) == S_OK, "... ShutdownObject and DetachObject with nothing made succeed");
    check(IMFActivate_Release(activate) == 0, "the activation object's last reference");
  }
  IMFAttributes_Release(attributes);

  /* The exports that are mfplat.dll's. */
  HMODULE mf = GetModuleHandleW(L"mf.dll"), mfplat = GetModuleHandleW(L"mfplat.dll");
  check(mf && mfplat && GetProcAddress(mf, "MFCreateSourceResolver") && GetProcAddress(mf, "MFCreateSourceResolver") == GetProcAddress(mfplat, "MFCreateSourceResolver"),
        "mf.dll's MFCreateSourceResolver is mfplat.dll's");
  check(mf && mfplat && GetProcAddress(mf, "MFGetSupportedMimeTypes") && GetProcAddress(mf, "MFGetSupportedMimeTypes") == GetProcAddress(mfplat, "MFGetSupportedMimeTypes"),
        "mf.dll's MFGetSupportedMimeTypes is mfplat.dll's");
  check(mf && mfplat && GetProcAddress(mf, "MFGetSupportedSchemes") && GetProcAddress(mf, "MFGetSupportedSchemes") == GetProcAddress(mfplat, "MFGetSupportedSchemes"),
        "mf.dll's MFGetSupportedSchemes is mfplat.dll's");

  /* What is not implemented fails with E_NOTIMPL and clears what it would have filled in. */
#define NOT_IMPLEMENTED(call, name) do { out = (void *)(ULONG_PTR)1; check((call) == E_NOTIMPL && !out, name " is E_NOTIMPL and gives no object"); } while (0)
  void *out2 = (void *)(ULONG_PTR)1;
  NOT_IMPLEMENTED(MFCreateMediaSession(NULL, (IMFMediaSession **)&out), "MFCreateMediaSession");
  out = (void *)(ULONG_PTR)1;
  check(MFCreatePMPMediaSession(0, NULL, (IMFMediaSession **)&out, (IMFActivate **)&out2) == E_NOTIMPL && !out && !out2, "MFCreatePMPMediaSession is E_NOTIMPL and gives no objects");
  NOT_IMPLEMENTED(MFCreateSequencerSource(NULL, (IMFSequencerSource **)&out), "MFCreateSequencerSource");
  NOT_IMPLEMENTED(MFCreateAggregateSource(NULL, (IMFMediaSource **)&out), "MFCreateAggregateSource");
  NOT_IMPLEMENTED(MFCreateAudioRenderer(NULL, (IMFMediaSink **)&out), "MFCreateAudioRenderer");
  NOT_IMPLEMENTED(MFCreateAudioRendererActivate((IMFActivate **)&out), "MFCreateAudioRendererActivate");
  NOT_IMPLEMENTED(MFCreateVideoRenderer(&IID_IMFMediaSink, &out), "MFCreateVideoRenderer");
  NOT_IMPLEMENTED(MFCreateVideoRendererActivate(NULL, (IMFActivate **)&out), "MFCreateVideoRendererActivate");
  NOT_IMPLEMENTED(MFCreateASFContentInfo((IMFASFContentInfo **)&out), "MFCreateASFContentInfo");
  NOT_IMPLEMENTED(MFCreateASFIndexer((IMFASFIndexer **)&out), "MFCreateASFIndexer");
  NOT_IMPLEMENTED(MFCreateASFIndexerByteStream(NULL, 0, (IMFByteStream **)&out), "MFCreateASFIndexerByteStream");
  NOT_IMPLEMENTED(MFCreateASFMediaSink(NULL, (IMFMediaSink **)&out), "MFCreateASFMediaSink");
  NOT_IMPLEMENTED(MFCreateASFMediaSinkActivate(L"x.wma", NULL, (IMFActivate **)&out), "MFCreateASFMediaSinkActivate");
  NOT_IMPLEMENTED(MFCreateASFMultiplexer((IMFASFMultiplexer **)&out), "MFCreateASFMultiplexer");
  NOT_IMPLEMENTED(MFCreateASFProfile((IMFASFProfile **)&out), "MFCreateASFProfile");
  NOT_IMPLEMENTED(MFCreateASFProfileFromPresentationDescriptor(NULL, (IMFASFProfile **)&out), "MFCreateASFProfileFromPresentationDescriptor");
  NOT_IMPLEMENTED(MFCreatePresentationDescriptorFromASFProfile(NULL, (IMFPresentationDescriptor **)&out), "MFCreatePresentationDescriptorFromASFProfile");
  NOT_IMPLEMENTED(MFCreateASFSplitter((IMFASFSplitter **)&out), "MFCreateASFSplitter");
  NOT_IMPLEMENTED(MFCreateASFStreamSelector(NULL, &out), "MFCreateASFStreamSelector");
  NOT_IMPLEMENTED(MFCreateASFStreamingMediaSink(NULL, (IMFMediaSink **)&out), "MFCreateASFStreamingMediaSink");
  NOT_IMPLEMENTED(MFCreateASFStreamingMediaSinkActivate(NULL, NULL, (IMFActivate **)&out), "MFCreateASFStreamingMediaSinkActivate");
  NOT_IMPLEMENTED(MFCreate3GPMediaSink(NULL, NULL, NULL, (IMFMediaSink **)&out), "MFCreate3GPMediaSink");
  NOT_IMPLEMENTED(MFCreateMPEG4MediaSink(NULL, NULL, NULL, (IMFMediaSink **)&out), "MFCreateMPEG4MediaSink");
  NOT_IMPLEMENTED(MFCreateFMPEG4MediaSink(NULL, NULL, NULL, (IMFMediaSink **)&out), "MFCreateFMPEG4MediaSink");
  NOT_IMPLEMENTED(MFCreateMP3MediaSink(NULL, (IMFMediaSink **)&out), "MFCreateMP3MediaSink");
  NOT_IMPLEMENTED(MFCreateAC3MediaSink(NULL, NULL, (IMFMediaSink **)&out), "MFCreateAC3MediaSink");
  NOT_IMPLEMENTED(MFCreateADTSMediaSink(NULL, NULL, (IMFMediaSink **)&out), "MFCreateADTSMediaSink");
  NOT_IMPLEMENTED(MFCreateMuxSink(MFVideoFormat_H264, NULL, NULL, (IMFMediaSink **)&out), "MFCreateMuxSink");
  NOT_IMPLEMENTED(MFCreateTranscodeProfile((IMFTranscodeProfile **)&out), "MFCreateTranscodeProfile");
  NOT_IMPLEMENTED(MFCreateTranscodeSinkActivate((IMFActivate **)&out), "MFCreateTranscodeSinkActivate");
  NOT_IMPLEMENTED(MFCreateTranscodeTopology(NULL, L"x.mp4", NULL, (IMFTopology **)&out), "MFCreateTranscodeTopology");
  NOT_IMPLEMENTED(MFCreateTranscodeTopologyFromByteStream(NULL, NULL, NULL, (IMFTopology **)&out), "MFCreateTranscodeTopologyFromByteStream");
  NOT_IMPLEMENTED(MFTranscodeGetAudioOutputAvailableTypes(&MFAudioFormat_AAC, 0, NULL, (IMFCollection **)&out), "MFTranscodeGetAudioOutputAvailableTypes");
  NOT_IMPLEMENTED(MFCreateWMAEncoderActivate(NULL, NULL, (IMFActivate **)&out), "MFCreateWMAEncoderActivate");
  NOT_IMPLEMENTED(MFCreateWMVEncoderActivate(NULL, NULL, (IMFActivate **)&out), "MFCreateWMVEncoderActivate");
  NOT_IMPLEMENTED(MFCreateCredentialCache(&out), "MFCreateCredentialCache");
  NOT_IMPLEMENTED(MFCreateNetSchemePlugin(&IID_IUnknown, &out), "MFCreateNetSchemePlugin");
  NOT_IMPLEMENTED(MFCreateProxyLocator(L"http", NULL, (IMFNetProxyLocator **)&out), "MFCreateProxyLocator");
  NOT_IMPLEMENTED(MFCreateRemoteDesktopPlugin((IMFRemoteDesktopPlugin **)&out), "MFCreateRemoteDesktopPlugin");
  NOT_IMPLEMENTED(MFCreatePMPServer(0, (IMFPMPServer **)&out), "MFCreatePMPServer");
  NOT_IMPLEMENTED(MFCreateProtectedEnvironmentAccess(&out), "MFCreateProtectedEnvironmentAccess");
  NOT_IMPLEMENTED(MFLoadSignedLibrary(L"x.dll", &out), "MFLoadSignedLibrary");
  NOT_IMPLEMENTED(MFGetSystemId(&out), "MFGetSystemId");
  NOT_IMPLEMENTED(MFGetLocalId(NULL, 0, (LPWSTR *)&out), "MFGetLocalId");
  NOT_IMPLEMENTED(MFCreateEncryptedMediaExtensionsStoreActivate(NULL, NULL, L"x", (IMFActivate **)&out), "MFCreateEncryptedMediaExtensionsStoreActivate");
#undef NOT_IMPLEMENTED
  /* (an export without a function of its own: the build's stub, which answers E_NOTIMPL too) */
  HRESULT (WINAPI *stub)(void) = mf ? (HRESULT (WINAPI *)(void))(void (*)(void))GetProcAddress(mf, "MFCreatePMPHost") : NULL;
  check(stub && stub() == E_NOTIMPL, "an export that has no function of its own (MFCreatePMPHost) answers E_NOTIMPL");
}

int main(void) {
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  check_hr(MFStartup(MF_VERSION, MFSTARTUP_FULL), S_OK, "MFStartup");

  /* The sample grabber's stream sink is the loader tests' sink for PCM. */
  static Grab grab;
  IMFMediaType *partial = NULL;
  IMFActivate *activate = NULL;
  IMFMediaSink *sink = NULL;
  grab_init(&grab, FALSE);
  MFCreateMediaType(&partial);
  IMFMediaType_SetGUID(partial, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  IMFMediaType_SetGUID(partial, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
  if (SUCCEEDED(MFCreateSampleGrabberSinkActivate(partial, (IMFSampleGrabberSinkCallback *)&grab.iface, &activate)) &&
      SUCCEEDED(IMFActivate_ActivateObject(activate, &IID_IMFMediaSink, (void **)&sink)))
    IMFMediaSink_GetStreamSinkByIndex(sink, 0, &g_grabber_stream);
  check(g_grabber_stream != NULL, "a sample grabber's stream sink for the loader tests");

  test_topology();
  if (g_grabber_stream) test_loader();
  test_clock();
  test_copier();
  test_grabber();
  test_helpers();
  test_rest();

  if (activate) IMFActivate_ShutdownObject(activate);
  check_hr(MFShutdown(), S_OK, "MFShutdown");
  printf("mftest: %d checks, %d failed\n", g_passed + g_failed, g_failed);
  fflush(stdout);
  return g_failed ? 1 : 42;
}
