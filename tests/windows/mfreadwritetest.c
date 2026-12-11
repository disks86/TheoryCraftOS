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

/* Media Foundation's source reader and sink writer (mfreadwrite.dll) and the WAVE source and sink (mfsrcsnk.dll) on the real kernel.
 *  - The source reader over a media source of this program: synchronous and asynchronous reading, the flags, seeking, flushing, stream selection, the
 *    errors, a decoder of this program (registered locally) put in by SetCurrentMediaType, draining, the IMFSourceReaderEx methods.
 *  - The WAVE media source by itself: found by the source resolver for a URL and for a byte stream, its descriptor, starting, seeking, pausing and
 *    stopping, and every sample's time, size and bytes against the file this program generated (PCM of 8, 16, 24 and 32 bits, float, extensible,
 *    odd chunks).
 *  - Malformed WAVE files: every truncation of a small file and every flipped bit of its header fails cleanly or plays what is valid.
 *  - The sink writer: a .wav file that is byte for byte what it should be and that the source reader reads back; an encoder of this program; the
 *    errors of each state; the statistics; the asynchronous callback.
 * Built for both widths; ends with exit code 42 if every check passed. tests/mfreadwrite_qemu.sh builds and runs it.
 *   x86_64-w64-mingw32-gcc -O1 -o mfreadwritetest.exe tests/windows/mfreadwritetest.c -lmfreadwrite -lmfplat -lmfuuid -lole32 -luuid */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <objbase.h>
#include <propidl.h>
#include <mmreg.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <mfreadwrite.h>

/* (not declared by this mingw-w64's headers) */
HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream *stream, IMFByteStream **bytestream);
typedef HRESULT (WINAPI *CreateWaveSink)(IMFByteStream *target, IMFMediaType *type, IMFMediaSink **sink);
static CreateWaveSink pMFCreateWAVEMediaSink;
DEFINE_GUID(kPdTotalFileSize, 0x6c990d34, 0xbb8e, 0x477a, 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a);
DEFINE_GUID(kPdAudioEncodingBitrate, 0x6c990d35, 0xbb8e, 0x477a, 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a);
DEFINE_GUID(kWavByteStreamPlugin, 0x42c9b9f5, 0x16fc, 0x47ef, 0xaf, 0x22, 0xda, 0x05, 0xf7, 0xc8, 0x42, 0xe3);
DEFINE_GUID(kByteStreamHandler, 0xbb420aa4, 0x765b, 0x4a1f, 0x91, 0xfe, 0xd6, 0xa8, 0xa1, 0x43, 0x92, 0x4c);
/* (the subtypes of the test's coded stream and of what its decoder makes) */
DEFINE_GUID(kSubtypeCoded, 0x444f4354, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
DEFINE_GUID(kSubtypeDecoded, 0x43454454, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
DEFINE_GUID(kSubtypeOther, 0x52485454, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
static const GUID kNullGuid;

/* IMFByteStreamHandler, which the headers lack. */
typedef struct Handler Handler;
typedef struct HandlerVtbl {
  HRESULT (WINAPI *QueryInterface)(Handler *, REFIID, void **);
  ULONG (WINAPI *AddRef)(Handler *);
  ULONG (WINAPI *Release)(Handler *);
  HRESULT (WINAPI *BeginCreateObject)(Handler *, IMFByteStream *, LPCWSTR, DWORD, IPropertyStore *, IUnknown **, IMFAsyncCallback *, IUnknown *);
  HRESULT (WINAPI *EndCreateObject)(Handler *, IMFAsyncResult *, MF_OBJECT_TYPE *, IUnknown **);
  HRESULT (WINAPI *CancelObjectCreation)(Handler *, IUnknown *);
  HRESULT (WINAPI *GetMaxNumberOfBytesRequiredForResolution)(Handler *, QWORD *);
} HandlerVtbl;
struct Handler { const HandlerVtbl *lpVtbl; };

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "mfreadwritetest: ok: %s\n" : "mfreadwritetest: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}
static void check_hr(HRESULT hr, HRESULT expected, const char *what) {
  if (hr != expected) printf("mfreadwritetest:   (%s: got 0x%08lx, expected 0x%08lx)\n", what, (unsigned long)hr, (unsigned long)expected);
  check(hr == expected, what);
}
static void note(const char *what, long a, long b) {
  printf("mfreadwritetest:   (%s: %ld, %ld)\n", what, a, b);
  fflush(stdout);
}
#define UNIT 100000      /* the length of a sample of the test source, in 100 ns */

/* ---- A callback that says when it was invoked ---- */

typedef struct Callback {
  IMFAsyncCallback iface;
  HANDLE event;
  IMFAsyncResult *last;
} Callback;
static HRESULT WINAPI callback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFAsyncCallback) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI callback_AddRef(IMFAsyncCallback *iface) { return 2; }
static ULONG WINAPI callback_Release(IMFAsyncCallback *iface) { return 1; }
static HRESULT WINAPI callback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI callback_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Callback *me = (Callback *)iface;
  me->last = result;
  IMFAsyncResult_AddRef(result);
  SetEvent(me->event);
  return S_OK;
}
static const IMFAsyncCallbackVtbl callback_vtbl = {callback_QueryInterface, callback_AddRef, callback_Release, callback_GetParameters, callback_Invoke};

/* ---- Small helpers ---- */

static IMFMediaType *make_type(const GUID *major, const GUID *subtype) {
  IMFMediaType *type = NULL;
  MFCreateMediaType(&type);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, major);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype);
  return type;
}
static IMFMediaType *make_audio_type(WORD tag, WORD channels, DWORD rate, WORD bits) {
  WAVEFORMATEX format;
  IMFMediaType *type = NULL;
  memset(&format, 0, sizeof format);
  format.wFormatTag = tag;
  format.nChannels = channels;
  format.nSamplesPerSec = rate;
  format.wBitsPerSample = bits;
  format.nBlockAlign = (WORD)(channels * bits / 8);
  format.nAvgBytesPerSec = rate * format.nBlockAlign;
  MFCreateMediaType(&type);
  MFInitMediaTypeFromWaveFormatEx(type, &format, sizeof format);
  return type;
}
static BOOL type_has_subtype(IMFMediaType *type, const GUID *subtype) {
  GUID got;
  return type && SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &got)) && IsEqualGUID(&got, subtype);
}
static IMFSample *make_sample(const BYTE *bytes, DWORD count, LONGLONG time, LONGLONG duration) {
  IMFMediaBuffer *buffer = NULL;
  IMFSample *sample = NULL;
  BYTE *data = NULL;
  MFCreateMemoryBuffer(count ? count : 1, &buffer);
  IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
  memcpy(data, bytes, count);
  IMFMediaBuffer_Unlock(buffer);
  IMFMediaBuffer_SetCurrentLength(buffer, count);
  MFCreateSample(&sample);
  IMFSample_AddBuffer(sample, buffer);
  IMFMediaBuffer_Release(buffer);
  IMFSample_SetSampleTime(sample, time);
  IMFSample_SetSampleDuration(sample, duration);
  return sample;
}
/* The bytes of a sample, up to `capacity`; the whole length is returned. */
static DWORD sample_bytes(IMFSample *sample, BYTE *out, DWORD capacity) {
  IMFMediaBuffer *buffer = NULL;
  BYTE *data = NULL;
  DWORD length = 0;
  if (FAILED(IMFSample_ConvertToContiguousBuffer(sample, &buffer))) return 0;
  if (SUCCEEDED(IMFMediaBuffer_Lock(buffer, &data, NULL, &length))) {
    memcpy(out, data, length < capacity ? length : capacity);
    IMFMediaBuffer_Unlock(buffer);
  }
  IMFMediaBuffer_Release(buffer);
  return length;
}
/* The next event of a generator, waited for up to five seconds; NULL when none came. */
static IMFMediaEvent *next_event(void *generator, MediaEventType *type) {
  IMFMediaEvent *event = NULL;
  *type = MEUnknown;
  for (int i = 0; i < 500; ++i) {
    if (SUCCEEDED(IMFMediaEventGenerator_GetEvent((IMFMediaEventGenerator *)generator, MF_EVENT_FLAG_NO_WAIT, &event)) && event) {
      IMFMediaEvent_GetType(event, type);
      return event;
    }
    Sleep(10);
  }
  return NULL;
}
static BOOL expect_event(void *generator, MediaEventType expected, PROPVARIANT *value) {
  MediaEventType type;
  IMFMediaEvent *event = next_event(generator, &type);
  if (value) PropVariantInit(value);
  if (!event) {
    note("no event came; expected", (long)expected, 0);
    return FALSE;
  }
  if (value) IMFMediaEvent_GetValue(event, value);
  IMFMediaEvent_Release(event);
  if (type != expected) note("event type, expected", (long)type, (long)expected);
  return type == expected;
}
static void temp_path(WCHAR *path, const WCHAR *name) {
  DWORD length = GetTempPathW(MAX_PATH, path);
  wcscpy(path + length, name);
}
static BOOL write_file(const WCHAR *path, const BYTE *bytes, DWORD count) {
  DWORD written = 0;
  HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return FALSE;
  const BOOL ok = WriteFile(file, bytes, count, &written, NULL) && written == count;
  CloseHandle(file);
  return ok;
}
static DWORD read_file(const WCHAR *path, BYTE *bytes, DWORD capacity) {
  DWORD got = 0;
  HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return 0;
  if (!ReadFile(file, bytes, capacity, &got, NULL)) got = 0;
  CloseHandle(file);
  return got;
}
static IMFByteStream *memory_stream(const BYTE *bytes, DWORD count) {
  IStream *stream = NULL;
  IMFByteStream *result = NULL;
  LARGE_INTEGER zero;
  zero.QuadPart = 0;
  if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &stream))) return NULL;
  IStream_Write(stream, bytes, count, NULL);
  IStream_Seek(stream, zero, STREAM_SEEK_SET, NULL);
  MFCreateMFByteStreamOnStream(stream, &result);
  IStream_Release(stream);
  return result;
}

/* ---- A media source of this program ----
 * Two streams: 0 is PCM audio (identifier 11), 1 is video of a coded subtype (identifier 22). A sample holds the stream's number and its own number;
 * sample n has the time n * UNIT. Each request is answered by one sample, or by the end of the stream after `total` samples. The knobs make it send
 * a stream tick, change its format, fail, or announce another presentation. */

typedef struct TestSource TestSource;
typedef struct TestStream {
  IMFMediaStream iface;
  TestSource *source;
  IMFMediaEventQueue *queue;
  IMFStreamDescriptor *descriptor;
  DWORD number;
  LONGLONG next, total;
  BOOL created, active, ended;
  LONGLONG tick_at, change_at, error_at;      /* (-1: never) */
  LONG requests;
} TestStream;
struct TestSource {
  IMFMediaSource iface;
  LONG ref;
  CRITICAL_SECTION cs;
  IMFMediaEventQueue *queue;
  IMFPresentationDescriptor *presentation;
  TestStream streams[2];
  DWORD characteristics;
  int state;      /* 0 stopped, 1 started, 2 paused */
  BOOL shut_down;
  LONG starts, shutdowns;
  int presentations_left;      /* how many more presentations follow the current one */
};
static LONG g_sources_alive;

static HRESULT WINAPI tstream_QueryInterface(IMFMediaStream *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFMediaStream) || IsEqualGUID(riid, &IID_IMFMediaEventGenerator) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaStream_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI tstream_AddRef(IMFMediaStream *iface) { return IMFMediaSource_AddRef(&((TestStream *)iface)->source->iface); }
static ULONG WINAPI tstream_Release(IMFMediaStream *iface) { return IMFMediaSource_Release(&((TestStream *)iface)->source->iface); }
static HRESULT WINAPI tstream_GetEvent(IMFMediaStream *iface, DWORD flags, IMFMediaEvent **event) { return IMFMediaEventQueue_GetEvent(((TestStream *)iface)->queue, flags, event); }
static HRESULT WINAPI tstream_BeginGetEvent(IMFMediaStream *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(((TestStream *)iface)->queue, callback, state);
}
static HRESULT WINAPI tstream_EndGetEvent(IMFMediaStream *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(((TestStream *)iface)->queue, result, event);
}
static HRESULT WINAPI tstream_QueueEvent(IMFMediaStream *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(((TestStream *)iface)->queue, type, extended, status, value);
}
static HRESULT WINAPI tstream_GetMediaSource(IMFMediaStream *iface, IMFMediaSource **source) {
  *source = &((TestStream *)iface)->source->iface;
  IMFMediaSource_AddRef(*source);
  return S_OK;
}
static HRESULT WINAPI tstream_GetStreamDescriptor(IMFMediaStream *iface, IMFStreamDescriptor **descriptor) {
  *descriptor = ((TestStream *)iface)->descriptor;
  IMFStreamDescriptor_AddRef(*descriptor);
  return S_OK;
}
static HRESULT WINAPI tstream_RequestSample(IMFMediaStream *iface, IUnknown *token) {
  TestStream *me = (TestStream *)iface;
  TestSource *source = me->source;
  PROPVARIANT value;
  HRESULT hr = S_OK;
  PropVariantInit(&value);
  EnterCriticalSection(&source->cs);
  if (source->shut_down) hr = MF_E_SHUTDOWN;
  else if (source->state == 0) hr = MF_E_MEDIA_SOURCE_WRONGSTATE;
  else if (me->ended) hr = MF_E_END_OF_STREAM;
  else {
    InterlockedIncrement(&me->requests);
    if (me->next == me->error_at) {
      me->error_at = -1;
      IMFMediaEventQueue_QueueEventParamVar(me->queue, MEError, &kNullGuid, E_ACCESSDENIED, &value);
    } else if (me->next >= me->total) {
      me->ended = TRUE;
      IMFMediaEventQueue_QueueEventParamVar(me->queue, MEEndOfStream, &kNullGuid, S_OK, &value);
      BOOL all = TRUE;
      for (int i = 0; i < 2; ++i)
        if (source->streams[i].active && !source->streams[i].ended) all = FALSE;
      if (all) {
        if (source->presentations_left > 0) {
          IMFPresentationDescriptor *next = NULL;
          --source->presentations_left;
          IMFPresentationDescriptor_Clone(source->presentation, &next);
          IMFMediaEventQueue_QueueEventParamUnk(source->queue, MENewPresentation, &kNullGuid, S_OK, (IUnknown *)next);
          IMFPresentationDescriptor_Release(next);
        }
        IMFMediaEventQueue_QueueEventParamVar(source->queue, MEEndOfPresentation, &kNullGuid, S_OK, &value);
      }
    } else {
      if (me->next == me->tick_at) {
        me->tick_at = -1;
        value.vt = VT_I8;
        value.hVal.QuadPart = me->next * UNIT;
        IMFMediaEventQueue_QueueEventParamVar(me->queue, MEStreamTick, &kNullGuid, S_OK, &value);
      }
      if (me->next == me->change_at) {
        IMFMediaType *changed = make_audio_type(WAVE_FORMAT_PCM, 2, 48000, 16);
        me->change_at = -1;
        IMFMediaEventQueue_QueueEventParamUnk(me->queue, MEStreamFormatChanged, &kNullGuid, S_OK, (IUnknown *)changed);
        IMFMediaType_Release(changed);
      }
      DWORD content[2] = {me->number, (DWORD)me->next};
      IMFSample *sample = make_sample((const BYTE *)content, sizeof content, me->next * UNIT, UNIT);
      if (token) IMFSample_SetUnknown(sample, &MFSampleExtension_Token, token);
      IMFMediaEventQueue_QueueEventParamUnk(me->queue, MEMediaSample, &kNullGuid, S_OK, (IUnknown *)sample);
      IMFSample_Release(sample);
      ++me->next;
    }
  }
  LeaveCriticalSection(&source->cs);
  return hr;
}
static const IMFMediaStreamVtbl tstream_vtbl = {tstream_QueryInterface, tstream_AddRef,       tstream_Release,             tstream_GetEvent,     tstream_BeginGetEvent,
                                                tstream_EndGetEvent,    tstream_QueueEvent,   tstream_GetMediaSource,      tstream_GetStreamDescriptor,
                                                tstream_RequestSample};

