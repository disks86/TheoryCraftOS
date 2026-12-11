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

/* mfsrcsnk.dll for TheoryCraftOS: the media sources and media sinks of Media Foundation that come with the system.
 *
 * What is here (one .inc file an area):
 *  - wavesource.inc: the WAVE byte stream handler (the class CLSID_WAVByteStreamPlugin, which mfplat.dll's source resolver finds in the registry for ".wav",
 *    "audio/wav", "audio/x-wav" and "audio/vnd.wave": src/Process/RegistryTree.cpp lists it, ole32.dll knows the library of the class) and the media source it
 *    makes of a RIFF/WAVE byte stream: one audio stream of any format the file names, seeking, pausing, the rate control service;
 *  - wavesink.inc: MFCreateWAVEMediaSink, the media sink that writes a RIFF/WAVE byte stream: one stream sink of the audio format it was made for, the header's
 *    sizes written when the sink is finalized or shut down.
 *
 * What is not here: RF64 and Wave64 files (a WAVE of more than 4 GiB: MF_E_UNSUPPORTED_BYTESTREAM_TYPE), and the other sources and sinks of Windows' library
 * (AVI, the AVI sink MFCreateAVIMediaSink): there is no export for them, so a program that asks finds none.
 *
 * Built freestanding over kernel32.dll, ntdll.dll, ole32.dll (the task allocator, PROPVARIANTs) and mfplat.dll. */
#define COBJMACROS
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mmreg.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mferror.h>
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

/* (this mingw-w64's headers have neither the handler interface nor these attributes of a presentation) */
#ifndef __IMFByteStreamHandler_INTERFACE_DEFINED__
#define __IMFByteStreamHandler_INTERFACE_DEFINED__
DEFINE_GUID(IID_IMFByteStreamHandler, 0xbb420aa4, 0x765b, 0x4a1f, 0x91, 0xfe, 0xd6, 0xa8, 0xa1, 0x43, 0x92, 0x4c);
typedef struct IMFByteStreamHandler IMFByteStreamHandler;
typedef struct IMFByteStreamHandlerVtbl {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(IMFByteStreamHandler *, REFIID, void **);
  ULONG (STDMETHODCALLTYPE *AddRef)(IMFByteStreamHandler *);
  ULONG (STDMETHODCALLTYPE *Release)(IMFByteStreamHandler *);
  HRESULT (STDMETHODCALLTYPE *BeginCreateObject)(IMFByteStreamHandler *, IMFByteStream *stream, LPCWSTR url, DWORD flags, IPropertyStore *props, IUnknown **cancel,
                                                 IMFAsyncCallback *callback, IUnknown *state);
  HRESULT (STDMETHODCALLTYPE *EndCreateObject)(IMFByteStreamHandler *, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object);
  HRESULT (STDMETHODCALLTYPE *CancelObjectCreation)(IMFByteStreamHandler *, IUnknown *cancel);
  HRESULT (STDMETHODCALLTYPE *GetMaxNumberOfBytesRequiredForResolution)(IMFByteStreamHandler *, QWORD *bytes);
} IMFByteStreamHandlerVtbl;
struct IMFByteStreamHandler { const IMFByteStreamHandlerVtbl *lpVtbl; };
#endif
DEFINE_GUID(kPdTotalFileSize, 0x6c990d34, 0xbb8e, 0x477a, 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a);      /* MF_PD_TOTAL_FILE_SIZE */
DEFINE_GUID(kPdAudioEncodingBitrate, 0x6c990d35, 0xbb8e, 0x477a, 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a);      /* MF_PD_AUDIO_ENCODING_BITRATE */
/* The class of the WAVE byte stream handler, as Windows registers it ("WAV Byte Stream Handler"). */
DEFINE_GUID(CLSID_WAVByteStreamPlugin, 0x42c9b9f5, 0x16fc, 0x47ef, 0xaf, 0x22, 0xda, 0x05, 0xf7, 0xc8, 0x42, 0xe3);
/* The sub-formats of WAVE_FORMAT_EXTENSIBLE whose samples are a fixed number of bytes: KSDATAFORMAT_SUBTYPE_PCM and ..._IEEE_FLOAT. */
DEFINE_GUID(kSubFormatBase, 0x00000000, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

/* ---- Small helpers shared by both areas ---- */

static void *mf_calloc(SIZE_T bytes) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes ? bytes : 1); }
static void mf_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static BOOL guid_equal(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof(GUID)) == 0; }