static HRESULT WINAPI tsource_QueryInterface(IMFMediaSource *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFMediaSource) || IsEqualGUID(riid, &IID_IMFMediaEventGenerator) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaSource_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI tsource_AddRef(IMFMediaSource *iface) { return (ULONG)InterlockedIncrement(&((TestSource *)iface)->ref); }
static ULONG WINAPI tsource_Release(IMFMediaSource *iface) {
  TestSource *me = (TestSource *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    for (int i = 0; i < 2; ++i) {
      IMFMediaEventQueue_Release(me->streams[i].queue);
      IMFStreamDescriptor_Release(me->streams[i].descriptor);
    }
    IMFMediaEventQueue_Release(me->queue);
    IMFPresentationDescriptor_Release(me->presentation);
    DeleteCriticalSection(&me->cs);
    free(me);
    InterlockedDecrement(&g_sources_alive);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI tsource_GetEvent(IMFMediaSource *iface, DWORD flags, IMFMediaEvent **event) { return IMFMediaEventQueue_GetEvent(((TestSource *)iface)->queue, flags, event); }
static HRESULT WINAPI tsource_BeginGetEvent(IMFMediaSource *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(((TestSource *)iface)->queue, callback, state);
}
static HRESULT WINAPI tsource_EndGetEvent(IMFMediaSource *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(((TestSource *)iface)->queue, result, event);
}
static HRESULT WINAPI tsource_QueueEvent(IMFMediaSource *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(((TestSource *)iface)->queue, type, extended, status, value);
}
static HRESULT WINAPI tsource_GetCharacteristics(IMFMediaSource *iface, DWORD *characteristics) {
  TestSource *me = (TestSource *)iface;
  if (me->shut_down) return MF_E_SHUTDOWN;
  *characteristics = me->characteristics;
  return S_OK;
}
static HRESULT WINAPI tsource_CreatePresentationDescriptor(IMFMediaSource *iface, IMFPresentationDescriptor **descriptor) {
  TestSource *me = (TestSource *)iface;
  if (me->shut_down) return MF_E_SHUTDOWN;
  return IMFPresentationDescriptor_Clone(me->presentation, descriptor);
}
static HRESULT WINAPI tsource_Start(IMFMediaSource *iface, IMFPresentationDescriptor *presentation, const GUID *format, const PROPVARIANT *position) {
  TestSource *me = (TestSource *)iface;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  InterlockedIncrement(&me->starts);
  const BOOL seek = position->vt == VT_I8 && me->state != 0;
  for (DWORD i = 0; i < 2; ++i) {
    TestStream *s = &me->streams[i];
    IMFStreamDescriptor *descriptor = NULL;
    BOOL selected = FALSE;
    IMFPresentationDescriptor_GetStreamDescriptorByIndex(presentation, i, &selected, &descriptor);
    if (descriptor) IMFStreamDescriptor_Release(descriptor);
    s->active = selected;
    if (!selected) continue;
    if (position->vt == VT_I8) s->next = position->hVal.QuadPart / UNIT;
    else if (s->ended || me->state == 0) s->next = 0;
    s->ended = FALSE;
    IMFMediaEventQueue_QueueEventParamUnk(me->queue, s->created ? MEUpdatedStream : MENewStream, &kNullGuid, S_OK, (IUnknown *)&s->iface);
    s->created = TRUE;
  }
  IMFMediaEventQueue_QueueEventParamVar(me->queue, seek ? MESourceSeeked : MESourceStarted, &kNullGuid, S_OK, position);
  for (int i = 0; i < 2; ++i)
    if (me->streams[i].active) IMFMediaEventQueue_QueueEventParamVar(me->streams[i].queue, seek ? MEStreamSeeked : MEStreamStarted, &kNullGuid, S_OK, position);
  me->state = 1;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI tsource_Stop(IMFMediaSource *iface) {
  TestSource *me = (TestSource *)iface;
  if (me->shut_down) return MF_E_SHUTDOWN;
  me->state = 0;
  return IMFMediaEventQueue_QueueEventParamVar(me->queue, MESourceStopped, &kNullGuid, S_OK, NULL);
}
static HRESULT WINAPI tsource_Pause(IMFMediaSource *iface) {
  TestSource *me = (TestSource *)iface;
  if (me->shut_down) return MF_E_SHUTDOWN;
  me->state = 2;
  return IMFMediaEventQueue_QueueEventParamVar(me->queue, MESourcePaused, &kNullGuid, S_OK, NULL);
}
static HRESULT WINAPI tsource_Shutdown(IMFMediaSource *iface) {
  TestSource *me = (TestSource *)iface;
  EnterCriticalSection(&me->cs);
  me->shut_down = TRUE;
  InterlockedIncrement(&me->shutdowns);
  LeaveCriticalSection(&me->cs);
  IMFMediaEventQueue_Shutdown(me->queue);
  for (int i = 0; i < 2; ++i) IMFMediaEventQueue_Shutdown(me->streams[i].queue);
  return S_OK;
}
static const IMFMediaSourceVtbl tsource_vtbl = {tsource_QueryInterface, tsource_AddRef,     tsource_Release,            tsource_GetEvent,
                                                tsource_BeginGetEvent,  tsource_EndGetEvent, tsource_QueueEvent,         tsource_GetCharacteristics,
                                                tsource_CreatePresentationDescriptor,       tsource_Start,              tsource_Stop,
                                                tsource_Pause,          tsource_Shutdown};

static TestSource *test_source_new(LONGLONG total0, LONGLONG total1) {
  TestSource *me = calloc(1, sizeof *me);
  IMFStreamDescriptor *descriptors[2];
  me->iface.lpVtbl = (IMFMediaSourceVtbl *)&tsource_vtbl;
  me->ref = 1;
  me->characteristics = MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE;
  InitializeCriticalSection(&me->cs);
  MFCreateEventQueue(&me->queue);
  for (DWORD i = 0; i < 2; ++i) {
    TestStream *s = &me->streams[i];
    IMFMediaType *type = i == 0 ? make_audio_type(WAVE_FORMAT_PCM, 2, 44100, 16) : make_type(&MFMediaType_Video, &kSubtypeCoded);
    IMFMediaTypeHandler *handler = NULL;
    s->iface.lpVtbl = (IMFMediaStreamVtbl *)&tstream_vtbl;
    s->source = me;
    s->number = i;
    s->total = i == 0 ? total0 : total1;
    s->tick_at = s->change_at = s->error_at = -1;
    MFCreateEventQueue(&s->queue);
    MFCreateStreamDescriptor(i == 0 ? 11 : 22, 1, &type, &s->descriptor);
    IMFStreamDescriptor_GetMediaTypeHandler(s->descriptor, &handler);
    IMFMediaTypeHandler_SetCurrentMediaType(handler, type);
    IMFMediaTypeHandler_Release(handler);
    IMFMediaType_Release(type);
    descriptors[i] = s->descriptor;
  }
  IMFStreamDescriptor_SetString(descriptors[0], &MF_SD_LANGUAGE, L"en");
  MFCreatePresentationDescriptor(2, descriptors, &me->presentation);
  IMFPresentationDescriptor_SelectStream(me->presentation, 0);
  IMFPresentationDescriptor_SelectStream(me->presentation, 1);
  IMFPresentationDescriptor_SetUINT64(me->presentation, &MF_PD_DURATION, (UINT64)(total0 * UNIT));
  InterlockedIncrement(&g_sources_alive);
  return me;
}

/* ---- A transform of this program ----
 * One input of (major, input subtype), one output of (major, output subtype); every byte of a sample is inverted. It keeps one sample back: the second
 * input brings the first output, so the last sample comes out only when it is drained. */

typedef struct TestTransform {
  IMFTransform iface;
  LONG ref;
  GUID major, in_subtype, out_subtype;
  IMFMediaType *input, *output;
  IMFSample *held[2];
  int count;
  BOOL draining;
  LONG drains, flushes;
} TestTransform;
static LONG g_transform_drains, g_transform_flushes, g_transforms_made;

static HRESULT WINAPI tt_QueryInterface(IMFTransform *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFTransform) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFTransform_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI tt_AddRef(IMFTransform *iface) { return (ULONG)InterlockedIncrement(&((TestTransform *)iface)->ref); }
static void tt_drop(TestTransform *me) {
  for (int i = 0; i < me->count; ++i) IMFSample_Release(me->held[i]);
  me->count = 0;
}
static ULONG WINAPI tt_Release(IMFTransform *iface) {
  TestTransform *me = (TestTransform *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    tt_drop(me);
    if (me->input) IMFMediaType_Release(me->input);
    if (me->output) IMFMediaType_Release(me->output);
    free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI tt_GetStreamLimits(IMFTransform *iface, DWORD *in_min, DWORD *in_max, DWORD *out_min, DWORD *out_max) {
  *in_min = *in_max = *out_min = *out_max = 1;
  return S_OK;
}
static HRESULT WINAPI tt_GetStreamCount(IMFTransform *iface, DWORD *inputs, DWORD *outputs) {
  *inputs = *outputs = 1;
  return S_OK;
}
static HRESULT WINAPI tt_GetStreamIDs(IMFTransform *iface, DWORD in_size, DWORD *inputs, DWORD out_size, DWORD *outputs) { return E_NOTIMPL; }
static HRESULT WINAPI tt_GetInputStreamInfo(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info) {
  memset(info, 0, sizeof *info);
  return S_OK;
}
static HRESULT WINAPI tt_GetOutputStreamInfo(IMFTransform *iface, DWORD id, MFT_OUTPUT_STREAM_INFO *info) {
  memset(info, 0, sizeof *info);
  info->dwFlags = MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
  return S_OK;
}
static HRESULT WINAPI tt_GetAttributes(IMFTransform *iface, IMFAttributes **attributes) { return E_NOTIMPL; }
static HRESULT WINAPI tt_GetInputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) { return E_NOTIMPL; }
static HRESULT WINAPI tt_GetOutputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) { return E_NOTIMPL; }
static HRESULT WINAPI tt_DeleteInputStream(IMFTransform *iface, DWORD id) { return E_NOTIMPL; }
static HRESULT WINAPI tt_AddInputStreams(IMFTransform *iface, DWORD count, DWORD *ids) { return E_NOTIMPL; }
static HRESULT WINAPI tt_GetInputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  if (index) return MF_E_NO_MORE_TYPES;
  *type = make_type(&me->major, &me->in_subtype);
  return S_OK;
}
static HRESULT WINAPI tt_GetOutputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  if (index) return MF_E_NO_MORE_TYPES;
  *type = make_type(&me->major, &me->out_subtype);
  return S_OK;
}
static HRESULT tt_set(TestTransform *me, IMFMediaType **slot, const GUID *subtype, IMFMediaType *type, DWORD flags) {
  GUID major, got;
  if (!type) {
    if (*slot) IMFMediaType_Release(*slot);
    *slot = NULL;
    return S_OK;
  }
  if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &got)) ||
      !IsEqualGUID(&major, &me->major) || !IsEqualGUID(&got, subtype)) {
    return MF_E_INVALIDMEDIATYPE;
  }
  if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;
  if (*slot) IMFMediaType_Release(*slot);
  *slot = type;
  IMFMediaType_AddRef(type);
  return S_OK;
}
static HRESULT WINAPI tt_SetInputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  TestTransform *me = (TestTransform *)iface;
  return tt_set(me, &me->input, &me->in_subtype, type, flags);
}
static HRESULT WINAPI tt_SetOutputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  TestTransform *me = (TestTransform *)iface;
  return tt_set(me, &me->output, &me->out_subtype, type, flags);
}
static HRESULT WINAPI tt_GetInputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  if (!me->input) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *type = me->input;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI tt_GetOutputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) {
  TestTransform *me = (TestTransform *)iface;
  if (!me->output) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *type = me->output;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI tt_GetInputStatus(IMFTransform *iface, DWORD id, DWORD *flags) {
  *flags = ((TestTransform *)iface)->count < 2 ? MFT_INPUT_STATUS_ACCEPT_DATA : 0;
  return S_OK;
}
static HRESULT WINAPI tt_GetOutputStatus(IMFTransform *iface, DWORD *flags) { return E_NOTIMPL; }
static HRESULT WINAPI tt_SetOutputBounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper) { return E_NOTIMPL; }
static HRESULT WINAPI tt_ProcessEvent(IMFTransform *iface, DWORD id, IMFMediaEvent *event) { return E_NOTIMPL; }
static HRESULT WINAPI tt_ProcessMessage(IMFTransform *iface, MFT_MESSAGE_TYPE message, ULONG_PTR param) {
  TestTransform *me = (TestTransform *)iface;
  if (message == MFT_MESSAGE_COMMAND_DRAIN) {
    me->draining = TRUE;
    InterlockedIncrement(&g_transform_drains);
  } else if (message == MFT_MESSAGE_COMMAND_FLUSH) {
    tt_drop(me);
    me->draining = FALSE;
    InterlockedIncrement(&g_transform_flushes);
  }
  return S_OK;
}
static HRESULT WINAPI tt_ProcessInput(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags) {
  TestTransform *me = (TestTransform *)iface;
  if (!me->input || !me->output) return MF_E_TRANSFORM_TYPE_NOT_SET;
  if (me->count == 2) return MF_E_NOTACCEPTING;
  me->held[me->count++] = sample;
  IMFSample_AddRef(sample);
  me->draining = FALSE;
  return S_OK;
}
static HRESULT WINAPI tt_ProcessOutput(IMFTransform *iface, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *outputs, DWORD *status) {
  TestTransform *me = (TestTransform *)iface;
  static BYTE bytes[0x10000];
  LONGLONG time = 0, duration = 0;
  *status = 0;
  if (!(me->count == 2 || (me->draining && me->count))) {
    me->draining = FALSE;
    return MF_E_TRANSFORM_NEED_MORE_INPUT;
  }
  IMFSample *sample = me->held[0];
  me->held[0] = me->held[1];
  --me->count;
  const DWORD length = sample_bytes(sample, bytes, sizeof bytes);
  for (DWORD i = 0; i < length; ++i) bytes[i] = (BYTE)~bytes[i];
  IMFSample_GetSampleTime(sample, &time);
  IMFSample_GetSampleDuration(sample, &duration);
  IMFSample_Release(sample);
  outputs[0].pSample = make_sample(bytes, length, time, duration);
  outputs[0].dwStatus = 0;
  outputs[0].pEvents = NULL;
  return S_OK;
}
static const IMFTransformVtbl tt_vtbl = {
  tt_QueryInterface,       tt_AddRef,                 tt_Release,              tt_GetStreamLimits,          tt_GetStreamCount,           tt_GetStreamIDs,
  tt_GetInputStreamInfo,   tt_GetOutputStreamInfo,    tt_GetAttributes,        tt_GetInputStreamAttributes, tt_GetOutputStreamAttributes, tt_DeleteInputStream,
  tt_AddInputStreams,      tt_GetInputAvailableType,  tt_GetOutputAvailableType, tt_SetInputType,           tt_SetOutputType,            tt_GetInputCurrentType,
  tt_GetOutputCurrentType, tt_GetInputStatus,         tt_GetOutputStatus,      tt_SetOutputBounds,          tt_ProcessEvent,             tt_ProcessMessage,
  tt_ProcessInput,         tt_ProcessOutput,
};
static IMFTransform *test_transform_new(const GUID *major, const GUID *in_subtype, const GUID *out_subtype) {
  TestTransform *me = calloc(1, sizeof *me);
  me->iface.lpVtbl = (IMFTransformVtbl *)&tt_vtbl;
  me->ref = 1;
  me->major = *major;
  me->in_subtype = *in_subtype;
  me->out_subtype = *out_subtype;
  InterlockedIncrement(&g_transforms_made);
  return &me->iface;
}
typedef struct TransformFactory {
  IClassFactory iface;
  GUID major, in_subtype, out_subtype;
} TransformFactory;
static HRESULT WINAPI tf_QueryInterface(IClassFactory *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IClassFactory) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI tf_AddRef(IClassFactory *iface) { return 2; }
static ULONG WINAPI tf_Release(IClassFactory *iface) { return 1; }
static HRESULT WINAPI tf_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out) {
  TransformFactory *me = (TransformFactory *)iface;
  IMFTransform *transform = test_transform_new(&me->major, &me->in_subtype, &me->out_subtype);
  const HRESULT hr = IMFTransform_QueryInterface(transform, riid, out);
  IMFTransform_Release(transform);
  return hr;
}
static HRESULT WINAPI tf_LockServer(IClassFactory *iface, BOOL lock) { return S_OK; }
static const IClassFactoryVtbl tf_vtbl = {tf_QueryInterface, tf_AddRef, tf_Release, tf_CreateInstance, tf_LockServer};

/* ---- 1. The source reader, synchronous ---- */

typedef struct Read {
  HRESULT hr;
  DWORD index, flags;
  LONGLONG time;
  DWORD stream, number;      /* the sample's content (0xffffffff: no sample) */
  BYTE raw[8];
  DWORD length;
} Read;
static Read read_one(IMFSourceReader *reader, DWORD index, DWORD control) {
  Read r;
  IMFSample *sample = NULL;
  memset(&r, 0, sizeof r);
  r.stream = r.number = 0xffffffff;
  r.hr = IMFSourceReader_ReadSample(reader, index, control, &r.index, &r.flags, &r.time, &sample);
  if (sample) {
    r.length = sample_bytes(sample, r.raw, sizeof r.raw);
    memcpy(&r.stream, r.raw, 4);
    memcpy(&r.number, r.raw + 4, 4);
    IMFSample_Release(sample);
  }
  return r;
}
static BOOL read_is(const Read *r, DWORD index, DWORD number) {
  const BOOL ok = r->hr == S_OK && r->index == index && r->flags == 0 && r->time == (LONGLONG)number * UNIT && r->stream == index && r->number == number;
  if (!ok) printf("mfreadwritetest:   (read: hr 0x%08lx index %lu flags 0x%lx time %ld content %lu/%lu; expected stream %lu sample %lu)\n", (unsigned long)r->hr,
                  (unsigned long)r->index, (unsigned long)r->flags, (long)r->time, (unsigned long)r->stream, (unsigned long)r->number, (unsigned long)index,
                  (unsigned long)number);
  return ok;
}
static BOOL read_is_end(const Read *r, DWORD index) {
  const BOOL ok = r->hr == S_OK && r->index == index && r->flags == MF_SOURCE_READERF_ENDOFSTREAM && r->stream == 0xffffffff;
  if (!ok) printf("mfreadwritetest:   (read: hr 0x%08lx index %lu flags 0x%lx; expected the end of stream %lu)\n", (unsigned long)r->hr, (unsigned long)r->index,
                  (unsigned long)r->flags, (unsigned long)index);
  return ok;
}
static HRESULT seek_reader(IMFSourceReader *reader, LONGLONG time) {
  PROPVARIANT position;
  PropVariantInit(&position);
  position.vt = VT_I8;
  position.hVal.QuadPart = time;
  return IMFSourceReader_SetCurrentPosition(reader, &kNullGuid, &position);
}
/* Waits until every test source is gone (the work queue threads may hold the last references for a moment). */
static BOOL sources_gone(void) {
  for (int i = 0; i < 300 && g_sources_alive; ++i) Sleep(10);
  return g_sources_alive == 0;
}

static void test_reader_basics(void) {
  TestSource *source = test_source_new(5, 4);
  IMFSourceReader *reader = (IMFSourceReader *)(ULONG_PTR)1;
  IMFSourceReaderEx *ex = NULL;
  IMFMediaType *type = NULL;
  IMFMediaSource *got_source = NULL;
  IUnknown *unknown = NULL;
  PROPVARIANT value;
  BOOL selected = FALSE;
  DWORD flags = 0, index = 0;
  IMFSample *sample = NULL;
  Read r;

  check(MFCreateSourceReaderFromMediaSource(NULL, NULL, &reader) == E_POINTER && reader == NULL, "MFCreateSourceReaderFromMediaSource without a source is E_POINTER and clears the result");
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, NULL), E_POINTER, "... and without a result E_POINTER");
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, &reader), S_OK, "MFCreateSourceReaderFromMediaSource");
  if (!reader) return;
  check(IMFSourceReader_QueryInterface(reader, &IID_IMFSourceReaderEx, (void **)&ex) == S_OK && ex, "the reader is an IMFSourceReaderEx");
  check(IMFSourceReader_QueryInterface(reader, &IID_IMFMediaSource, (void **)&unknown) == E_NOINTERFACE && !unknown, "... and nothing it is not");
  check(source->starts == 0, "making a reader does not start the source");

  /* Stream selection and indices. */
  check(IMFSourceReader_GetStreamSelection(reader, 0, &selected) == S_OK && selected, "stream 0 is selected, as the presentation selects it");
  check(IMFSourceReader_GetStreamSelection(reader, 1, &selected) == S_OK && selected, "stream 1 too");
  check_hr(IMFSourceReader_GetStreamSelection(reader, 2, &selected), MF_E_INVALIDSTREAMNUMBER, "GetStreamSelection of a stream there is not: MF_E_INVALIDSTREAMNUMBER");
  check(IMFSourceReader_GetStreamSelection(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, &selected) == S_OK && selected, "MF_SOURCE_READER_FIRST_AUDIO_STREAM is a stream");
  check(IMFSourceReader_GetStreamSelection(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &selected) == S_OK && selected, "MF_SOURCE_READER_FIRST_VIDEO_STREAM is a stream");
  check_hr(IMFSourceReader_GetStreamSelection(reader, 0, NULL), E_POINTER, "GetStreamSelection(NULL) is E_POINTER");
  check_hr(IMFSourceReader_SetStreamSelection(reader, 9, TRUE), MF_E_INVALIDSTREAMNUMBER, "SetStreamSelection of a stream there is not");

  /* Types. */
  check(IMFSourceReader_GetNativeMediaType(reader, 0, 0, &type) == S_OK && type_has_subtype(type, &MFAudioFormat_PCM), "GetNativeMediaType(0, 0) is the PCM type");
  if (type) {
    IMFMediaTypeHandler *handler = NULL;
    IMFMediaType *original = NULL;
    IMFStreamDescriptor_GetMediaTypeHandler(source->streams[0].descriptor, &handler);
    IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 0, &original);
    check(original != type, "... a copy, not the source's object");
    if (original) IMFMediaType_Release(original);
    IMFMediaTypeHandler_Release(handler);
    IMFMediaType_Release(type);
  }
  type = (IMFMediaType *)(ULONG_PTR)1;
  check(IMFSourceReader_GetNativeMediaType(reader, 0, 1, &type) == MF_E_NO_MORE_TYPES && !type, "GetNativeMediaType past the last type: MF_E_NO_MORE_TYPES");
  check_hr(IMFSourceReader_GetNativeMediaType(reader, 5, 0, &type), MF_E_INVALIDSTREAMNUMBER, "GetNativeMediaType of a stream there is not");
  check(IMFSourceReader_GetNativeMediaType(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, MF_SOURCE_READER_CURRENT_TYPE_INDEX, &type) == S_OK &&
          type_has_subtype(type, &kSubtypeCoded), "GetNativeMediaType(first video, MF_SOURCE_READER_CURRENT_TYPE_INDEX)");
  if (type) IMFMediaType_Release(type);
  check(IMFSourceReader_GetCurrentMediaType(reader, 0, &type) == S_OK && type_has_subtype(type, &MFAudioFormat_PCM), "GetCurrentMediaType(0) is the native type at first");
  if (type) IMFMediaType_Release(type);
  check_hr(IMFSourceReader_GetCurrentMediaType(reader, 2, &type), MF_E_INVALIDSTREAMNUMBER, "GetCurrentMediaType of a stream there is not");
  check_hr(IMFSourceReader_GetCurrentMediaType(reader, 0, NULL), E_POINTER, "GetCurrentMediaType(NULL)");

  /* Presentation attributes and services. */
  check(IMFSourceReader_GetPresentationAttribute(reader, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &value) == S_OK && value.vt == VT_UI8 &&
          value.uhVal.QuadPart == 5 * UNIT, "GetPresentationAttribute(MF_PD_DURATION)");
  check(IMFSourceReader_GetPresentationAttribute(reader, MF_SOURCE_READER_MEDIASOURCE, &MF_SOURCE_READER_MEDIASOURCE_CHARACTERISTICS, &value) == S_OK &&
          value.vt == VT_UI4 && value.ulVal == (MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE), "GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE_CHARACTERISTICS)");
  check(IMFSourceReader_GetPresentationAttribute(reader, 0, &MF_SD_LANGUAGE, &value) == S_OK && value.vt == VT_LPWSTR && !wcscmp(value.pwszVal, L"en"),
        "GetPresentationAttribute of a stream reads its descriptor");
  PropVariantClear(&value);
  check_hr(IMFSourceReader_GetPresentationAttribute(reader, 1, &MF_SD_LANGUAGE, &value), MF_E_ATTRIBUTENOTFOUND, "... an attribute it has not: MF_E_ATTRIBUTENOTFOUND");
  check_hr(IMFSourceReader_GetPresentationAttribute(reader, 7, &MF_SD_LANGUAGE, &value), MF_E_INVALIDSTREAMNUMBER, "... a stream there is not");
  check(IMFSourceReader_GetServiceForStream(reader, MF_SOURCE_READER_MEDIASOURCE, &kNullGuid, &IID_IMFMediaSource, (void **)&got_source) == S_OK &&
          got_source == &source->iface, "GetServiceForStream(MF_SOURCE_READER_MEDIASOURCE) gives the media source");
  if (got_source) IMFMediaSource_Release(got_source);
  check_hr(IMFSourceReader_GetServiceForStream(reader, 9, &kNullGuid, &IID_IUnknown, (void **)&unknown), MF_E_INVALIDSTREAMNUMBER, "GetServiceForStream of a stream there is not");

  /* Reading one stream to its end. */
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, NULL, NULL, &sample), E_POINTER, "ReadSample without the flags in synchronous mode: E_POINTER");
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, &flags, NULL, NULL), E_POINTER, "ReadSample without the sample in synchronous mode: E_POINTER");
  check(IMFSourceReader_ReadSample(reader, 7, 0, &index, &flags, NULL, &sample) == MF_E_INVALIDSTREAMNUMBER && (flags & MF_SOURCE_READERF_ERROR) && !sample,
        "ReadSample of a stream there is not: MF_E_INVALIDSTREAMNUMBER, the error flag");
  check_hr(IMFSourceReader_SetStreamSelection(reader, 1, FALSE), S_OK, "SetStreamSelection(1, FALSE)");
  check(IMFSourceReader_GetStreamSelection(reader, 1, &selected) == S_OK && !selected, "... is read back");
  r = read_one(reader, 1, 0);
  check(r.hr == MF_E_INVALIDREQUEST && (r.flags & MF_SOURCE_READERF_ERROR), "ReadSample of a deselected stream: MF_E_INVALIDREQUEST, the error flag");
  BOOL all = TRUE;
  for (DWORD i = 0; i < 5; ++i) {
    r = read_one(reader, 0, 0);
    all = read_is(&r, 0, i) && all;
  }
  check(all, "five reads give the five samples of stream 0, each with its time and content");
  check(source->starts == 1, "the first read started the source, once");
  check(source->streams[1].requests == 0, "the deselected stream was never asked for a sample");
  r = read_one(reader, 0, 0);
  check(read_is_end(&r, 0), "the sixth read: MF_SOURCE_READERF_ENDOFSTREAM and no sample");
  r = read_one(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0);
  check(read_is_end(&r, 0), "... and so every read after it (by MF_SOURCE_READER_FIRST_AUDIO_STREAM: the stream's number comes back)");

  /* Seeking. */
  PropVariantInit(&value);
  value.vt = VT_I8;
  value.hVal.QuadPart = 2 * UNIT;
  check_hr(IMFSourceReader_SetCurrentPosition(reader, &MF_PD_DURATION, &value), MF_E_UNSUPPORTED_TIME_FORMAT, "SetCurrentPosition with a time format that is not GUID_NULL");
  check_hr(seek_reader(reader, 2 * UNIT), S_OK, "SetCurrentPosition after the end");
  all = TRUE;
  for (DWORD i = 2; i < 5; ++i) {
    r = read_one(reader, 0, 0);
    all = read_is(&r, 0, i) && all;
  }
  r = read_one(reader, 0, 0);
  check(all && read_is_end(&r, 0), "... reads go on from the new position to the end");

  /* Any stream, and Flush. */
  check_hr(IMFSourceReader_SetStreamSelection(reader, MF_SOURCE_READER_ALL_STREAMS, TRUE), S_OK, "SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, TRUE)");
  check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0)");
  r = read_one(reader, MF_SOURCE_READER_ANY_STREAM, 0);
  check(r.hr == S_OK && r.index < 2 && r.number == 0 && r.stream == r.index, "ReadSample(MF_SOURCE_READER_ANY_STREAM) gives the first sample of one of the streams");
  const DWORD other = r.index < 2 ? 1 - r.index : 0;
  Sleep(100);      /* (the other stream's first sample has been asked for too, and arrives) */
  check_hr(IMFSourceReader_Flush(reader, MF_SOURCE_READER_ALL_STREAMS), S_OK, "Flush(MF_SOURCE_READER_ALL_STREAMS)");
  r = read_one(reader, other, 0);
  check(read_is(&r, other, 1), "... threw the other stream's waiting sample away: its next read gives the one after");
  check_hr(IMFSourceReader_Flush(reader, 5), MF_E_INVALIDSTREAMNUMBER, "Flush of a stream there is not");
  check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0) again");
  DWORD counts[2] = {0, 0};
  all = TRUE;
  for (int i = 0; i < 9; ++i) {
    r = read_one(reader, MF_SOURCE_READER_ANY_STREAM, 0);
    if (r.hr != S_OK || r.index > 1 || r.flags || r.number != counts[r.index] || r.stream != r.index || r.time != (LONGLONG)r.number * UNIT) all = FALSE;
    else ++counts[r.index];
  }
  check(all && counts[0] == 5 && counts[1] == 4, "reading any stream gives every sample of both streams, each stream's in order");
  r = read_one(reader, MF_SOURCE_READER_ANY_STREAM, 0);
  check(r.hr == S_OK && r.flags == MF_SOURCE_READERF_ENDOFSTREAM && r.stream == 0xffffffff, "... and then the end of the stream");

  /* Released: the source is shut down, and let go of. */
  if (ex) IMFSourceReaderEx_Release(ex);
  check(IMFSourceReader_Release(reader) == 0, "the reader's last reference");
  check(source->shutdowns == 1, "... shut the media source down");
  IMFMediaSource_Release(&source->iface);
  check(sources_gone(), "... and nothing holds the source any more");

  /* A source that cannot seek; a source the program keeps. */
  IMFAttributes *attributes = NULL;
  source = test_source_new(2, 2);
  source->characteristics = 0;
  MFCreateAttributes(&attributes, 1);
  IMFAttributes_SetUINT32(attributes, &MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, 1);
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, attributes, &reader), S_OK, "a reader with MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN");
  IMFAttributes_Release(attributes);
  if (reader) {
    check_hr(seek_reader(reader, 0), MF_E_INVALIDREQUEST, "SetCurrentPosition on a source without MFMEDIASOURCE_CAN_SEEK: MF_E_INVALIDREQUEST");
    r = read_one(reader, 1, 0);
    check(read_is(&r, 1, 0), "it reads");
    IMFSourceReader_Release(reader);
    check(source->shutdowns == 0, "releasing it does not shut the source down");
  }
  IMFMediaSource_Shutdown(&source->iface);
  IMFMediaSource_Release(&source->iface);
  check(sources_gone(), "... and the source goes when the program shuts it down");
}

/* ---- 2. Ticks, format changes, errors, a second presentation ---- */

static void test_reader_events(void) {
  TestSource *source = test_source_new(4, 1);
  IMFSourceReader *reader = NULL;
  IMFMediaType *type = NULL;
  UINT32 rate = 0;
  Read r;

  source->streams[0].tick_at = 2;
  source->streams[0].change_at = 3;
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, &reader), S_OK, "a reader over a source with a gap and a change of format");
  if (reader) {
    r = read_one(reader, 0, 0);
    BOOL ok = read_is(&r, 0, 0);
    r = read_one(reader, 0, 0);
    check(ok && read_is(&r, 0, 1), "the samples before the gap");
    r = read_one(reader, 0, 0);
    check(r.hr == S_OK && r.flags == MF_SOURCE_READERF_STREAMTICK && r.stream == 0xffffffff && r.time == 2 * UNIT && r.index == 0,
          "MEStreamTick: a read with MF_SOURCE_READERF_STREAMTICK, the tick's time and no sample");
    r = read_one(reader, 0, 0);
    check(read_is(&r, 0, 2), "the sample after the gap");
    r = read_one(reader, 0, 0);
    check(r.hr == S_OK && r.number == 3 && r.flags == (MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED),
          "MEStreamFormatChanged: the next sample has the native and current type changed flags");
    check(IMFSourceReader_GetCurrentMediaType(reader, 0, &type) == S_OK && IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate) == S_OK && rate == 48000,
          "... and the current type is the new one");
    if (type) IMFMediaType_Release(type);
    r = read_one(reader, 0, 0);
    check(read_is_end(&r, 0), "the flags are given once: the end has only its own");
    IMFSourceReader_Release(reader);
  }
  IMFMediaSource_Release(&source->iface);

  source = test_source_new(4, 1);
  source->streams[0].error_at = 1;
  reader = NULL;
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, &reader), S_OK, "a reader over a source whose stream fails");
  if (reader) {
    r = read_one(reader, 0, 0);
    check(read_is(&r, 0, 0), "the sample before the failure");
    r = read_one(reader, 0, 0);
    check(r.hr == E_ACCESSDENIED && r.flags == MF_SOURCE_READERF_ERROR && r.stream == 0xffffffff, "the stream's MEError: the read fails with its status and MF_SOURCE_READERF_ERROR");
    r = read_one(reader, 0, 0);
    check(r.hr == E_ACCESSDENIED && r.flags == MF_SOURCE_READERF_ERROR, "... and so does the next");
    r = read_one(reader, 1, 0);
    check(read_is(&r, 1, 0), "the other stream still reads");
    IMFSourceReader_Release(reader);
  }
  IMFMediaSource_Release(&source->iface);

  source = test_source_new(2, 1);
  source->presentations_left = 1;
  reader = NULL;
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, &reader), S_OK, "a reader over a source with two presentations");
  if (reader) {
    IMFSourceReader_SetStreamSelection(reader, 1, FALSE);
    r = read_one(reader, 0, 0);
    BOOL ok = read_is(&r, 0, 0);
    r = read_one(reader, 0, 0);
    check(ok && read_is(&r, 0, 1), "the first presentation's samples");
    /* (the end of the stream and the new presentation come from two event queues: the end may be read once before the reader knows of the next) */
    DWORD flags = 0;
    for (int i = 0; i < 50 && !(flags & MF_SOURCE_READERF_NEWSTREAM); ++i) {
      r = read_one(reader, 0, 0);
      flags = r.flags;
      if (r.hr != S_OK || (flags != MF_SOURCE_READERF_ENDOFSTREAM && flags != MF_SOURCE_READERF_NEWSTREAM)) break;
      if (!(flags & MF_SOURCE_READERF_NEWSTREAM)) Sleep(20);
    }
    check(r.hr == S_OK && flags == MF_SOURCE_READERF_NEWSTREAM && r.stream == 0xffffffff, "MENewPresentation: at the end a read has MF_SOURCE_READERF_NEWSTREAM");
    BOOL selected = FALSE;
    check(IMFSourceReader_GetStreamSelection(reader, 1, &selected) == S_OK && selected, "... the streams are selected as the new presentation selects them");
    r = read_one(reader, 0, 0);
    ok = read_is(&r, 0, 0);
    r = read_one(reader, 0, 0);
    ok = read_is(&r, 0, 1) && ok;
    check(ok, "... and its samples are read");
    IMFSourceReader_Release(reader);
  }
  IMFMediaSource_Release(&source->iface);
  check(sources_gone(), "the three sources are gone");
}

/* ---- 3. A decoder put in by SetCurrentMediaType, draining, IMFSourceReaderEx ---- */

static BOOL decoded_is(const Read *r, DWORD number) {
  DWORD content[2];
  memcpy(content, r->raw, sizeof content);
  const BOOL ok = r->hr == S_OK && r->index == 1 && r->flags == 0 && r->time == (LONGLONG)number * UNIT && r->length == 8 && content[0] == ~(DWORD)1 && content[1] == ~number;
  if (!ok) printf("mfreadwritetest:   (decoded read: hr 0x%08lx flags 0x%lx time %ld content %08lx %08lx; expected sample %lu)\n", (unsigned long)r->hr,
                  (unsigned long)r->flags, (long)r->time, (unsigned long)content[0], (unsigned long)content[1], (unsigned long)number);
  return ok;
}
static void test_reader_decoder(void) {
  TestSource *source = test_source_new(3, 4);
  IMFSourceReader *reader = NULL;
  IMFSourceReaderEx *ex = NULL;
  IMFMediaType *decoded = make_type(&MFMediaType_Video, &kSubtypeDecoded), *other = make_type(&MFMediaType_Video, &kSubtypeOther);
  IMFMediaType *audio = make_audio_type(WAVE_FORMAT_PCM, 2, 44100, 16), *coded = make_type(&MFMediaType_Video, &kSubtypeCoded), *type = NULL;
  IMFTransform *transform = NULL;
  TransformFactory factory = {{(IClassFactoryVtbl *)&tf_vtbl}, MFMediaType_Video, kSubtypeCoded, kSubtypeDecoded};
  const MFT_REGISTER_TYPE_INFO in_info = {MFMediaType_Video, kSubtypeCoded}, out_info = {MFMediaType_Video, kSubtypeDecoded};
  GUID category;
  DWORD reserved = 0, flags = 0;
  Read r;

  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, NULL, &reader), S_OK, "a reader over a source with a coded stream");
  if (!reader) return;
  IMFSourceReader_QueryInterface(reader, &IID_IMFSourceReaderEx, (void **)&ex);
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, &reserved, decoded), E_INVALIDARG, "SetCurrentMediaType with the reserved parameter set: E_INVALIDARG");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, NULL), E_POINTER, "SetCurrentMediaType without a type: E_POINTER");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 4, NULL, decoded), MF_E_INVALIDSTREAMNUMBER, "SetCurrentMediaType of a stream there is not");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, audio), MF_E_INVALIDMEDIATYPE, "SetCurrentMediaType with another major type: MF_E_INVALIDMEDIATYPE");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, decoded), MF_E_TOPO_CODEC_NOT_FOUND, "SetCurrentMediaType with no decoder for the stream: MF_E_TOPO_CODEC_NOT_FOUND");
  check(IMFSourceReader_GetCurrentMediaType(reader, 1, &type) == S_OK && type_has_subtype(type, &kSubtypeCoded), "... the current type is unchanged");
  if (type) IMFMediaType_Release(type);
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, coded), S_OK, "SetCurrentMediaType with the native type");
  check_hr(IMFSourceReader_GetServiceForStream(reader, 1, &kNullGuid, &IID_IMFTransform, (void **)&transform), E_NOINTERFACE, "GetServiceForStream of a stream without a transform: E_NOINTERFACE");
  if (ex) check_hr(IMFSourceReaderEx_GetTransformForStream(ex, 1, 0, &category, &transform), MF_E_INVALIDINDEX, "GetTransformForStream of a stream without a transform: MF_E_INVALIDINDEX");

  check_hr(MFTRegisterLocal(&factory.iface, &MFT_CATEGORY_VIDEO_DECODER, L"test decoder", MFT_ENUM_FLAG_SYNCMFT, 1, &in_info, 1, &out_info), S_OK, "MFTRegisterLocal of a decoder");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, other), MF_E_INVALIDMEDIATYPE, "SetCurrentMediaType with a type no decoder of the stream makes: MF_E_INVALIDMEDIATYPE");
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, decoded), S_OK, "SetCurrentMediaType with the decoder's output: the decoder is put in");
  check(IMFSourceReader_GetCurrentMediaType(reader, 1, &type) == S_OK && type_has_subtype(type, &kSubtypeDecoded), "... and the current type is its output");
  if (type) IMFMediaType_Release(type);
  check(IMFSourceReader_GetNativeMediaType(reader, 1, MF_SOURCE_READER_CURRENT_TYPE_INDEX, &type) == S_OK && type_has_subtype(type, &kSubtypeCoded), "... the native type is still the coded one");
  if (type) IMFMediaType_Release(type);
  transform = NULL;
  check(IMFSourceReader_GetServiceForStream(reader, 1, &kNullGuid, &IID_IMFTransform, (void **)&transform) == S_OK && transform, "GetServiceForStream gives the decoder");
  if (transform) IMFTransform_Release(transform);
  if (ex) {
    transform = NULL;
    check(IMFSourceReaderEx_GetTransformForStream(ex, 1, 0, &category, &transform) == S_OK && transform && IsEqualGUID(&category, &MFT_CATEGORY_VIDEO_DECODER),
          "GetTransformForStream gives it with its category");
    if (transform) IMFTransform_Release(transform);
    check_hr(IMFSourceReaderEx_GetTransformForStream(ex, 1, 1, &category, &transform), MF_E_INVALIDINDEX, "... and MF_E_INVALIDINDEX past it");
  }

  /* The decoder keeps a sample back: the last one comes out when the stream ends and the decoder is drained. */
  BOOL all = TRUE;
  for (DWORD i = 0; i < 4; ++i) {
    r = read_one(reader, 1, 0);
    all = decoded_is(&r, i) && all;
  }
  check(all, "the four samples come decoded, the last one drained out of the decoder at the end of the stream");
  check(g_transform_drains >= 1, "... the decoder was told to drain");
  r = read_one(reader, 1, 0);
  check(read_is_end(&r, 1), "... and then the end of the stream");

  /* MF_SOURCE_READER_CONTROLF_DRAIN: what the decoder holds, without asking the source for more. */
  check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0) with a decoder");
  check(g_transform_flushes >= 1, "... flushed the decoder");
  r = read_one(reader, 1, 0);
  check(decoded_is(&r, 0), "the first decoded sample again");
  const LONG requests = source->streams[1].requests;
  r = read_one(reader, 1, MF_SOURCE_READER_CONTROLF_DRAIN);
  check(decoded_is(&r, 1) && source->streams[1].requests == requests, "a read with MF_SOURCE_READER_CONTROLF_DRAIN gives the sample the decoder held and asks the source for none");
  r = read_one(reader, 1, MF_SOURCE_READER_CONTROLF_DRAIN);
  check(r.hr == S_OK && r.flags == 0 && r.stream == 0xffffffff && source->streams[1].requests == requests, "... and with nothing held, nothing");
  r = read_one(reader, 1, 0);
  BOOL ok = decoded_is(&r, 2);
  r = read_one(reader, 1, 0);
  ok = decoded_is(&r, 3) && ok;
  r = read_one(reader, 1, 0);
  check(ok && read_is_end(&r, 1), "the stream reads on to its end");

  /* Back to the native type: the decoder goes. */
  check_hr(IMFSourceReader_SetCurrentMediaType(reader, 1, NULL, coded), S_OK, "SetCurrentMediaType with the native type again");
  if (ex) check_hr(IMFSourceReaderEx_GetTransformForStream(ex, 1, 0, &category, &transform), MF_E_INVALIDINDEX, "... takes the decoder out");
  check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0)");
  r = read_one(reader, 1, 0);
  check(read_is(&r, 1, 0), "... and the samples come as the source makes them");

  /* IMFSourceReaderEx. */
  if (ex) {
    IMFTransform *own = test_transform_new(&MFMediaType_Video, &kSubtypeCoded, &kSubtypeDecoded);
    IMFSourceReader_Flush(reader, 1);
    check_hr(IMFSourceReaderEx_AddTransformForStream(ex, 1, NULL), E_POINTER, "AddTransformForStream(NULL)");
    check_hr(IMFSourceReaderEx_AddTransformForStream(ex, 1, (IUnknown *)audio), E_INVALIDARG, "AddTransformForStream of something that is no transform: E_INVALIDARG");
    check_hr(IMFSourceReaderEx_AddTransformForStream(ex, 0, (IUnknown *)own), MF_E_INVALIDMEDIATYPE, "AddTransformForStream of a transform that does not take the stream's type: MF_E_INVALIDMEDIATYPE");
    check_hr(IMFSourceReaderEx_AddTransformForStream(ex, 1, (IUnknown *)own), S_OK, "AddTransformForStream");
    transform = NULL;
    check(IMFSourceReaderEx_GetTransformForStream(ex, 1, 0, &category, &transform) == S_OK && transform == own && IsEqualGUID(&category, &MFT_CATEGORY_VIDEO_EFFECT),
          "... GetTransformForStream gives it, in the effect category");
    if (transform) IMFTransform_Release(transform);
    check(IMFSourceReader_GetCurrentMediaType(reader, 1, &type) == S_OK && type_has_subtype(type, &kSubtypeDecoded), "... the current type is the transform's output");
    if (type) IMFMediaType_Release(type);
    check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0)");
    r = read_one(reader, 1, 0);
    check(decoded_is(&r, 0), "... and the samples go through it");
    IMFSourceReader_Flush(reader, 1);
    check_hr(IMFSourceReaderEx_RemoveAllTransformsForStream(ex, 1), S_OK, "RemoveAllTransformsForStream");
    check_hr(IMFSourceReaderEx_GetTransformForStream(ex, 1, 0, &category, &transform), MF_E_INVALIDINDEX, "... takes it out");
    check(IMFSourceReader_GetCurrentMediaType(reader, 1, &type) == S_OK && type_has_subtype(type, &kSubtypeCoded), "... and the current type is the native one");
    if (type) IMFMediaType_Release(type);
    check_hr(IMFSourceReaderEx_RemoveAllTransformsForStream(ex, 6), MF_E_INVALIDSTREAMNUMBER, "RemoveAllTransformsForStream of a stream there is not");
    IMFTransform_Release(own);

    flags = 77;
    check(IMFSourceReaderEx_SetNativeMediaType(ex, 0, audio, &flags) == S_OK && flags == 0, "SetNativeMediaType with the type the stream has: nothing changes");
    check_hr(IMFSourceReaderEx_SetNativeMediaType(ex, 0, decoded, &flags), MF_E_INVALIDMEDIATYPE, "SetNativeMediaType with a type the stream has not: MF_E_INVALIDMEDIATYPE");
    check_hr(IMFSourceReaderEx_SetNativeMediaType(ex, 0, NULL, &flags), E_INVALIDARG, "SetNativeMediaType(NULL): E_INVALIDARG");
    check_hr(IMFSourceReaderEx_SetNativeMediaType(ex, 3, audio, &flags), MF_E_INVALIDSTREAMNUMBER, "SetNativeMediaType of a stream there is not");
    IMFSourceReaderEx_Release(ex);
  }
  check_hr(MFTUnregisterLocal(&factory.iface), S_OK, "MFTUnregisterLocal");
  IMFSourceReader_Release(reader);
  IMFMediaSource_Release(&source->iface);
  IMFMediaType_Release(decoded);
  IMFMediaType_Release(other);
  IMFMediaType_Release(audio);
  IMFMediaType_Release(coded);
  check(sources_gone(), "the source is gone");
}