/* The objects of this library that are alive: DllCanUnloadNow answers from it. */
static LONG g_objects;

/* Whether a format's bytes are frames of a fixed size (integer or floating-point PCM): its times are then exact in frames. */
static BOOL format_is_linear(const WAVEFORMATEX *format) {
  if (format->wFormatTag == WAVE_FORMAT_PCM || format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return TRUE;
  if (format->wFormatTag != WAVE_FORMAT_EXTENSIBLE || format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return FALSE;
  GUID sub = ((const WAVEFORMATEXTENSIBLE *)format)->SubFormat;
  const DWORD tag = sub.Data1;
  sub.Data1 = 0;
  return guid_equal(&sub, &kSubFormatBase) && (tag == WAVE_FORMAT_PCM || tag == WAVE_FORMAT_IEEE_FLOAT);
}

/* Reads exactly `bytes` at `offset`; a stream that ends before is MF_E_INVALID_FILE_FORMAT. */
static HRESULT stream_read_at(IMFByteStream *stream, QWORD offset, void *data, ULONG bytes) {
  BYTE *out = data;
  HRESULT hr = IMFByteStream_SetCurrentPosition(stream, offset);
  while (SUCCEEDED(hr) && bytes) {
    ULONG got = 0;
    if (FAILED(hr = IMFByteStream_Read(stream, out, bytes, &got))) break;
    if (!got || got > bytes) return MF_E_INVALID_FILE_FORMAT;
    out += got;
    bytes -= got;
  }
  return hr;
}
static HRESULT stream_write_all(IMFByteStream *stream, const void *data, ULONG bytes) {
  const BYTE *in = data;
  while (bytes) {
    ULONG put = 0;
    const HRESULT hr = IMFByteStream_Write(stream, in, bytes, &put);
    if (FAILED(hr)) return hr;
    if (!put || put > bytes) return E_FAIL;
    in += put;
    bytes -= put;
  }
  return S_OK;
}
static DWORD read_le32(const BYTE *p) { return (DWORD)p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24; }
static void write_le32(BYTE *p, DWORD value) {
  p[0] = (BYTE)value;
  p[1] = (BYTE)(value >> 8);
  p[2] = (BYTE)(value >> 16);
  p[3] = (BYTE)(value >> 24);
}

#include "wavesource.inc"
#include "wavesink.inc"

/* ---- The class objects ---- */

static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IClassFactory) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
/* (the one class object is a part of the library) */
static ULONG WINAPI factory_AddRef(IClassFactory *iface) { return 2; }
static ULONG WINAPI factory_Release(IClassFactory *iface) { return 1; }
static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (outer) return CLASS_E_NOAGGREGATION;
  IMFByteStreamHandler *handler = wave_handler_new();
  if (!handler) return E_OUTOFMEMORY;
  const HRESULT hr = handler->lpVtbl->QueryInterface(handler, riid, out);
  handler->lpVtbl->Release(handler);
  return hr;
}
static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock) {
  if (lock) InterlockedIncrement(&g_objects);
  else InterlockedDecrement(&g_objects);
  return S_OK;
}
static const IClassFactoryVtbl factory_vtbl = {factory_QueryInterface, factory_AddRef, factory_Release, factory_CreateInstance, factory_LockServer};
static IClassFactory g_wave_factory = {(IClassFactoryVtbl *)&factory_vtbl};

EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID *out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!clsid || !riid) return E_INVALIDARG;
  if (!guid_equal(clsid, &CLSID_WAVByteStreamPlugin)) return CLASS_E_CLASSNOTAVAILABLE;
  return factory_QueryInterface(&g_wave_factory, riid, out);
}
EXPORT HRESULT WINAPI DllCanUnloadNow(void) { return g_objects ? S_FALSE : S_OK; }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}