/* ---- 4. The source reader, asynchronous ---- */

typedef struct ReaderCallback {
  IMFSourceReaderCallback2 iface;
  CRITICAL_SECTION cs;
  HANDLE read, flushed, gate;
  BOOL wait_at_gate;
  Read last;
  LONG reads, flushes, stream_errors, transform_changes;
  DWORD flush_index, error_index;
  HRESULT error_status;
  LONG source_started, stream_started, stream_ended, bad_index;
} ReaderCallback;
static HRESULT WINAPI rc_QueryInterface(IMFSourceReaderCallback2 *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFSourceReaderCallback2) || IsEqualGUID(riid, &IID_IMFSourceReaderCallback) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI rc_AddRef(IMFSourceReaderCallback2 *iface) { return 2; }
static ULONG WINAPI rc_Release(IMFSourceReaderCallback2 *iface) { return 1; }
static HRESULT WINAPI rc_OnReadSample(IMFSourceReaderCallback2 *iface, HRESULT hr, DWORD index, DWORD flags, LONGLONG time, IMFSample *sample) {
  ReaderCallback *me = (ReaderCallback *)iface;
  if (me->wait_at_gate) WaitForSingleObject(me->gate, 10000);
  EnterCriticalSection(&me->cs);
  memset(&me->last, 0, sizeof me->last);
  me->last.hr = hr;
  me->last.index = index;
  me->last.flags = flags;
  me->last.time = time;
  me->last.stream = me->last.number = 0xffffffff;
  if (sample) {
    me->last.length = sample_bytes(sample, me->last.raw, sizeof me->last.raw);
    memcpy(&me->last.stream, me->last.raw, 4);
    memcpy(&me->last.number, me->last.raw + 4, 4);
  }
  ++me->reads;
  LeaveCriticalSection(&me->cs);
  SetEvent(me->read);
  return S_OK;
}
static HRESULT WINAPI rc_OnFlush(IMFSourceReaderCallback2 *iface, DWORD index) {
  ReaderCallback *me = (ReaderCallback *)iface;
  me->flush_index = index;
  InterlockedIncrement(&me->flushes);
  SetEvent(me->flushed);
  return S_OK;
}
static HRESULT WINAPI rc_OnEvent(IMFSourceReaderCallback2 *iface, DWORD index, IMFMediaEvent *event) {
  ReaderCallback *me = (ReaderCallback *)iface;
  MediaEventType type = MEUnknown;
  IMFMediaEvent_GetType(event, &type);
  if (type == MESourceStarted) {
    if (index == (DWORD)MF_SOURCE_READER_MEDIASOURCE) InterlockedIncrement(&me->source_started);
    else InterlockedIncrement(&me->bad_index);
  } else if (type == MEStreamStarted) {
    if (index < 2) InterlockedIncrement(&me->stream_started);
    else InterlockedIncrement(&me->bad_index);
  } else if (type == MEEndOfStream) {
    if (index < 2) InterlockedIncrement(&me->stream_ended);
    else InterlockedIncrement(&me->bad_index);
  } else if (type == MEMediaSample) InterlockedIncrement(&me->bad_index);      /* (samples are not events of the callback) */
  return S_OK;
}
static HRESULT WINAPI rc_OnTransformChange(IMFSourceReaderCallback2 *iface) {
  InterlockedIncrement(&((ReaderCallback *)iface)->transform_changes);
  return S_OK;
}
static HRESULT WINAPI rc_OnStreamError(IMFSourceReaderCallback2 *iface, DWORD index, HRESULT status) {
  ReaderCallback *me = (ReaderCallback *)iface;
  me->error_index = index;
  me->error_status = status;
  InterlockedIncrement(&me->stream_errors);
  return S_OK;
}
static const IMFSourceReaderCallback2Vtbl rc_vtbl = {rc_QueryInterface, rc_AddRef, rc_Release, rc_OnReadSample, rc_OnFlush, rc_OnEvent, rc_OnTransformChange, rc_OnStreamError};
static void reader_callback_init(ReaderCallback *cb) {
  memset(cb, 0, sizeof *cb);
  cb->iface.lpVtbl = (IMFSourceReaderCallback2Vtbl *)&rc_vtbl;
  InitializeCriticalSection(&cb->cs);
  cb->read = CreateEventW(NULL, FALSE, FALSE, NULL);
  cb->flushed = CreateEventW(NULL, FALSE, FALSE, NULL);
  cb->gate = CreateEventW(NULL, TRUE, FALSE, NULL);
}
static Read async_read(IMFSourceReader *reader, ReaderCallback *cb, DWORD index, DWORD control) {
  Read r;
  memset(&r, 0, sizeof r);
  r.stream = r.number = 0xffffffff;
  r.hr = IMFSourceReader_ReadSample(reader, index, control, NULL, NULL, NULL, NULL);
  if (FAILED(r.hr)) {
    r.hr = E_UNEXPECTED;      /* (the call itself failed: no callback is to come) */
    return r;
  }
  if (WaitForSingleObject(cb->read, 10000) != WAIT_OBJECT_0) {
    r.hr = E_PENDING;
    return r;
  }
  EnterCriticalSection(&cb->cs);
  r = cb->last;
  LeaveCriticalSection(&cb->cs);
  return r;
}
static void test_reader_async(void) {
  TestSource *source = test_source_new(5, 3);
  IMFSourceReader *reader = NULL;
  IMFAttributes *attributes = NULL;
  ReaderCallback cb;
  DWORD flags = 0, index = 0;
  LONGLONG time = 0;
  IMFSample *sample = NULL;
  Read r;

  reader_callback_init(&cb);
  source->streams[1].error_at = 1;
  MFCreateAttributes(&attributes, 1);
  IMFAttributes_SetUnknown(attributes, &MF_SOURCE_READER_ASYNC_CALLBACK, (IUnknown *)&cb.iface);
  check_hr(MFCreateSourceReaderFromMediaSource(&source->iface, attributes, &reader), S_OK, "a reader with MF_SOURCE_READER_ASYNC_CALLBACK");
  IMFAttributes_Release(attributes);
  if (!reader) return;
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, &index, &flags, &time, &sample), E_INVALIDARG, "ReadSample with out-parameters in asynchronous mode: E_INVALIDARG");
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, &flags, NULL, NULL), E_INVALIDARG, "... with any one of them");
  check_hr(IMFSourceReader_ReadSample(reader, 8, 0, NULL, NULL, NULL, NULL), MF_E_INVALIDSTREAMNUMBER, "ReadSample of a stream there is not");
  check(cb.reads == 0, "... none of which calls OnReadSample");
  BOOL all = TRUE;
  for (DWORD i = 0; i < 5; ++i) {
    r = async_read(reader, &cb, 0, 0);
    all = read_is(&r, 0, i) && all;
  }
  check(all, "five reads: OnReadSample brings the five samples of stream 0 in order");
  r = async_read(reader, &cb, 0, 0);
  check(read_is_end(&r, 0), "the sixth: OnReadSample with MF_SOURCE_READERF_ENDOFSTREAM");
  check(cb.reads == 6, "OnReadSample was called once for each read");
  for (int i = 0; i < 100 && !(cb.source_started && cb.stream_started >= 2 && cb.stream_ended); ++i) Sleep(10);
  check(cb.source_started == 1 && cb.stream_started == 2 && cb.stream_ended == 1 && cb.bad_index == 0,
        "OnEvent brought the source's events with MF_SOURCE_READER_MEDIASOURCE and the streams' with their numbers");

  /* A stream that fails: the read's result, and OnStreamError of the newer callback interface. */
  r = async_read(reader, &cb, 1, 0);
  check(read_is(&r, 1, 0), "the other stream's first sample");
  r = async_read(reader, &cb, 1, 0);
  check(r.hr == E_ACCESSDENIED && r.flags == MF_SOURCE_READERF_ERROR && r.index == 1, "its failure: OnReadSample with the status and MF_SOURCE_READERF_ERROR");
  for (int i = 0; i < 100 && !cb.stream_errors; ++i) Sleep(10);
  check(cb.stream_errors == 1 && cb.error_index == 1 && cb.error_status == E_ACCESSDENIED, "... and IMFSourceReaderCallback2::OnStreamError");

  /* Seeking returns at once; the read after it gets the sample at the new position. */
  check_hr(seek_reader(reader, 3 * UNIT), S_OK, "SetCurrentPosition in asynchronous mode");
  r = async_read(reader, &cb, 0, 0);
  check(read_is(&r, 0, 3), "... the next read is from the new position");

  /* Flush: reads not yet completed are dropped, ReadSample is refused until OnFlush. The callback is held in OnReadSample meanwhile, so that the
   * flush cannot be completed before the refused read is tried. */
  check_hr(seek_reader(reader, 0), S_OK, "SetCurrentPosition(0)");
  cb.wait_at_gate = TRUE;
  const LONG reads_before = cb.reads;
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, NULL, NULL, NULL), S_OK, "a read");
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, NULL, NULL, NULL), S_OK, "a second read behind it");
  Sleep(200);      /* (the first is in OnReadSample now, held at the gate; the second waits its turn) */
  check_hr(IMFSourceReader_Flush(reader, MF_SOURCE_READER_ALL_STREAMS), S_OK, "Flush in asynchronous mode");
  check_hr(IMFSourceReader_ReadSample(reader, 0, 0, NULL, NULL, NULL, NULL), MF_E_NOTACCEPTING, "ReadSample before OnFlush: MF_E_NOTACCEPTING");
  check(cb.flushes == 0, "OnFlush waits for the callback that is under way");
  cb.wait_at_gate = FALSE;
  SetEvent(cb.gate);
  check(WaitForSingleObject(cb.flushed, 10000) == WAIT_OBJECT_0 && cb.flushes == 1 && cb.flush_index == (DWORD)MF_SOURCE_READER_ALL_STREAMS, "OnFlush is called with the index flushed");
  Sleep(100);
  check(cb.reads == reads_before + 1, "the read that was waiting was dropped: no OnReadSample for it");
  WaitForSingleObject(cb.read, 0);
  r = async_read(reader, &cb, 0, 0);
  check(r.hr == S_OK && r.index == 0 && r.stream == 0 && r.flags == 0, "after OnFlush reads are taken again");

  IMFSourceReader_Release(reader);
  check(source->shutdowns == 1, "releasing the reader shut the source down");
  IMFMediaSource_Release(&source->iface);
  check(sources_gone(), "the source is gone");
  const LONG reads = cb.reads;
  Sleep(100);
  check(cb.reads == reads, "no callback after the reader is gone");
}

/* ---- 5. WAVE files made here ---- */

#define WAVE_EXTRA_LIST 1      /* a "LIST" chunk of odd length (and its pad byte) before "fmt " */
#define WAVE_EXTRA_FACT 2      /* a "fact" chunk between "fmt " and "data" */
#define WAVE_EXTRA_TAIL 4      /* an unknown chunk after "data" */
#define WAVE_DATA_TOO_LONG 8      /* the "data" chunk says it is longer than the file */
#define WAVE_DATA_ZERO_SIZE 16      /* the "data" chunk says it is empty */
typedef struct Wave {
  BYTE bytes[70000];
  DWORD length;
  DWORD data_offset, data_bytes;      /* where the samples are, and how many bytes of them are whole frames */
  WORD tag, channels, bits, block;
  DWORD rate;
} Wave;
static void put32(BYTE *out, DWORD value) { memcpy(out, &value, 4); }
static void put16(BYTE *out, WORD value) { memcpy(out, &value, 2); }
/* A WAVE file: `fmt_bytes` is 14 (WAVEFORMAT), 16 (PCMWAVEFORMAT), 18 (WAVEFORMATEX) or 40 (WAVEFORMATEXTENSIBLE, `tag` in its sub-format). */
static void build_wave(Wave *wave, WORD tag, WORD channels, DWORD rate, WORD bits, DWORD fmt_bytes, DWORD data_bytes, DWORD extras) {
  BYTE *out = wave->bytes;
  DWORD at = 12;
  const WORD block = (WORD)(channels * bits / 8);
  memset(wave, 0, sizeof *wave);
  memcpy(out, "RIFF\0\0\0\0WAVE", 12);
  if (extras & WAVE_EXTRA_LIST) {
    memcpy(out + at, "LIST\7\0\0\0INFOabc\0", 16);
    at += 16;
  }
  memcpy(out + at, "fmt ", 4);
  put32(out + at + 4, fmt_bytes);
  at += 8;
  put16(out + at, fmt_bytes == 40 ? WAVE_FORMAT_EXTENSIBLE : tag);
  put16(out + at + 2, channels);
  put32(out + at + 4, rate);
  put32(out + at + 8, rate * block);
  put16(out + at + 12, block);
  if (fmt_bytes >= 16) put16(out + at + 14, bits);
  if (fmt_bytes >= 18) put16(out + at + 16, (WORD)(fmt_bytes - 18));
  if (fmt_bytes == 40) {
    static const BYTE base[12] = {0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
    put16(out + at + 18, bits);
    put32(out + at + 20, channels == 2 ? 3 : 4);
    put32(out + at + 24, tag);
    memcpy(out + at + 28, base, 12);
  }
  at += fmt_bytes;
  if (extras & WAVE_EXTRA_FACT) {
    memcpy(out + at, "fact\4\0\0\0", 8);
    put32(out + at + 8, data_bytes / block);
    at += 12;
  }
  memcpy(out + at, "data", 4);
  put32(out + at + 4, extras & WAVE_DATA_TOO_LONG ? data_bytes + 1000 : extras & WAVE_DATA_ZERO_SIZE ? 0 : data_bytes);
  at += 8;
  wave->data_offset = at;
  for (DWORD i = 0; i < data_bytes; ++i) out[at + i] = (BYTE)(i * 7 + 3 + (i >> 8));
  at += data_bytes;
  if (data_bytes & 1) out[at++] = 0;
  if (extras & WAVE_EXTRA_TAIL) {
    memcpy(out + at, "junk\3\0\0\0xyz\0", 12);
    at += 12;
  }
  put32(out + 4, at - 8);
  wave->length = at;
  wave->data_bytes = extras & WAVE_DATA_ZERO_SIZE ? 0 : data_bytes - data_bytes % block;
  wave->tag = tag;
  wave->channels = channels;
  wave->bits = bits;
  wave->block = block;
  wave->rate = rate;
}
/* The WAVE handler's media source for a byte stream; the handler's result when it makes none. */
static HRESULT open_wave(IMFByteStream *stream, IMFMediaSource **source) {
  Handler *handler = NULL;
  IUnknown *object = NULL;
  MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
  Callback cb = {{(IMFAsyncCallbackVtbl *)&callback_vtbl}, CreateEventW(NULL, FALSE, FALSE, NULL), NULL};
  HRESULT hr;
  *source = NULL;
  if (FAILED(hr = CoCreateInstance(&kWavByteStreamPlugin, NULL, CLSCTX_INPROC_SERVER, &kByteStreamHandler, (void **)&handler))) {
    CloseHandle(cb.event);
    return E_UNEXPECTED;
  }
  if (SUCCEEDED(hr = handler->lpVtbl->BeginCreateObject(handler, stream, NULL, MF_RESOLUTION_MEDIASOURCE, NULL, NULL, &cb.iface, NULL))) {
    if (WaitForSingleObject(cb.event, 10000) != WAIT_OBJECT_0) hr = E_PENDING;
    else {
      hr = handler->lpVtbl->EndCreateObject(handler, cb.last, &type, &object);
      IMFAsyncResult_Release(cb.last);
      if (SUCCEEDED(hr)) {
        hr = type == MF_OBJECT_MEDIASOURCE ? IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)source) : E_UNEXPECTED;
        IUnknown_Release(object);
      }
    }
  }
  handler->lpVtbl->Release(handler);
  CloseHandle(cb.event);
  return hr;
}
static HRESULT open_wave_bytes(const BYTE *bytes, DWORD length, IMFMediaSource **source) {
  IMFByteStream *stream = memory_stream(bytes, length);
  *source = NULL;
  if (!stream) return E_UNEXPECTED;
  const HRESULT hr = open_wave(stream, source);
  IMFByteStream_Release(stream);
  return hr;
}
/* Plays a WAVE source from `from` (a negative time: from the start, with an empty position) to its end and compares every sample with the file. */
static BOOL play_wave(IMFMediaSource *source, IMFPresentationDescriptor *presentation, IMFMediaStream **stream_io, const Wave *wave, LONGLONG from, BOOL seek) {
  static BYTE bytes[70000];
  IMFMediaStream *stream = *stream_io;
  PROPVARIANT position, value;
  BOOL ok = TRUE;
  PropVariantInit(&position);
  if (from >= 0) {
    position.vt = VT_I8;
    position.hVal.QuadPart = from;
  }
  if (FAILED(IMFMediaSource_Start(source, presentation, &kNullGuid, &position))) return FALSE;
  if (!expect_event(source, stream ? MEUpdatedStream : MENewStream, &value)) return FALSE;
  if (!stream && (value.vt != VT_UNKNOWN || FAILED(IUnknown_QueryInterface(value.punkVal, &IID_IMFMediaStream, (void **)&stream)))) ok = FALSE;
  PropVariantClear(&value);
  if (!ok) return FALSE;
  *stream_io = stream;
  if (!expect_event(source, seek ? MESourceSeeked : MESourceStarted, &value)) return FALSE;
  if (from >= 0 && (value.vt != VT_I8 || value.hVal.QuadPart != from)) ok = FALSE;
  if (from < 0 && value.vt != VT_EMPTY) ok = FALSE;
  if (!ok) note("the value of the started event", value.vt, 0);
  if (!expect_event(stream, seek ? MEStreamSeeked : MEStreamStarted, NULL)) return FALSE;
  /* (the frame the time falls in) */
  const DWORD frames = wave->data_bytes / wave->block;
  DWORD frame = from > 0 ? (DWORD)(from * wave->rate / 10000000) : 0;
  if (frame > frames) frame = frames;
  DWORD offset = frame * wave->block;
  DWORD per_sample = wave->rate * wave->block / 10;
  per_sample -= per_sample % wave->block;
  if (!per_sample) per_sample = wave->block;
  BOOL first = TRUE;
  for (;;) {
    MediaEventType type;
    /* (the end of the stream follows the last sample by itself; only an empty file needs a request to say it) */
    if (offset < wave->data_bytes || first) {
      const HRESULT hr = IMFMediaStream_RequestSample(stream, NULL);
      if (FAILED(hr)) {
        note("RequestSample failed at offset", (long)hr, (long)offset);
        return FALSE;
      }
    }
    IMFMediaEvent *event = next_event(stream, &type);
    if (!event) return FALSE;
    if (type == MEEndOfStream) {
      IMFMediaEvent_Release(event);
      if (offset != wave->data_bytes) {
        note("the stream ended at offset, of", (long)offset, (long)wave->data_bytes);
        ok = FALSE;
      }
      break;
    }
    PropVariantInit(&value);
    IMFMediaEvent_GetValue(event, &value);
    IMFMediaEvent_Release(event);
    IMFSample *sample = NULL;
    if (type != MEMediaSample || value.vt != VT_UNKNOWN || FAILED(IUnknown_QueryInterface(value.punkVal, &IID_IMFSample, (void **)&sample))) {
      note("an event that is no sample", (long)type, 0);
      PropVariantClear(&value);
      return FALSE;
    }
    PropVariantClear(&value);
    LONGLONG time = -1, duration = -1;
    UINT32 discontinuity = 0;
    const DWORD expected = wave->data_bytes - offset < per_sample ? wave->data_bytes - offset : per_sample;
    const DWORD length = sample_bytes(sample, bytes, sizeof bytes);
    const LONGLONG expected_time = (LONGLONG)(offset / wave->block) * 10000000 / wave->rate;
    const LONGLONG expected_end = (LONGLONG)((offset + expected) / wave->block) * 10000000 / wave->rate;
    IMFSample_GetSampleTime(sample, &time);
    IMFSample_GetSampleDuration(sample, &duration);
    IMFSample_GetUINT32(sample, &MFSampleExtension_Discontinuity, &discontinuity);
    IMFSample_Release(sample);
    if (length != expected || time != expected_time || duration != expected_end - expected_time || memcmp(bytes, wave->bytes + wave->data_offset + offset, expected) != 0 ||
        !!discontinuity != first) {
      printf("mfreadwritetest:   (sample at offset %lu: %lu bytes (expected %lu), time %ld (expected %ld), duration %ld, discontinuity %u)\n", (unsigned long)offset,
             (unsigned long)length, (unsigned long)expected, (long)time, (long)expected_time, (long)duration, (unsigned)discontinuity);
      return FALSE;
    }
    first = FALSE;
    offset += expected;
    if (offset > wave->data_bytes) return FALSE;
  }
  if (!expect_event(source, MEEndOfPresentation, NULL)) ok = FALSE;
  if (IMFMediaStream_RequestSample(stream, NULL) != MF_E_END_OF_STREAM) ok = FALSE;
  return ok;
}
/* One format: the descriptor, the type, and every sample from the start and from a seek. */
static void test_wave_format(const char *name, WORD tag, WORD channels, DWORD rate, WORD bits, DWORD fmt_bytes, DWORD data_bytes, DWORD extras, const GUID *subtype) {
  static Wave wave;
  char what[200];
  IMFMediaSource *source = NULL;
  IMFPresentationDescriptor *presentation = NULL;
  IMFStreamDescriptor *descriptor = NULL;
  IMFMediaTypeHandler *handler = NULL;
  IMFMediaType *type = NULL;
  IMFMediaStream *stream = NULL;
  BOOL selected = FALSE;
  DWORD count = 0;
  UINT64 duration = 0, size = 0;
  UINT32 bitrate = 0, value = 0;
  GUID guid;

  build_wave(&wave, tag, channels, rate, bits, fmt_bytes, data_bytes, extras);
  snprintf(what, sizeof what, "%s: the WAVE handler makes a media source", name);
  check_hr(open_wave_bytes(wave.bytes, wave.length, &source), S_OK, what);
  if (!source) return;
  IMFMediaSource_CreatePresentationDescriptor(source, &presentation);
  snprintf(what, sizeof what, "%s: one selected stream, the duration, the file size and the bit rate", name);
  const BOOL described = presentation && IMFPresentationDescriptor_GetStreamDescriptorCount(presentation, &count) == S_OK && count == 1 &&
                         IMFPresentationDescriptor_GetStreamDescriptorByIndex(presentation, 0, &selected, &descriptor) == S_OK && selected &&
                         IMFPresentationDescriptor_GetUINT64(presentation, &MF_PD_DURATION, &duration) == S_OK &&
                         duration == (UINT64)(wave.data_bytes / wave.block) * 10000000 / rate &&
                         IMFPresentationDescriptor_GetUINT64(presentation, &kPdTotalFileSize, &size) == S_OK && size == wave.length &&
                         IMFPresentationDescriptor_GetUINT32(presentation, &kPdAudioEncodingBitrate, &bitrate) == S_OK && bitrate == rate * wave.block * 8;
  if (!described) printf("mfreadwritetest:   (count %lu, duration %lu, size %lu, bit rate %lu)\n", (unsigned long)count, (unsigned long)duration, (unsigned long)size, (unsigned long)bitrate);
  check(described, what);
  if (descriptor) {
    IMFStreamDescriptor_GetMediaTypeHandler(descriptor, &handler);
    snprintf(what, sizeof what, "%s: the media type (subtype, channels, rate, bits, block, byte rate)", name);
    check(handler && IMFMediaTypeHandler_GetCurrentMediaType(handler, &type) == S_OK && type && IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &guid) == S_OK &&
            IsEqualGUID(&guid, &MFMediaType_Audio) && type_has_subtype(type, subtype) && IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &value) == S_OK &&
            value == channels && IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &value) == S_OK && value == rate &&
            IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &value) == S_OK && value == bits &&
            IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, &value) == S_OK && value == wave.block &&
            IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &value) == S_OK && value == rate * wave.block,
          what);
    if (type) IMFMediaType_Release(type);
    if (handler) IMFMediaTypeHandler_Release(handler);
    IMFStreamDescriptor_Release(descriptor);
  }
  if (presentation) {
    snprintf(what, sizeof what, "%s: every sample from the start has its time, size and bytes", name);
    check(play_wave(source, presentation, &stream, &wave, -1, FALSE), what);
    /* (a time inside the second sample, not on a frame boundary) */
    snprintf(what, sizeof what, "%s: and so after a seek into the middle", name);
    check(play_wave(source, presentation, &stream, &wave, wave.data_bytes ? 1234567 : 0, TRUE), what);
    IMFPresentationDescriptor_Release(presentation);
  }
  if (stream) IMFMediaStream_Release(stream);
  IMFMediaSource_Shutdown(source);
  IMFMediaSource_Release(source);
}
static void test_wave_formats(void) {
  test_wave_format("PCM 8 bit mono", WAVE_FORMAT_PCM, 1, 8000, 8, 16, 2001, 0, &MFAudioFormat_PCM);
  test_wave_format("PCM 16 bit stereo", WAVE_FORMAT_PCM, 2, 11025, 16, 16, 12000, 0, &MFAudioFormat_PCM);
  test_wave_format("PCM 24 bit stereo", WAVE_FORMAT_PCM, 2, 8000, 24, 16, 13002, 0, &MFAudioFormat_PCM);
  test_wave_format("PCM 32 bit mono", WAVE_FORMAT_PCM, 1, 8000, 32, 18, 9000, 0, &MFAudioFormat_PCM);
  test_wave_format("float 32 bit stereo", WAVE_FORMAT_IEEE_FLOAT, 2, 8000, 32, 18, 20000, WAVE_EXTRA_FACT, &MFAudioFormat_Float);
  test_wave_format("extensible PCM 24 bit stereo", WAVE_FORMAT_PCM, 2, 8000, 24, 40, 12000, 0, &MFAudioFormat_PCM);
  test_wave_format("extensible float mono", WAVE_FORMAT_IEEE_FLOAT, 1, 8000, 32, 40, 8000, 0, &MFAudioFormat_Float);
  test_wave_format("a 14 byte format chunk", WAVE_FORMAT_PCM, 2, 8000, 16, 14, 6400, 0, &MFAudioFormat_PCM);
  test_wave_format("odd and unknown chunks", WAVE_FORMAT_PCM, 1, 8000, 8, 16, 1999, WAVE_EXTRA_LIST | WAVE_EXTRA_FACT | WAVE_EXTRA_TAIL, &MFAudioFormat_PCM);
  test_wave_format("data that is not whole frames", WAVE_FORMAT_PCM, 2, 8000, 16, 16, 6403, 0, &MFAudioFormat_PCM);
  test_wave_format("a data chunk longer than the file", WAVE_FORMAT_PCM, 2, 8000, 16, 16, 6400, WAVE_DATA_TOO_LONG, &MFAudioFormat_PCM);
  test_wave_format("a data chunk of length zero", WAVE_FORMAT_PCM, 2, 8000, 16, 16, 0, WAVE_DATA_ZERO_SIZE, &MFAudioFormat_PCM);
}

/* ---- 6. The WAVE source's states and services, and the source resolver ---- */

static void test_wave_source(void) {
  static Wave wave;
  IMFMediaSource *source = NULL;
  IMFPresentationDescriptor *presentation = NULL;
  IMFMediaStream *stream = NULL;
  IMFGetService *services = NULL;
  IMFRateControl *rate_control = NULL;
  IMFRateSupport *rate_support = NULL;
  IMFMediaSource *of_stream = NULL;
  IMFStreamDescriptor *descriptor = NULL;
  PROPVARIANT position, value;
  MediaEventType type;
  IMFMediaEvent *event = NULL;
  DWORD characteristics = 0, id = 77;
  float rate = 0;
  BOOL thin = TRUE;

  build_wave(&wave, WAVE_FORMAT_PCM, 2, 8000, 16, 16, 16000, 0);      /* half a second: five samples */
  check_hr(open_wave_bytes(wave.bytes, wave.length, &source), S_OK, "a WAVE source");
  if (!source) return;
  check(IMFMediaSource_GetCharacteristics(source, &characteristics) == S_OK && (characteristics & (MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE)) ==
          (MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE) && !(characteristics & MFMEDIASOURCE_IS_LIVE), "it can seek and pause, and is not live");
  check_hr(IMFMediaSource_CreatePresentationDescriptor(source, &presentation), S_OK, "CreatePresentationDescriptor");
  check_hr(IMFMediaSource_Pause(source), MF_E_INVALID_STATE_TRANSITION, "Pause of a stopped source: MF_E_INVALID_STATE_TRANSITION");
  PropVariantInit(&position);
  check_hr(IMFMediaSource_Start(source, presentation, &MF_PD_DURATION, &position), MF_E_UNSUPPORTED_TIME_FORMAT, "Start with a time format that is not GUID_NULL");
  position.vt = VT_UI4;
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), MF_E_UNSUPPORTED_TIME_FORMAT, "Start with a position that is no VT_I8");
  position.vt = VT_I8;
  position.hVal.QuadPart = 6000000;
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), MF_E_INVALIDREQUEST, "Start past the end: MF_E_INVALIDREQUEST");
  check_hr(IMFMediaSource_Start(source, NULL, &kNullGuid, &position), E_INVALIDARG, "Start without a descriptor: E_INVALIDARG");

  /* Started at a position while stopped: MESourceStarted with the position. */
  position.hVal.QuadPart = 2000000;
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), S_OK, "Start at 0.2 s");
  BOOL ok = expect_event(source, MENewStream, &value);
  if (ok && value.vt == VT_UNKNOWN) IUnknown_QueryInterface(value.punkVal, &IID_IMFMediaStream, (void **)&stream);
  PropVariantClear(&value);
  check(ok && stream, "MENewStream brings the stream");
  if (!stream) return;
  check(expect_event(source, MESourceStarted, &value) && value.vt == VT_I8 && value.hVal.QuadPart == 2000000, "MESourceStarted with the position");
  check(expect_event(stream, MEStreamStarted, &value) && value.vt == VT_I8 && value.hVal.QuadPart == 2000000, "MEStreamStarted with the position");
  check(IMFMediaStream_GetMediaSource(stream, &of_stream) == S_OK && of_stream == source, "the stream's source");
  if (of_stream) IMFMediaSource_Release(of_stream);
  check(IMFMediaStream_GetStreamDescriptor(stream, &descriptor) == S_OK && descriptor && IMFStreamDescriptor_GetStreamIdentifier(descriptor, &id) == S_OK, "the stream's descriptor");
  if (descriptor) IMFStreamDescriptor_Release(descriptor);
  check_hr(IMFMediaStream_RequestSample(stream, NULL), S_OK, "RequestSample");
  event = next_event(stream, &type);
  LONGLONG time = -1;
  if (event) {
    IMFSample *sample = NULL;
    PropVariantInit(&value);
    IMFMediaEvent_GetValue(event, &value);
    if (value.vt == VT_UNKNOWN && SUCCEEDED(IUnknown_QueryInterface(value.punkVal, &IID_IMFSample, (void **)&sample))) {
      IMFSample_GetSampleTime(sample, &time);
      IMFSample_Release(sample);
    }
    PropVariantClear(&value);
    IMFMediaEvent_Release(event);
  }
  check(type == MEMediaSample && time == 2000000, "the first sample is the one at 0.2 s");

  /* Paused: a request is kept and answered when the source runs again. */
  check_hr(IMFMediaSource_Pause(source), S_OK, "Pause");
  check(expect_event(source, MESourcePaused, NULL), "MESourcePaused");
  check(expect_event(stream, MEStreamPaused, NULL), "MEStreamPaused");
  check_hr(IMFMediaStream_RequestSample(stream, NULL), S_OK, "RequestSample while paused");
  Sleep(100);
  check(IMFMediaStream_GetEvent(stream, MF_EVENT_FLAG_NO_WAIT, &event) == MF_E_NO_EVENTS_AVAILABLE, "... brings no sample yet");
  PropVariantInit(&position);
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), S_OK, "Start with an empty position resumes");
  check(expect_event(source, MEUpdatedStream, NULL), "MEUpdatedStream for the stream there was");
  event = next_event(source, &type);
  UINT64 actual = 0;
  check(event && type == MESourceStarted && IMFMediaEvent_GetUINT64(event, &MF_EVENT_SOURCE_ACTUAL_START, &actual) == S_OK && actual == 3000000,
        "MESourceStarted with MF_EVENT_SOURCE_ACTUAL_START, where it resumes");
  if (event) IMFMediaEvent_Release(event);
  check(expect_event(stream, MEStreamStarted, NULL), "MEStreamStarted");
  check(expect_event(stream, MEMediaSample, NULL), "the sample asked for while paused comes now");

  /* A seek while running. */
  position.vt = VT_I8;
  position.hVal.QuadPart = 0;
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), S_OK, "Start at 0 while running");
  check(expect_event(source, MEUpdatedStream, NULL) && expect_event(source, MESourceSeeked, NULL) && expect_event(stream, MEStreamSeeked, NULL), "MESourceSeeked and MEStreamSeeked");

  /* Stopped. */
  check_hr(IMFMediaSource_Stop(source), S_OK, "Stop");
  check(expect_event(source, MESourceStopped, NULL) && expect_event(stream, MEStreamStopped, NULL), "MESourceStopped and MEStreamStopped");
  check_hr(IMFMediaStream_RequestSample(stream, NULL), MF_E_MEDIA_SOURCE_WRONGSTATE, "RequestSample of a stopped source: MF_E_MEDIA_SOURCE_WRONGSTATE");

  /* The rate services. */
  check(IMFMediaSource_QueryInterface(source, &IID_IMFGetService, (void **)&services) == S_OK && services, "the source has IMFGetService");
  if (services) {
    check(IMFGetService_GetService(services, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateControl, (void **)&rate_control) == S_OK && rate_control, "MF_RATE_CONTROL_SERVICE: IMFRateControl");
    check(IMFGetService_GetService(services, &MF_RATE_CONTROL_SERVICE, &IID_IMFRateSupport, (void **)&rate_support) == S_OK && rate_support, "MF_RATE_CONTROL_SERVICE: IMFRateSupport");
    void *nothing = (void *)1;
    check(IMFGetService_GetService(services, &MR_POLICY_VOLUME_SERVICE, &IID_IUnknown, &nothing) == MF_E_UNSUPPORTED_SERVICE && !nothing, "another service: MF_E_UNSUPPORTED_SERVICE");
    IMFGetService_Release(services);
  }
  if (rate_control) {
    check(IMFRateControl_GetRate(rate_control, &thin, &rate) == S_OK && !thin && rate == 1.0f, "the rate is 1 at first");
    check_hr(IMFRateControl_SetRate(rate_control, FALSE, 2.0f), S_OK, "SetRate(2)");
    check(expect_event(source, MESourceRateChanged, NULL), "MESourceRateChanged");
    check(IMFRateControl_GetRate(rate_control, &thin, &rate) == S_OK && rate == 2.0f, "... is read back");
    check_hr(IMFRateControl_SetRate(rate_control, TRUE, 1.0f), MF_E_THINNING_UNSUPPORTED, "SetRate with thinning: MF_E_THINNING_UNSUPPORTED");
    check_hr(IMFRateControl_SetRate(rate_control, FALSE, -1.0f), MF_E_REVERSE_UNSUPPORTED, "SetRate backwards: MF_E_REVERSE_UNSUPPORTED");
    IMFRateControl_Release(rate_control);
  }
  if (rate_support) {
    check(IMFRateSupport_GetSlowestRate(rate_support, MFRATE_FORWARD, FALSE, &rate) == S_OK && rate == 0.0f, "the slowest rate is 0");
    check(IMFRateSupport_GetFastestRate(rate_support, MFRATE_FORWARD, FALSE, &rate) == S_OK && rate > 1.0f, "the fastest rate is above 1");
    check_hr(IMFRateSupport_GetFastestRate(rate_support, MFRATE_REVERSE, FALSE, &rate), MF_E_REVERSE_UNSUPPORTED, "the fastest rate backwards: MF_E_REVERSE_UNSUPPORTED");
    check_hr(IMFRateSupport_IsRateSupported(rate_support, FALSE, 4.0f, &rate), S_OK, "IsRateSupported(4)");
    check_hr(IMFRateSupport_IsRateSupported(rate_support, TRUE, 1.0f, &rate), MF_E_THINNING_UNSUPPORTED, "IsRateSupported with thinning");
    IMFRateSupport_Release(rate_support);
  }

  /* Shut down. */
  check_hr(IMFMediaSource_Shutdown(source), S_OK, "Shutdown");
  check_hr(IMFMediaSource_GetCharacteristics(source, &characteristics), MF_E_SHUTDOWN, "GetCharacteristics after Shutdown: MF_E_SHUTDOWN");
  PropVariantInit(&position);
  check_hr(IMFMediaSource_Start(source, presentation, &kNullGuid, &position), MF_E_SHUTDOWN, "Start after Shutdown");
  check_hr(IMFMediaStream_RequestSample(stream, NULL), MF_E_SHUTDOWN, "RequestSample after Shutdown");
  check_hr(IMFMediaSource_GetEvent(source, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_SHUTDOWN, "GetEvent after Shutdown");
  IMFMediaStream_Release(stream);
  IMFPresentationDescriptor_Release(presentation);
  check(IMFMediaSource_Release(source) == 0, "the source's last reference");
}

/* Reads everything a reader gives of stream 0 into `out`; FALSE if a read fails or the reads do not end. */
static BOOL read_all(IMFSourceReader *reader, BYTE *out, DWORD capacity, DWORD *total, HRESULT *failure) {
  *total = 0;
  *failure = S_OK;
  for (int i = 0; i < 2000; ++i) {
    IMFSample *sample = NULL;
    DWORD flags = 0;
    const HRESULT hr = IMFSourceReader_ReadSample(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &sample);
    if (FAILED(hr)) {
      *failure = hr;
      return FALSE;
    }
    if (sample) {
      const DWORD length = sample_bytes(sample, out + *total, capacity - *total);
      IMFSample_Release(sample);
      if (length > capacity - *total) return FALSE;
      *total += length;
    }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return TRUE;
  }
  return FALSE;
}
static void test_resolver(void) {
  static Wave wave;
  static BYTE got[70000];
  static const WCHAR *const kMimes[] = {L"audio/wav", L"audio/x-wav", L"audio/vnd.wave"};
  IMFSourceResolver *resolver = NULL;
  IMFSourceReader *reader = NULL;
  IMFByteStream *stream = NULL;
  IMFAttributes *attributes = NULL;
  MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
  IUnknown *object = NULL;
  IMFMediaSource *source = NULL;
  Handler *handler = NULL;
  PROPVARIANT value;
  WCHAR path[MAX_PATH + 40], url[MAX_PATH + 60];
  QWORD needed = 0;
  HRESULT failure = S_OK;
  DWORD total = 0;

  build_wave(&wave, WAVE_FORMAT_PCM, 2, 8000, 16, 16, 9000, WAVE_EXTRA_LIST);
  temp_path(path, L"mfrw-source.wav");
  check(write_file(path, wave.bytes, wave.length), "a .wav file is written");
  check_hr(MFCreateSourceResolver(&resolver), S_OK, "MFCreateSourceResolver");
  if (!resolver) return;

  /* By the URL's extension. */
  check(IMFSourceResolver_CreateObjectFromURL(resolver, path, MF_RESOLUTION_MEDIASOURCE, NULL, &type, &object) == S_OK && type == MF_OBJECT_MEDIASOURCE && object,
        "the source resolver makes a media source for a path ending in .wav");
  if (object) {
    check(IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source) == S_OK && source, "... an IMFMediaSource");
    if (source) {
      IMFMediaSource_Shutdown(source);
      IMFMediaSource_Release(source);
    }
    IUnknown_Release(object);
  }
  wcscpy(url, L"file:///");
  wcscat(url, path);
  for (WCHAR *c = url; *c; ++c)
    if (*c == '\\') *c = '/';
  object = NULL;
  check(IMFSourceResolver_CreateObjectFromURL(resolver, url, MF_RESOLUTION_MEDIASOURCE, NULL, &type, &object) == S_OK && object, "... and for a file: URL");
  if (object) {
    if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source))) {
      IMFMediaSource_Shutdown(source);
      IMFMediaSource_Release(source);
    }
    IUnknown_Release(object);
  }

  /* By a byte stream's name, and by its MIME type. */
  stream = memory_stream(wave.bytes, wave.length);
  object = NULL;
  check(IMFSourceResolver_CreateObjectFromByteStream(resolver, stream, L"something.WAV", MF_RESOLUTION_MEDIASOURCE, NULL, &type, &object) == S_OK && object,
        "the source resolver makes a media source for a byte stream named *.WAV");
  if (object) {
    if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source))) {
      IMFMediaSource_Shutdown(source);
      IMFMediaSource_Release(source);
    }
    IUnknown_Release(object);
  }
  IMFByteStream_Release(stream);
  for (int i = 0; i < 3; ++i) {
    char what[100];
    stream = memory_stream(wave.bytes, wave.length);
    attributes = NULL;
    IMFByteStream_QueryInterface(stream, &IID_IMFAttributes, (void **)&attributes);
    if (attributes) {
      IMFAttributes_SetString(attributes, &MF_BYTESTREAM_CONTENT_TYPE, kMimes[i]);
      IMFAttributes_Release(attributes);
    }
    object = NULL;
    snprintf(what, sizeof what, "... and for a byte stream of the MIME type %ls", kMimes[i]);
    check(attributes && IMFSourceResolver_CreateObjectFromByteStream(resolver, stream, NULL, MF_RESOLUTION_MEDIASOURCE, NULL, &type, &object) == S_OK && object, what);
    if (object) {
      if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source))) {
        IMFMediaSource_Shutdown(source);
        IMFMediaSource_Release(source);
      }
      IUnknown_Release(object);
    }
    IMFByteStream_Release(stream);
  }
  IMFSourceResolver_Release(resolver);

  /* The handler by its class. */
  check(CoCreateInstance(&kWavByteStreamPlugin, NULL, CLSCTX_INPROC_SERVER, &kByteStreamHandler, (void **)&handler) == S_OK && handler, "the WAVE byte stream handler's class is registered");
  if (handler) {
    Callback cb = {{(IMFAsyncCallbackVtbl *)&callback_vtbl}, CreateEventW(NULL, FALSE, FALSE, NULL), NULL};
    check(handler->lpVtbl->GetMaxNumberOfBytesRequiredForResolution(handler, &needed) == S_OK && needed >= 12, "GetMaxNumberOfBytesRequiredForResolution");
    stream = memory_stream(wave.bytes, wave.length);
    check_hr(handler->lpVtbl->BeginCreateObject(handler, stream, NULL, MF_RESOLUTION_BYTESTREAM, NULL, NULL, &cb.iface, NULL), E_INVALIDARG, "BeginCreateObject for anything but a media source: E_INVALIDARG");
    check_hr(handler->lpVtbl->BeginCreateObject(handler, NULL, NULL, MF_RESOLUTION_MEDIASOURCE, NULL, NULL, &cb.iface, NULL), E_INVALIDARG, "BeginCreateObject without a byte stream: E_INVALIDARG");
    IMFByteStream_Release(stream);
    handler->lpVtbl->Release(handler);
    CloseHandle(cb.event);
  }

  /* The source reader from the URL and from a byte stream. */
  check_hr(MFCreateSourceReaderFromURL(path, NULL, &reader), S_OK, "MFCreateSourceReaderFromURL of the .wav file");
  if (reader) {
    check(read_all(reader, got, sizeof got, &total, &failure) && total == wave.data_bytes && !memcmp(got, wave.bytes + wave.data_offset, total), "... reads exactly the file's samples");
    check(IMFSourceReader_GetPresentationAttribute(reader, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &value) == S_OK && value.vt == VT_UI8 &&
            value.uhVal.QuadPart == (ULONGLONG)(wave.data_bytes / 4) * 10000000 / 8000, "... and has its duration");
    check_hr(seek_reader(reader, 5000000), MF_E_INVALIDREQUEST, "SetCurrentPosition past the end of the file: the source's MF_E_INVALIDREQUEST");
    check(read_all(reader, got, sizeof got, &total, &failure) && total == 0, "... after which a read finds the stream at its end, as it was");
    check_hr(seek_reader(reader, 1250000), S_OK, "SetCurrentPosition(0.125 s)");
    check(read_all(reader, got, sizeof got, &total, &failure) && total == wave.data_bytes - 4000 && !memcmp(got, wave.bytes + wave.data_offset + 4000, total),
          "... reads what follows that position");
    check(IMFSourceReader_Release(reader) == 0, "the reader is released");
  }
  reader = (IMFSourceReader *)(ULONG_PTR)1;
  check(MFCreateSourceReaderFromURL(NULL, NULL, &reader) == E_INVALIDARG && !reader, "MFCreateSourceReaderFromURL(NULL): E_INVALIDARG");
  temp_path(url, L"mfrw-there-is-no-such-file.wav");
  check(FAILED(MFCreateSourceReaderFromURL(url, NULL, &reader)) && !reader, "MFCreateSourceReaderFromURL of a file there is not fails");
  check(DeleteFileW(path), "the file is free to delete after the reader is gone");

  stream = memory_stream(wave.bytes, wave.length);
  reader = NULL;
  check_hr(MFCreateSourceReaderFromByteStream(stream, NULL, &reader), S_OK, "MFCreateSourceReaderFromByteStream of a stream with no name and no type");
  if (reader) {
    check(read_all(reader, got, sizeof got, &total, &failure) && total == wave.data_bytes && !memcmp(got, wave.bytes + wave.data_offset, total), "... reads the samples");
    IMFSourceReader_Release(reader);
  }
  IMFByteStream_Release(stream);
  stream = memory_stream((const BYTE *)"this is no media file at all, of any kind", 41);
  reader = (IMFSourceReader *)(ULONG_PTR)1;
  check(FAILED(MFCreateSourceReaderFromByteStream(stream, NULL, &reader)) && !reader, "MFCreateSourceReaderFromByteStream of something that is no media fails");
  IMFByteStream_Release(stream);
  check(MFCreateSourceReaderFromByteStream(NULL, NULL, &reader) == E_POINTER, "MFCreateSourceReaderFromByteStream(NULL): E_POINTER");
}

/* ---- 7. Malformed WAVE files ---- */

/* Opens `bytes` as a WAVE file. FALSE if something went wrong that must not: a source that does not end, or gives more than the file holds. `*opened`
 * and `*total` say what happened otherwise. */
static BOOL try_wave(const BYTE *bytes, DWORD length, DWORD limit, HRESULT *opened, DWORD *total, BYTE *out, DWORD capacity) {
  IMFMediaSource *source = NULL;
  IMFSourceReader *reader = NULL;
  HRESULT failure = S_OK;
  BOOL ok = TRUE;
  *total = 0;
  *opened = open_wave_bytes(bytes, length, &source);
  if (FAILED(*opened)) return source == NULL && *opened != E_UNEXPECTED && *opened != E_PENDING;
  if (!source) return FALSE;
  if (FAILED(MFCreateSourceReaderFromMediaSource(source, NULL, &reader))) {
    IMFMediaSource_Shutdown(source);
    IMFMediaSource_Release(source);
    return FALSE;
  }
  /* (a read that fails cleanly is as good as an end; what must not happen is reading without end, or more than there is) */
  if (!read_all(reader, out, capacity, total, &failure) && SUCCEEDED(failure)) ok = FALSE;
  if (*total > limit) ok = FALSE;
  IMFSourceReader_Release(reader);
  IMFMediaSource_Release(source);
  return ok;
}
static void test_malformed(void) {
  static Wave wave;
  static BYTE copy[256], got[4096];
  HRESULT opened = S_OK;
  DWORD total = 0;
  IMFMediaSource *source = NULL;

  /* 44 bytes of header and 16 of samples. */
  build_wave(&wave, WAVE_FORMAT_PCM, 1, 8000, 8, 16, 16, 0);
  check(wave.length == 60 && wave.data_offset == 44, "the small file is 60 bytes");
  int bad_short = 0, bad_header = 0, bad_data = 0, crashed = 0;
  for (DWORD length = 0; length < wave.length; ++length) {
    if (!try_wave(wave.bytes, length, 16, &opened, &total, got, sizeof got)) {
      ++crashed;
      note("truncated to, result", (long)length, (long)opened);
      continue;
    }
    if (length < 12) {
      if (opened != MF_E_UNSUPPORTED_BYTESTREAM_TYPE) ++bad_short;
    } else if (length < 44) {
      if (opened != MF_E_INVALID_FILE_FORMAT) {
        ++bad_header;
        note("truncated to, result", (long)length, (long)opened);
      }
    } else if (opened != S_OK || total != length - 44 || memcmp(got, wave.bytes + 44, total) != 0) {
      ++bad_data;
      note("truncated to, bytes read", (long)length, (long)total);
    }
  }
  check(crashed == 0, "every truncation of the file fails cleanly or plays to an end");
  check(bad_short == 0, "a file shorter than the RIFF header: MF_E_UNSUPPORTED_BYTESTREAM_TYPE");
  check(bad_header == 0, "a file that ends before its samples begin: MF_E_INVALID_FILE_FORMAT");
  check(bad_data == 0, "a file that ends among its samples plays the ones it has");

  /* Every bit of the header, one at a time. */
  int flips_bad = 0, flips_opened = 0, flips_refused = 0;
  for (DWORD bit = 0; bit < 44 * 8; ++bit) {
    memcpy(copy, wave.bytes, wave.length);
    copy[bit / 8] ^= (BYTE)(1 << (bit % 8));
    if (!try_wave(copy, wave.length, 16, &opened, &total, got, sizeof got)) {
      ++flips_bad;
      note("flipped bit, result", (long)bit, (long)opened);
    } else if (SUCCEEDED(opened)) ++flips_opened;
    else ++flips_refused;
  }
  note("header bit flips that opened, that were refused", flips_opened, flips_refused);
  check(flips_bad == 0, "every flipped bit of the header is refused or plays no more than the file holds");
  check(flips_opened > 0 && flips_refused > 0, "... some of each");

  /* The same for an extensible format's header (68 bytes). */
  build_wave(&wave, WAVE_FORMAT_PCM, 2, 8000, 16, 40, 16, 0);
  flips_bad = 0;
  for (DWORD bit = 0; bit < wave.data_offset * 8; ++bit) {
    memcpy(copy, wave.bytes, wave.length);
    copy[bit / 8] ^= (BYTE)(1 << (bit % 8));
    if (!try_wave(copy, wave.length, 16, &opened, &total, got, sizeof got)) {
      ++flips_bad;
      note("flipped bit of the extensible header, result", (long)bit, (long)opened);
    }
  }
  check(flips_bad == 0, "and so for every bit of an extensible header");
  int truncation_bad = 0;
  for (DWORD length = 0; length < wave.length; ++length)
    if (!try_wave(wave.bytes, length, 16, &opened, &total, got, sizeof got)) ++truncation_bad;
  check(truncation_bad == 0, "... and every truncation of that file");

  /* Particular files. */
  build_wave(&wave, WAVE_FORMAT_PCM, 1, 8000, 8, 16, 16, 0);
  memcpy(copy, wave.bytes, wave.length);
  memcpy(copy, "RF64", 4);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_UNSUPPORTED_BYTESTREAM_TYPE, "an RF64 file: MF_E_UNSUPPORTED_BYTESTREAM_TYPE");
  memcpy(copy, wave.bytes, wave.length);
  memcpy(copy + 8, "AVI ", 4);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_UNSUPPORTED_BYTESTREAM_TYPE, "a RIFF file that is no WAVE: MF_E_UNSUPPORTED_BYTESTREAM_TYPE");
  memcpy(copy, wave.bytes, wave.length);
  memcpy(copy + 12, "fmtx", 4);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a WAVE file without a format chunk: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  memcpy(copy + 36, "datx", 4);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a WAVE file without a data chunk: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  put16(copy + 22, 0);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a format with no channels: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  put32(copy + 24, 0);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a format with no sample rate: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  put16(copy + 32, 0);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a format with no block size: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  put32(copy + 16, 0xfffffff0);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "a format chunk longer than the file: MF_E_INVALID_FILE_FORMAT");
  memcpy(copy, wave.bytes, wave.length);
  put32(copy + 40, 0xffffffff);
  check(try_wave(copy, wave.length, 16, &opened, &total, got, sizeof got) && opened == S_OK && total == 16 && !memcmp(got, wave.bytes + 44, 16),
        "a data chunk of 4 GiB in a 60 byte file plays the 16 bytes there are");
  /* (another coding: the format tag becomes the subtype, and the byte rate says how long the data lasts) */
  memcpy(copy, wave.bytes, wave.length);
  put16(copy + 20, 0x0055);
  check_hr(open_wave_bytes(copy, wave.length, &source), S_OK, "a format tag that is not PCM makes a source too");
  if (source) {
    IMFPresentationDescriptor *presentation = NULL;
    IMFStreamDescriptor *descriptor = NULL;
    IMFMediaTypeHandler *handler = NULL;
    IMFMediaType *type = NULL;
    BOOL selected;
    GUID subtype = kNullGuid;
    UINT64 duration = 0;
    IMFMediaSource_CreatePresentationDescriptor(source, &presentation);
    IMFPresentationDescriptor_GetStreamDescriptorByIndex(presentation, 0, &selected, &descriptor);
    IMFStreamDescriptor_GetMediaTypeHandler(descriptor, &handler);
    IMFMediaTypeHandler_GetCurrentMediaType(handler, &type);
    if (type) IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype);
    IMFPresentationDescriptor_GetUINT64(presentation, &MF_PD_DURATION, &duration);
    check(subtype.Data1 == 0x55 && IsEqualGUID(&subtype, &MFAudioFormat_MP3), "... whose subtype is made of the tag (MP3)");
    check(duration == 16 * 10000000ull / 8000, "... and whose duration follows from the byte rate");
    if (type) IMFMediaType_Release(type);
    IMFMediaTypeHandler_Release(handler);
    IMFStreamDescriptor_Release(descriptor);
    IMFPresentationDescriptor_Release(presentation);
    IMFMediaSource_Shutdown(source);
    IMFMediaSource_Release(source);
  }
  memcpy(copy, wave.bytes, wave.length);
  put16(copy + 20, 0x0055);
  put32(copy + 28, 0);
  check_hr(open_wave_bytes(copy, wave.length, &source), MF_E_INVALID_FILE_FORMAT, "... but not without a byte rate: MF_E_INVALID_FILE_FORMAT");
}

/* ---- 8. The sink writer ---- */

typedef struct WriterCallback {
  IMFSinkWriterCallback iface;
  HANDLE finalized, marked;
  HRESULT result;
  LONG finalizes, markers;
  DWORD marker_stream;
  void *marker_context;
} WriterCallback;
static HRESULT WINAPI wc_QueryInterface(IMFSinkWriterCallback *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFSinkWriterCallback) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI wc_AddRef(IMFSinkWriterCallback *iface) { return 2; }
static ULONG WINAPI wc_Release(IMFSinkWriterCallback *iface) { return 1; }
static HRESULT WINAPI wc_OnFinalize(IMFSinkWriterCallback *iface, HRESULT status) {
  WriterCallback *me = (WriterCallback *)iface;
  me->result = status;
  InterlockedIncrement(&me->finalizes);
  SetEvent(me->finalized);
  return S_OK;
}
static HRESULT WINAPI wc_OnMarker(IMFSinkWriterCallback *iface, DWORD stream, void *context) {
  WriterCallback *me = (WriterCallback *)iface;
  me->marker_stream = stream;
  me->marker_context = context;
  InterlockedIncrement(&me->markers);
  SetEvent(me->marked);
  return S_OK;
}
static const IMFSinkWriterCallbackVtbl wc_vtbl = {wc_QueryInterface, wc_AddRef, wc_Release, wc_OnFinalize, wc_OnMarker};

/* Writes `wave`'s samples in pieces of `piece` bytes. */
static HRESULT write_wave_samples(IMFSinkWriter *writer, const Wave *wave, DWORD piece, DWORD *written_samples) {
  HRESULT hr = S_OK;
  *written_samples = 0;
  for (DWORD offset = 0; offset < wave->data_bytes && SUCCEEDED(hr); offset += piece) {
    const DWORD count = wave->data_bytes - offset < piece ? wave->data_bytes - offset : piece;
    IMFSample *sample = make_sample(wave->bytes + wave->data_offset + offset, count, (LONGLONG)(offset / wave->block) * 10000000 / wave->rate,
                                    (LONGLONG)(count / wave->block) * 10000000 / wave->rate);
    hr = IMFSinkWriter_WriteSample(writer, 0, sample);
    IMFSample_Release(sample);
    if (SUCCEEDED(hr)) ++*written_samples;
  }
  return hr;
}
static void test_writer_file(const char *name, WORD tag, WORD channels, DWORD rate, WORD bits, DWORD data_bytes, BOOL exact) {
  static Wave wave;
  static BYTE got[70000];
  char what[200];
  WCHAR path[MAX_PATH + 40];
  IMFSinkWriter *writer = NULL;
  IMFSourceReader *reader = NULL;
  IMFMediaType *type = make_audio_type(tag, channels, rate, bits), *read_type = NULL;
  DWORD stream = 77, samples = 0, total = 0;
  HRESULT failure = S_OK;

  build_wave(&wave, tag, channels, rate, bits, 16, data_bytes, 0);
  temp_path(path, L"mfrw-written.wav");
  snprintf(what, sizeof what, "%s: MFCreateSinkWriterFromURL of a .wav path", name);
  check_hr(MFCreateSinkWriterFromURL(path, NULL, NULL, &writer), S_OK, what);
  if (!writer) return;
  snprintf(what, sizeof what, "%s: AddStream, SetInputMediaType, BeginWriting", name);
  check(IMFSinkWriter_AddStream(writer, type, &stream) == S_OK && stream == 0 && IMFSinkWriter_SetInputMediaType(writer, 0, type, NULL) == S_OK &&
          IMFSinkWriter_BeginWriting(writer) == S_OK, what);
  snprintf(what, sizeof what, "%s: WriteSample of every piece", name);
  check_hr(write_wave_samples(writer, &wave, 1000 - 1000 % wave.block, &samples), S_OK, what);
  snprintf(what, sizeof what, "%s: Finalize", name);
  check_hr(IMFSinkWriter_Finalize(writer), S_OK, what);
  IMFSinkWriter_Release(writer);
  const DWORD length = read_file(path, got, sizeof got);
  if (exact) {
    snprintf(what, sizeof what, "%s: the file is byte for byte the RIFF file expected", name);
    if (length != wave.length || memcmp(got, wave.bytes, length) != 0) {
      note("the file's length, expected", (long)length, (long)wave.length);
      for (DWORD i = 0; i < length && i < wave.length; ++i) {
        if (got[i] != wave.bytes[i]) {
          note("first difference at, value", (long)i, (long)got[i]);
          break;
        }
      }
    }
    check(length == wave.length && !memcmp(got, wave.bytes, length), what);
  } else {
    DWORD riff = 0;
    memcpy(&riff, got + 4, 4);
    snprintf(what, sizeof what, "%s: the file is a RIFF/WAVE file whose size field is right", name);
    check(length > 12 && !memcmp(got, "RIFF", 4) && !memcmp(got + 8, "WAVE", 4) && riff == length - 8, what);
  }
  snprintf(what, sizeof what, "%s: the source reader opens the file written", name);
  check_hr(MFCreateSourceReaderFromURL(path, NULL, &reader), S_OK, what);
  if (reader) {
    GUID subtype;
    UINT32 value = 0;
    snprintf(what, sizeof what, "%s: ... with the format written", name);
    check(IMFSourceReader_GetCurrentMediaType(reader, 0, &read_type) == S_OK && IMFMediaType_GetGUID(read_type, &MF_MT_SUBTYPE, &subtype) == S_OK &&
            IsEqualGUID(&subtype, tag == WAVE_FORMAT_PCM ? &MFAudioFormat_PCM : &MFAudioFormat_Float) &&
            IMFMediaType_GetUINT32(read_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &value) == S_OK && value == rate &&
            IMFMediaType_GetUINT32(read_type, &MF_MT_AUDIO_NUM_CHANNELS, &value) == S_OK && value == channels &&
            IMFMediaType_GetUINT32(read_type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &value) == S_OK && value == bits, what);
    if (read_type) IMFMediaType_Release(read_type);
    snprintf(what, sizeof what, "%s: ... and reads back exactly the bytes written", name);
    const BOOL ok = read_all(reader, got, sizeof got, &total, &failure) && total == wave.data_bytes && !memcmp(got, wave.bytes + wave.data_offset, total);
    if (!ok) note("bytes read back, written", (long)total, (long)wave.data_bytes);
    check(ok, what);
    IMFSourceReader_Release(reader);
  }
  IMFMediaType_Release(type);
  DeleteFileW(path);
}

static void test_writer_states(void) {
  static Wave wave;
  static BYTE got[70000];
  WCHAR path[MAX_PATH + 40];
  IMFSinkWriter *writer = (IMFSinkWriter *)(ULONG_PTR)1;
  IMFSinkWriterEx *ex = NULL;
  IMFAttributes *attributes = NULL;
  IMFMediaType *type = make_audio_type(WAVE_FORMAT_PCM, 2, 8000, 16), *other_rate = make_audio_type(WAVE_FORMAT_PCM, 2, 11025, 16);
  IMFMediaType *as_float = make_audio_type(WAVE_FORMAT_IEEE_FLOAT, 2, 8000, 32), *video = make_type(&MFMediaType_Video, &kSubtypeCoded);
  IMFMediaSink *sink = NULL;
  IMFStreamSink *stream_sink = NULL;
  IMFTransform *transform = NULL;
  MF_SINK_WRITER_STATISTICS stats;
  GUID category;
  DWORD stream = 77, samples = 0;
  BYTE silence[400] = {0};
  IMFSample *sample = make_sample(silence, sizeof silence, 0, 250000);

  build_wave(&wave, WAVE_FORMAT_PCM, 2, 8000, 16, 16, 8000, 0);

  /* What cannot be made. */
  check(MFCreateSinkWriterFromURL(NULL, NULL, NULL, &writer) == E_INVALIDARG && !writer, "MFCreateSinkWriterFromURL without a URL and a byte stream: E_INVALIDARG");
  check_hr(MFCreateSinkWriterFromURL(L"x.wav", NULL, NULL, NULL), E_POINTER, "... without a result: E_POINTER");
  temp_path(path, L"mfrw-none.mp4");
  writer = (IMFSinkWriter *)(ULONG_PTR)1;
  check(MFCreateSinkWriterFromURL(path, NULL, NULL, &writer) == MF_E_NOT_FOUND && !writer, "MFCreateSinkWriterFromURL for a container there is no sink for (.mp4): MF_E_NOT_FOUND");
  check(GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES, "... and no file is created");
  temp_path(path, L"mfrw-none.xyz");
  check_hr(MFCreateSinkWriterFromURL(path, NULL, NULL, &writer), MF_E_NOT_FOUND, "... for an extension that names no container: MF_E_NOT_FOUND");
  temp_path(path, L"mfrw-none");
  check_hr(MFCreateSinkWriterFromURL(path, NULL, NULL, &writer), MF_E_NOT_FOUND, "... for no extension at all: MF_E_NOT_FOUND");
  MFCreateAttributes(&attributes, 1);
  IMFAttributes_SetGUID(attributes, &MF_TRANSCODE_CONTAINERTYPE, &MFTranscodeContainerType_MPEG4);
  temp_path(path, L"mfrw-states.wav");
  check_hr(MFCreateSinkWriterFromURL(path, NULL, attributes, &writer), MF_E_NOT_FOUND, "MF_TRANSCODE_CONTAINERTYPE goes before the extension: MPEG-4 for a .wav path is MF_E_NOT_FOUND");
  check(MFCreateSinkWriterFromMediaSink(NULL, NULL, &writer) == E_INVALIDARG && !writer, "MFCreateSinkWriterFromMediaSink(NULL): E_INVALIDARG");

  /* MF_TRANSCODE_CONTAINERTYPE names WAVE for a path that says nothing. */
  IMFAttributes_SetGUID(attributes, &MF_TRANSCODE_CONTAINERTYPE, &MFTranscodeContainerType_WAVE);
  temp_path(path, L"mfrw-states.bin");
  check_hr(MFCreateSinkWriterFromURL(path, NULL, attributes, &writer), S_OK, "MFCreateSinkWriterFromURL with MF_TRANSCODE_CONTAINERTYPE = WAVE");
  IMFAttributes_Release(attributes);
  if (!writer) return;
  check(IMFSinkWriter_QueryInterface(writer, &IID_IMFSinkWriterEx, (void **)&ex) == S_OK && ex, "the writer is an IMFSinkWriterEx");

  /* Before any stream. */
  check_hr(IMFSinkWriter_BeginWriting(writer), MF_E_SINK_NO_STREAMS, "BeginWriting without a stream: MF_E_SINK_NO_STREAMS");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, type, NULL), MF_E_INVALIDSTREAMNUMBER, "SetInputMediaType of a stream there is not: MF_E_INVALIDSTREAMNUMBER");
  check_hr(IMFSinkWriter_WriteSample(writer, 0, sample), MF_E_INVALIDSTREAMNUMBER, "WriteSample of a stream there is not");
  check_hr(IMFSinkWriter_AddStream(writer, NULL, &stream), E_INVALIDARG, "AddStream(NULL): E_INVALIDARG");
  check_hr(IMFSinkWriter_AddStream(writer, type, NULL), E_POINTER, "AddStream without an index: E_POINTER");
  check_hr(IMFSinkWriter_AddStream(writer, video, &stream), MF_E_INVALIDMEDIATYPE, "AddStream of a type a WAVE file cannot hold: MF_E_INVALIDMEDIATYPE");
  check(IMFSinkWriter_AddStream(writer, type, &stream) == S_OK && stream == 0, "AddStream gives stream 0");
  check_hr(IMFSinkWriter_AddStream(writer, type, &stream), MF_E_STREAMSINKS_FIXED, "a second stream in a WAVE file: MF_E_STREAMSINKS_FIXED");

  /* Input types. */
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, NULL, NULL), E_INVALIDARG, "SetInputMediaType(NULL): E_INVALIDARG");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, video, NULL), MF_E_INVALIDMEDIATYPE, "SetInputMediaType with another major type: MF_E_INVALIDMEDIATYPE");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, as_float, NULL), MF_E_TOPO_CODEC_NOT_FOUND, "SetInputMediaType with a subtype no encoder turns into the target: MF_E_TOPO_CODEC_NOT_FOUND");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, other_rate, NULL), MF_E_INVALIDMEDIATYPE, "SetInputMediaType with a rate no converter turns into the target: MF_E_INVALIDMEDIATYPE");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, type, NULL), S_OK, "SetInputMediaType with the target type");
  if (ex) check_hr(IMFSinkWriterEx_GetTransformForStream(ex, 0, 0, &category, &transform), MF_E_INVALIDINDEX, "GetTransformForStream of a stream written as it is: MF_E_INVALIDINDEX");

  /* Before BeginWriting. */
  check_hr(IMFSinkWriter_WriteSample(writer, 0, sample), MF_E_INVALIDREQUEST, "WriteSample before BeginWriting: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_SendStreamTick(writer, 0, 0), MF_E_INVALIDREQUEST, "SendStreamTick before BeginWriting: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_NotifyEndOfSegment(writer, 0), MF_E_INVALIDREQUEST, "NotifyEndOfSegment before BeginWriting: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_Flush(writer, 0), MF_E_INVALIDREQUEST, "Flush before BeginWriting: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_Finalize(writer), MF_E_INVALIDREQUEST, "Finalize before BeginWriting: MF_E_INVALIDREQUEST");
  memset(&stats, 0, sizeof stats);
  stats.cb = sizeof stats;
  check(IMFSinkWriter_GetStatistics(writer, 0, &stats) == S_OK && stats.qwNumSamplesReceived == 0 && stats.qwNumSamplesProcessed == 0, "GetStatistics before anything is written: zeros");
  check(IMFSinkWriter_GetServiceForStream(writer, MF_SINK_WRITER_MEDIASINK, &kNullGuid, &IID_IMFMediaSink, (void **)&sink) == S_OK && sink, "GetServiceForStream(MF_SINK_WRITER_MEDIASINK) gives the media sink");
  if (sink) {
    DWORD characteristics = 0, count = 0;
    check(IMFMediaSink_GetCharacteristics(sink, &characteristics) == S_OK && (characteristics & MEDIASINK_FIXED_STREAMS) && (characteristics & MEDIASINK_RATELESS),
          "... the WAVE sink: fixed streams, rateless");
    check(IMFMediaSink_GetStreamSinkCount(sink, &count) == S_OK && count == 1, "... with one stream sink");
    IMFMediaSink_Release(sink);
  }
  check(IMFSinkWriter_GetServiceForStream(writer, 0, &kNullGuid, &IID_IMFStreamSink, (void **)&stream_sink) == S_OK && stream_sink, "GetServiceForStream of a stream gives its stream sink");
  if (stream_sink) IMFStreamSink_Release(stream_sink);
  check_hr(IMFSinkWriter_GetServiceForStream(writer, 4, &kNullGuid, &IID_IUnknown, (void **)&sink), MF_E_INVALIDSTREAMNUMBER, "GetServiceForStream of a stream there is not");

  /* Writing. */
  check_hr(IMFSinkWriter_BeginWriting(writer), S_OK, "BeginWriting");
  check_hr(IMFSinkWriter_BeginWriting(writer), MF_E_INVALIDREQUEST, "BeginWriting twice: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_AddStream(writer, type, &stream), MF_E_INVALIDREQUEST, "AddStream after BeginWriting: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_WriteSample(writer, 0, NULL), E_INVALIDARG, "WriteSample(NULL): E_INVALIDARG");
  check_hr(IMFSinkWriter_PlaceMarker(writer, 0, NULL), MF_E_INVALIDREQUEST, "PlaceMarker without a callback: MF_E_INVALIDREQUEST");
  check_hr(write_wave_samples(writer, &wave, 800, &samples), S_OK, "ten samples are written");
  check_hr(IMFSinkWriter_SendStreamTick(writer, 0, 2500000), S_OK, "SendStreamTick");
  check_hr(IMFSinkWriter_SendStreamTick(writer, 3, 0), MF_E_INVALIDSTREAMNUMBER, "SendStreamTick of a stream there is not");
  check_hr(IMFSinkWriter_NotifyEndOfSegment(writer, MF_SINK_WRITER_ALL_STREAMS), S_OK, "NotifyEndOfSegment(MF_SINK_WRITER_ALL_STREAMS)");
  check_hr(IMFSinkWriter_Flush(writer, 0), S_OK, "Flush (everything written has reached the sink already)");
  stats.cb = sizeof stats - 4;
  check_hr(IMFSinkWriter_GetStatistics(writer, 0, &stats), E_INVALIDARG, "GetStatistics with a wrong structure size: E_INVALIDARG");
  check_hr(IMFSinkWriter_GetStatistics(writer, 0, NULL), E_POINTER, "GetStatistics(NULL): E_POINTER");
  memset(&stats, 0xee, sizeof stats);
  stats.cb = sizeof stats;
  check_hr(IMFSinkWriter_GetStatistics(writer, 2, &stats), MF_E_INVALIDSTREAMNUMBER, "GetStatistics of a stream there is not");
  const HRESULT stats_hr = IMFSinkWriter_GetStatistics(writer, 0, &stats);
  const BOOL stats_ok = stats_hr == S_OK && stats.cb == sizeof stats && stats.qwNumSamplesReceived == 10 && stats.qwNumSamplesEncoded == 10 &&
                        stats.qwNumSamplesProcessed == 10 && stats.qwNumStreamTicksReceived == 1 && stats.qwByteCountProcessed == 8000 && stats.dwByteCountQueued == 0 &&
                        stats.llLastTimestampReceived == 2250000 && stats.llLastTimestampEncoded == 2250000 && stats.llLastTimestampProcessed == 2250000 &&
                        stats.llLastStreamTickReceived == 2500000 && stats.llLastSinkSampleRequest > 0;
  if (!stats_ok) printf("mfreadwritetest:   (statistics: hr 0x%08lx received %lu encoded %lu processed %lu ticks %lu bytes %lu queued %lu last %ld/%ld/%ld tick %ld)\n",
                        (unsigned long)stats_hr, (unsigned long)stats.qwNumSamplesReceived, (unsigned long)stats.qwNumSamplesEncoded, (unsigned long)stats.qwNumSamplesProcessed,
                        (unsigned long)stats.qwNumStreamTicksReceived, (unsigned long)stats.qwByteCountProcessed, (unsigned long)stats.dwByteCountQueued,
                        (long)stats.llLastTimestampReceived, (long)stats.llLastTimestampEncoded, (long)stats.llLastTimestampProcessed, (long)stats.llLastStreamTickReceived);
  check(stats_ok, "GetStatistics counts what was written: samples received, encoded and processed, the tick, the bytes, the last times");
  memset(&stats, 0, sizeof stats);
  stats.cb = sizeof stats;
  check(IMFSinkWriter_GetStatistics(writer, MF_SINK_WRITER_ALL_STREAMS, &stats) == S_OK && stats.qwNumSamplesReceived == 10 && stats.qwByteCountProcessed == 8000,
        "GetStatistics(MF_SINK_WRITER_ALL_STREAMS) sums the streams");

  /* Finalized. */
  check_hr(IMFSinkWriter_Finalize(writer), S_OK, "Finalize");
  check_hr(IMFSinkWriter_Finalize(writer), MF_E_INVALIDREQUEST, "Finalize twice: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_WriteSample(writer, 0, sample), MF_E_INVALIDREQUEST, "WriteSample after Finalize: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_BeginWriting(writer), MF_E_INVALIDREQUEST, "BeginWriting after Finalize: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, type, NULL), MF_E_INVALIDREQUEST, "SetInputMediaType after Finalize: MF_E_INVALIDREQUEST");
  check_hr(IMFSinkWriter_SendStreamTick(writer, 0, 0), MF_E_INVALIDREQUEST, "SendStreamTick after Finalize: MF_E_INVALIDREQUEST");
  stats.cb = sizeof stats;
  check(IMFSinkWriter_GetStatistics(writer, 0, &stats) == S_OK && stats.qwNumSamplesProcessed == 10, "GetStatistics after Finalize still counts");
  if (ex) IMFSinkWriterEx_Release(ex);
  check(IMFSinkWriter_Release(writer) == 0, "the writer's last reference");
  const DWORD length = read_file(path, got, sizeof got);
  check(length == wave.length && !memcmp(got, wave.bytes, length), "the file holds the ten samples in a complete RIFF file (the flush and the markers added nothing)");
  DeleteFileW(path);

  /* A writer let go of without Finalize still leaves a complete file. */
  temp_path(path, L"mfrw-abandoned.wav");
  writer = NULL;
  MFCreateSinkWriterFromURL(path, NULL, NULL, &writer);
  if (writer) {
    IMFSinkWriter_AddStream(writer, type, &stream);
    IMFSinkWriter_BeginWriting(writer);
    write_wave_samples(writer, &wave, 800, &samples);
    IMFSinkWriter_Release(writer);
    for (int i = 0; i < 100 && read_file(path, got, sizeof got) != wave.length; ++i) Sleep(10);
    const DWORD abandoned = read_file(path, got, sizeof got);
    check(abandoned == wave.length && !memcmp(got, wave.bytes, abandoned), "a writer released without Finalize leaves a complete RIFF file of what was written");
    DeleteFileW(path);
  }
  IMFSample_Release(sample);
  IMFMediaType_Release(type);
  IMFMediaType_Release(other_rate);
  IMFMediaType_Release(as_float);
  IMFMediaType_Release(video);
}

/* An encoder of this program, the asynchronous callback, a sink of the program's, throttling off. */
static void test_writer_more(void) {
  static Wave wave, inverted;
  static BYTE got[70000];
  WCHAR path[MAX_PATH + 40];
  IMFSinkWriter *writer = NULL;
  IMFSinkWriterEx *ex = NULL;
  IMFAttributes *attributes = NULL;
  IMFMediaType *pcm = make_audio_type(WAVE_FORMAT_PCM, 2, 8000, 16), *as_float = make_audio_type(WAVE_FORMAT_IEEE_FLOAT, 2, 8000, 32);
  TransformFactory factory = {{(IClassFactoryVtbl *)&tf_vtbl}, MFMediaType_Audio, MFAudioFormat_Float, MFAudioFormat_PCM};
  const MFT_REGISTER_TYPE_INFO in_info = {MFMediaType_Audio, MFAudioFormat_Float}, out_info = {MFMediaType_Audio, MFAudioFormat_PCM};
  WriterCallback cb = {{(IMFSinkWriterCallbackVtbl *)&wc_vtbl}, CreateEventW(NULL, FALSE, FALSE, NULL), CreateEventW(NULL, FALSE, FALSE, NULL), E_FAIL, 0, 0, 77, NULL};
  MF_SINK_WRITER_STATISTICS stats;
  IMFTransform *transform = NULL;
  GUID category;
  DWORD stream = 0, samples = 0, total = 0;
  HRESULT failure = S_OK;

  /* The encoder inverts every byte: the file must hold the inverted samples, the last of which the encoder gives only when it is drained. */
  build_wave(&wave, WAVE_FORMAT_PCM, 2, 8000, 16, 16, 8000, 0);
  inverted = wave;
  for (DWORD i = 0; i < wave.data_bytes; ++i) inverted.bytes[wave.data_offset + i] = (BYTE)~wave.bytes[wave.data_offset + i];
  check_hr(MFTRegisterLocal(&factory.iface, &MFT_CATEGORY_AUDIO_ENCODER, L"test encoder", MFT_ENUM_FLAG_SYNCMFT, 1, &in_info, 1, &out_info), S_OK, "MFTRegisterLocal of an encoder");
  temp_path(path, L"mfrw-encoded.wav");
  MFCreateAttributes(&attributes, 2);
  IMFAttributes_SetUnknown(attributes, &MF_SINK_WRITER_ASYNC_CALLBACK, (IUnknown *)&cb.iface);
  check_hr(MFCreateSinkWriterFromURL(path, NULL, attributes, &writer), S_OK, "a writer with MF_SINK_WRITER_ASYNC_CALLBACK");
  if (writer) {
    IMFSinkWriter_QueryInterface(writer, &IID_IMFSinkWriterEx, (void **)&ex);
    check_hr(IMFSinkWriter_AddStream(writer, pcm, &stream), S_OK, "AddStream of a PCM target");
    check_hr(IMFSinkWriter_SetInputMediaType(writer, 0, as_float, NULL), S_OK, "SetInputMediaType with the encoder's input: the encoder is put in");
    if (ex) {
      check(IMFSinkWriterEx_GetTransformForStream(ex, 0, 0, &category, &transform) == S_OK && transform && IsEqualGUID(&category, &MFT_CATEGORY_AUDIO_ENCODER),
            "GetTransformForStream gives the encoder with its category");
      if (transform) IMFTransform_Release(transform);
      check_hr(IMFSinkWriterEx_GetTransformForStream(ex, 0, 1, &category, &transform), MF_E_INVALIDINDEX, "... and MF_E_INVALIDINDEX past it");
      IMFSinkWriterEx_Release(ex);
    }
    transform = NULL;
    check(IMFSinkWriter_GetServiceForStream(writer, 0, &kNullGuid, &IID_IMFTransform, (void **)&transform) == S_OK && transform, "GetServiceForStream of the stream gives the encoder");
    if (transform) IMFTransform_Release(transform);
    check_hr(IMFSinkWriter_BeginWriting(writer), S_OK, "BeginWriting");
    check_hr(write_wave_samples(writer, &wave, 800, &samples), S_OK, "ten samples are written");
    memset(&stats, 0, sizeof stats);
    stats.cb = sizeof stats;
    check(IMFSinkWriter_GetStatistics(writer, 0, &stats) == S_OK && stats.qwNumSamplesReceived == 10 && stats.qwNumSamplesEncoded == 9,
          "the statistics tell the truth: ten received, nine out of the encoder so far");
    check_hr(IMFSinkWriter_PlaceMarker(writer, 0, (void *)(ULONG_PTR)0x1234), S_OK, "PlaceMarker");
    check(WaitForSingleObject(cb.marked, 10000) == WAIT_OBJECT_0 && cb.markers == 1 && cb.marker_stream == 0 && cb.marker_context == (void *)(ULONG_PTR)0x1234,
          "OnMarker is called with the stream and the context");
    check_hr(IMFSinkWriter_PlaceMarker(writer, 5, NULL), MF_E_INVALIDSTREAMNUMBER, "PlaceMarker of a stream there is not");
    check_hr(IMFSinkWriter_Finalize(writer), S_OK, "Finalize with a callback returns at once");
    check(WaitForSingleObject(cb.finalized, 20000) == WAIT_OBJECT_0 && cb.finalizes == 1 && cb.result == S_OK, "OnFinalize is called once, with S_OK");
    stats.cb = sizeof stats;
    check(IMFSinkWriter_GetStatistics(writer, 0, &stats) == S_OK && stats.qwNumSamplesEncoded == 10 && stats.qwNumSamplesProcessed == 10 && stats.qwByteCountProcessed == 8000,
          "... and the encoder was drained: ten encoded, ten processed");
    check_hr(IMFSinkWriter_WriteSample(writer, 0, NULL), E_INVALIDARG, "WriteSample(NULL) after Finalize");
    IMFSinkWriter_Release(writer);
    const DWORD length = read_file(path, got, sizeof got);
    check(length == inverted.length && !memcmp(got, inverted.bytes, length), "the file holds the encoder's output, all of it, in order");
    DeleteFileW(path);
  }
  IMFAttributes_Release(attributes);
  check_hr(MFTUnregisterLocal(&factory.iface), S_OK, "MFTUnregisterLocal");

  /* A sink of the program's: MFCreateWAVEMediaSink over a byte stream, MFCreateSinkWriterFromMediaSink, throttling off. */
  IMFByteStream *bytes = NULL;
  IMFMediaSink *sink = NULL;
  check(pMFCreateWAVEMediaSink != NULL, "mfsrcsnk.dll exports MFCreateWAVEMediaSink");
  if (!pMFCreateWAVEMediaSink) return;
  check_hr(MFCreateTempFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, &bytes), S_OK, "MFCreateTempFile");
  check_hr(pMFCreateWAVEMediaSink(NULL, pcm, &sink), E_INVALIDARG, "MFCreateWAVEMediaSink without a byte stream: E_INVALIDARG");
  check_hr(pMFCreateWAVEMediaSink(bytes, NULL, &sink), E_INVALIDARG, "MFCreateWAVEMediaSink without a type: E_INVALIDARG");
  IMFMediaType *video = make_type(&MFMediaType_Video, &kSubtypeCoded);
  check_hr(pMFCreateWAVEMediaSink(bytes, video, &sink), MF_E_INVALIDMEDIATYPE, "MFCreateWAVEMediaSink with a video type: MF_E_INVALIDMEDIATYPE");
  IMFMediaType_Release(video);
  IMFByteStream_SetCurrentPosition(bytes, 0);
  check_hr(pMFCreateWAVEMediaSink(bytes, pcm, &sink), S_OK, "MFCreateWAVEMediaSink");
  if (sink) {
    IMFStreamSink *stream_sink = NULL;
    IMFMediaTypeHandler *handler = NULL;
    IMFMediaType *current = NULL;
    DWORD id = 77;
    check_hr(IMFMediaSink_AddStreamSink(sink, 1, pcm, &stream_sink), MF_E_STREAMSINKS_FIXED, "the WAVE sink takes no more streams: MF_E_STREAMSINKS_FIXED");
    check_hr(IMFMediaSink_RemoveStreamSink(sink, 0), MF_E_STREAMSINKS_FIXED, "... and gives none up");
    check(IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream_sink) == S_OK && stream_sink && IMFStreamSink_GetIdentifier(stream_sink, &id) == S_OK && id == 0, "its stream sink");
    check_hr(IMFMediaSink_GetStreamSinkByIndex(sink, 1, &stream_sink + 0 * 1), MF_E_INVALIDINDEX, "GetStreamSinkByIndex(1): MF_E_INVALIDINDEX");
    if (SUCCEEDED(IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream_sink)) && stream_sink) {
      check(IMFStreamSink_GetMediaTypeHandler(stream_sink, &handler) == S_OK && handler && IMFMediaTypeHandler_GetCurrentMediaType(handler, &current) == S_OK &&
              type_has_subtype(current, &MFAudioFormat_PCM), "the stream sink's type is the one the sink was made for");
      if (current) IMFMediaType_Release(current);
      if (handler) {
        check_hr(IMFMediaTypeHandler_IsMediaTypeSupported(handler, as_float, NULL), MF_E_INVALIDMEDIATYPE, "... and it supports no other");
        IMFMediaTypeHandler_Release(handler);
      }
      IMFSample *early = make_sample(wave.bytes, 16, 0, 0);
      check_hr(IMFStreamSink_ProcessSample(stream_sink, early), MF_E_INVALIDREQUEST, "ProcessSample before the clock runs: MF_E_INVALIDREQUEST");
      IMFSample_Release(early);
      IMFStreamSink_Release(stream_sink);
      IMFStreamSink_Release(stream_sink);
    }
    MFCreateAttributes(&attributes, 1);
    IMFAttributes_SetUINT32(attributes, &MF_SINK_WRITER_DISABLE_THROTTLING, 1);
    writer = NULL;
    check_hr(MFCreateSinkWriterFromMediaSink(sink, attributes, &writer), S_OK, "MFCreateSinkWriterFromMediaSink with MF_SINK_WRITER_DISABLE_THROTTLING");
    IMFAttributes_Release(attributes);
    if (writer) {
      check_hr(IMFSinkWriter_AddStream(writer, pcm, &stream), MF_E_STREAMSINKS_FIXED, "the sink's stream is the writer's stream 0; another: MF_E_STREAMSINKS_FIXED");
      check_hr(IMFSinkWriter_BeginWriting(writer), S_OK, "BeginWriting (the input type is the stream sink's)");
      check_hr(write_wave_samples(writer, &wave, 400, &samples), S_OK, "twenty samples are written without waiting for the sink");
      check_hr(IMFSinkWriter_Finalize(writer), S_OK, "Finalize waits for the sink to take them all");
      memset(&stats, 0, sizeof stats);
      stats.cb = sizeof stats;
      check(IMFSinkWriter_GetStatistics(writer, 0, &stats) == S_OK && stats.qwNumSamplesReceived == 20 && stats.qwNumSamplesProcessed == 20 && stats.dwByteCountQueued == 0,
            "... twenty received, twenty processed, nothing queued");
      IMFSinkWriter_Release(writer);
      QWORD length = 0;
      ULONG read = 0;
      check(IMFByteStream_GetLength(bytes, &length) == S_OK && length == wave.length, "the byte stream holds a file of the right length");
      IMFByteStream_SetCurrentPosition(bytes, 0);
      check(IMFByteStream_Read(bytes, got, sizeof got, &read) == S_OK && read == wave.length && !memcmp(got, wave.bytes, read), "... byte for byte the RIFF file expected");
      /* (the source reader finds the WAVE handler for a stream that has no name and no type) */
      IMFSourceReader *reader = NULL;
      IMFByteStream_SetCurrentPosition(bytes, 0);
      check_hr(MFCreateSourceReaderFromByteStream(bytes, NULL, &reader), S_OK, "MFCreateSourceReaderFromByteStream of what was written");
      if (reader) {
        check(read_all(reader, got, sizeof got, &total, &failure) && total == wave.data_bytes && !memcmp(got, wave.bytes + wave.data_offset, total), "... reads the samples back");
        IMFSourceReader_Release(reader);
      }
    }
    IMFMediaSink_Release(sink);
  }
  if (bytes) IMFByteStream_Release(bytes);
  IMFMediaType_Release(pcm);
  IMFMediaType_Release(as_float);
  CloseHandle(cb.finalized);
  CloseHandle(cb.marked);
}

/* ---- 9. The class factory ---- */

static void test_class_factory(void) {
  IMFReadWriteClassFactory *factory = NULL;
  IMFSourceReader *reader = NULL;
  IMFSinkWriter *writer = NULL;
  IUnknown *unknown = (IUnknown *)(ULONG_PTR)1;
  TestSource *source = test_source_new(2, 2);
  WCHAR path[MAX_PATH + 40];
  static Wave wave;

  check(CoCreateInstance(&CLSID_MFReadWriteClassFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IMFReadWriteClassFactory, (void **)&factory) == S_OK && factory,
        "CoCreateInstance(CLSID_MFReadWriteClassFactory)");
  if (!factory) {
    IMFMediaSource_Release(&source->iface);
    return;
  }
  check(IMFReadWriteClassFactory_CreateInstanceFromObject(factory, &CLSID_MFSourceReader, (IUnknown *)&source->iface, NULL, &IID_IMFSourceReader, (void **)&reader) == S_OK && reader,
        "CreateInstanceFromObject(CLSID_MFSourceReader, a media source)");
  if (reader) {
    Read r = read_one(reader, 0, 0);
    check(read_is(&r, 0, 0), "... a reader that reads");
    IMFSourceReader_Release(reader);
  }
  IMFMediaSource_Release(&source->iface);
  check(IMFReadWriteClassFactory_CreateInstanceFromObject(factory, &CLSID_MFReadWriteClassFactory, (IUnknown *)factory, NULL, &IID_IUnknown, (void **)&unknown) != S_OK && !unknown,
        "CreateInstanceFromObject of a class it does not make fails and clears the result");
  build_wave(&wave, WAVE_FORMAT_PCM, 1, 8000, 16, 16, 1600, 0);
  temp_path(path, L"mfrw-factory.wav");
  write_file(path, wave.bytes, wave.length);
  reader = NULL;
  check(IMFReadWriteClassFactory_CreateInstanceFromURL(factory, &CLSID_MFSourceReader, path, NULL, &IID_IMFSourceReader, (void **)&reader) == S_OK && reader,
        "CreateInstanceFromURL(CLSID_MFSourceReader, a .wav path)");
  if (reader) IMFSourceReader_Release(reader);
  IMFByteStream *stream = memory_stream(wave.bytes, wave.length);
  reader = NULL;
  check(IMFReadWriteClassFactory_CreateInstanceFromObject(factory, &CLSID_MFSourceReader, (IUnknown *)stream, NULL, &IID_IMFSourceReader, (void **)&reader) == S_OK && reader,
        "CreateInstanceFromObject(CLSID_MFSourceReader, a byte stream)");
  if (reader) IMFSourceReader_Release(reader);
  IMFByteStream_Release(stream);
  DeleteFileW(path);
  check(IMFReadWriteClassFactory_CreateInstanceFromURL(factory, &CLSID_MFSinkWriter, path, NULL, &IID_IMFSinkWriter, (void **)&writer) == S_OK && writer,
        "CreateInstanceFromURL(CLSID_MFSinkWriter, a .wav path)");
  if (writer) IMFSinkWriter_Release(writer);
  DeleteFileW(path);
  IMFReadWriteClassFactory_Release(factory);
  check(sources_gone(), "the source is gone");
}

int main(void) {
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  check_hr(MFStartup(MF_VERSION, MFSTARTUP_FULL), S_OK, "MFStartup");
  HMODULE module = LoadLibraryW(L"mfsrcsnk.dll");
  if (module) pMFCreateWAVEMediaSink = (CreateWaveSink)(void *)GetProcAddress(module, "MFCreateWAVEMediaSink");
  test_reader_basics();
  test_reader_events();
  test_reader_decoder();
  test_reader_async();
  test_wave_formats();
  test_wave_source();
  test_resolver();
  test_malformed();
  test_writer_file("PCM 16 bit stereo", WAVE_FORMAT_PCM, 2, 44100, 16, 44100, TRUE);
  test_writer_file("PCM 8 bit mono, an odd number of bytes", WAVE_FORMAT_PCM, 1, 8000, 8, 4001, TRUE);
  test_writer_file("PCM 24 bit stereo", WAVE_FORMAT_PCM, 2, 8000, 24, 12000, TRUE);
  test_writer_file("float 32 bit stereo", WAVE_FORMAT_IEEE_FLOAT, 2, 8000, 32, 16000, FALSE);
  test_writer_states();
  test_writer_more();
  test_class_factory();
  check_hr(MFShutdown(), S_OK, "MFShutdown");
  printf("mfreadwritetest: %d checks, %d failed\n", g_passed + g_failed, g_failed);
  fflush(stdout);
  return g_failed ? 1 : 42;
}
