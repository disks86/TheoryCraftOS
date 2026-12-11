/* mfsrcsnk.dll: the WAVE byte stream handler and its media source. Included by mfsrcsnk.c.
 *
 * A RIFF/WAVE byte stream is a list of chunks (a four-character name, a 32-bit size, the bytes, a pad byte after an odd size) inside "RIFF" <size> "WAVE".
 * The source needs two of them: "fmt " (a WAVEFORMAT of 14 bytes, a PCMWAVEFORMAT of 16, a WAVEFORMATEX of 18 and more, a WAVEFORMATEXTENSIBLE of 40) and
 * "data"; every other chunk is passed over. The sizes are the file's word, so each is checked against the stream's length: a "data" chunk that says more
 * than the stream holds (a recording that was cut off, or one whose header was never completed) is played as far as it goes, in whole blocks.
 *
 * The source has one audio stream whose media type is the format of the file (PCM, IEEE float, the sub-format of an extensible format, or any other format
 * tag as the subtype of that tag: a decoder for it is somebody else's business). It delivers the bytes of "data" in order, a tenth of a second a sample, in
 * whole blocks; the time of a sample is exact in frames for the PCM formats and follows the average byte rate for the others. It can seek and pause, and
 * runs at any rate forwards (IMFRateControl: the rate changes nothing in what it delivers, since nothing here presents it).
 * Its events are queued by the calls that cause them (Start, Pause, Stop, RequestSample), so they reach a subscriber on a work queue thread of mfplat.dll. */

/* ---- The file ---- */

typedef struct WaveInfo {
  WAVEFORMATEX *format;      /* (with its extra bytes; `format_bytes` in all) */
  UINT32 format_bytes;
  BOOL linear;      /* frames of a fixed size: times are counted in frames */
  QWORD data_offset, data_bytes;      /* (whole blocks, inside the stream) */
  QWORD file_bytes;
  LONGLONG duration;
} WaveInfo;

#define WAVE_FORMAT_BYTES_MAX (sizeof(WAVEFORMATEX) + 0xffffu)      /* (cbSize is 16 bits) */

/* The time of a byte offset into the data, in 100 ns units. */
static LONGLONG wave_time_of(const WaveInfo *info, QWORD offset) {
  if (info->linear) return MFllMulDiv((LONGLONG)(offset / info->format->nBlockAlign), 10000000, info->format->nSamplesPerSec, 0);
  return MFllMulDiv((LONGLONG)offset, 10000000, info->format->nAvgBytesPerSec, 0);
}
/* The offset of the block a time falls in (the end of the data for a time past it). */
static QWORD wave_offset_of(const WaveInfo *info, LONGLONG time) {
  LONGLONG offset;
  if (time <= 0) return 0;
  if (info->linear) {
    const LONGLONG frame = MFllMulDiv(time, info->format->nSamplesPerSec, 10000000, 0);
    if ((QWORD)frame >= info->data_bytes / info->format->nBlockAlign) return info->data_bytes;
    return (QWORD)frame * info->format->nBlockAlign;
  }
  offset = MFllMulDiv(time, info->format->nAvgBytesPerSec, 10000000, 0);
  if ((QWORD)offset >= info->data_bytes) return info->data_bytes;
  return (QWORD)offset - (QWORD)offset % info->format->nBlockAlign;
}

static void wave_info_free(WaveInfo *info) {
  mf_free(info->format);
  memset(info, 0, sizeof *info);
}

/* The format of a "fmt " chunk of `size` bytes at `offset` as a WAVEFORMATEX with its extra bytes. */
static HRESULT wave_read_format(IMFByteStream *stream, QWORD offset, DWORD size, WaveInfo *info) {
  HRESULT hr;
  if (size < sizeof(WAVEFORMAT)) return MF_E_INVALID_FILE_FORMAT;
  const UINT32 stored = size > WAVE_FORMAT_BYTES_MAX ? (UINT32)WAVE_FORMAT_BYTES_MAX : size;
  /* (at least a whole WAVEFORMATEX, zeroed where the chunk is shorter: wBitsPerSample and cbSize) */
  const UINT32 bytes = stored < sizeof(WAVEFORMATEX) ? (UINT32)sizeof(WAVEFORMATEX) : stored;
  WAVEFORMATEX *format = mf_calloc(bytes);
  if (!format) return E_OUTOFMEMORY;
  if (FAILED(hr = stream_read_at(stream, offset, format, stored))) {
    mf_free(format);
    return hr;
  }
  /* The extra bytes are the ones the chunk holds, whatever cbSize says. */
  if (stored < sizeof(WAVEFORMATEX)) format->cbSize = 0;
  else if (format->cbSize > stored - sizeof(WAVEFORMATEX)) format->cbSize = (WORD)(stored - sizeof(WAVEFORMATEX));
  /* A WAVEFORMAT has no sample size: for PCM it follows from the block. */
  if (stored < sizeof(PCMWAVEFORMAT) && format->wFormatTag == WAVE_FORMAT_PCM && format->nChannels) {
    format->wBitsPerSample = (WORD)(format->nBlockAlign / format->nChannels * 8);
  }
  info->format = format;
  info->format_bytes = (UINT32)sizeof(WAVEFORMATEX) + format->cbSize;
  return S_OK;
}

/* Reads the chunks of a RIFF/WAVE stream. MF_E_UNSUPPORTED_BYTESTREAM_TYPE for a stream that is not one (RF64 among them), MF_E_INVALID_FILE_FORMAT for
 * one without a usable format or without data. */
static HRESULT wave_parse(IMFByteStream *stream, WaveInfo *info) {
  BYTE header[12];
  QWORD length = 0, position = sizeof header;
  BOOL have_data = FALSE;
  HRESULT hr;
  memset(info, 0, sizeof *info);
  if (FAILED(hr = IMFByteStream_GetLength(stream, &length))) return hr;
  if (length < sizeof header) return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
  if (FAILED(hr = stream_read_at(stream, 0, header, sizeof header))) return hr == MF_E_INVALID_FILE_FORMAT ? MF_E_UNSUPPORTED_BYTESTREAM_TYPE : hr;
  /* ("RF64" and "BW64" keep their sizes in a "ds64" chunk: not read here) */
  if (memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
  info->file_bytes = length;
  /* (the size in the header is not trusted: the chunks are followed to the end of the stream) */
  while ((!info->format || !have_data) && length - position >= 8) {
    BYTE chunk[8];
    if (FAILED(hr = stream_read_at(stream, position, chunk, sizeof chunk))) goto failed;
    const DWORD size = read_le32(chunk + 4);
    const QWORD body = position + 8, left = length - body;      /* (position + 8 <= length was checked) */
    if (memcmp(chunk, "fmt ", 4) == 0 && !info->format) {
      if (size > left) { hr = MF_E_INVALID_FILE_FORMAT; goto failed; }
      if (FAILED(hr = wave_read_format(stream, body, size, info))) goto failed;
    } else if (memcmp(chunk, "data", 4) == 0 && !have_data) {
      have_data = TRUE;
      info->data_offset = body;
      info->data_bytes = size > left ? left : size;
    }
    /* (to the next chunk: after the pad byte of an odd size; a chunk that runs past the end is the last) */
    const QWORD padded = (QWORD)size + (size & 1);
    if (padded > left) break;
    position = body + padded;
  }
  if (!info->format || !have_data) { hr = MF_E_INVALID_FILE_FORMAT; goto failed; }
  const WAVEFORMATEX *format = info->format;
  if (!format->nChannels || !format->nSamplesPerSec || !format->nBlockAlign) { hr = MF_E_INVALID_FILE_FORMAT; goto failed; }
  if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) { hr = MF_E_INVALID_FILE_FORMAT; goto failed; }
  info->linear = format_is_linear(format);
  if (info->linear) {
    /* (a frame is a sample of each channel, in whole bytes: a file that says otherwise cannot be cut into frames) */
    if (!format->wBitsPerSample || (format->wBitsPerSample & 7) || (DWORD)format->nChannels * (format->wBitsPerSample / 8) != format->nBlockAlign) {
      hr = MF_E_INVALID_FILE_FORMAT;
      goto failed;
    }
    /* (the byte rate of such a format is the frame rate times the frame, whatever the file says) */
    info->format->nAvgBytesPerSec = format->nSamplesPerSec * format->nBlockAlign;
    if (info->format->nAvgBytesPerSec / format->nBlockAlign != format->nSamplesPerSec) { hr = MF_E_INVALID_FILE_FORMAT; goto failed; }
  } else if (!format->nAvgBytesPerSec) {
    hr = MF_E_INVALID_FILE_FORMAT;      /* (nothing says how long a byte lasts) */
    goto failed;
  }
  info->data_bytes -= info->data_bytes % format->nBlockAlign;
  info->duration = wave_time_of(info, info->data_bytes);
  return S_OK;
failed:
  wave_info_free(info);
  return hr;
}

/* ---- The media source and its stream ---- */

enum { SOURCE_STOPPED, SOURCE_STARTED, SOURCE_PAUSED };

typedef struct WaveSource WaveSource;
typedef struct WaveStream {
  IMFMediaStream IMFMediaStream_iface;
  LONG ref;
  WaveSource *source;      /* (with a reference) */
  IMFMediaEventQueue *queue;
  IMFStreamDescriptor *descriptor;
} WaveStream;
struct WaveSource {
  IMFMediaSource IMFMediaSource_iface;
  IMFGetService IMFGetService_iface;
  IMFRateControl IMFRateControl_iface;
  IMFRateSupport IMFRateSupport_iface;
  LONG ref;
  CRITICAL_SECTION cs;      /* everything below */
  BOOL shut_down;
  int state;
  IMFByteStream *bytes;
  DWORD capabilities;      /* of the byte stream */
  WaveInfo info;
  IMFMediaEventQueue *queue;
  IMFPresentationDescriptor *presentation;
  IMFStreamDescriptor *descriptor;
  WaveStream *stream;      /* made by the first Start that selects it (until Shutdown) */
  BOOL selected;      /* by the last Start */
  QWORD position;      /* the offset into the data of the next sample */
  BOOL ended;      /* the end of the stream was told */
  BOOL discontinuity;      /* the next sample is the first after a start or a seek */
  float rate;
  /* The requests made while paused: their tokens (NULL for a request without one), answered by the next Start. */
  IUnknown **pending;
  UINT32 pending_count, pending_capacity;
};

/* The bytes of one sample: a tenth of a second in whole blocks, at least one block. */
static DWORD wave_sample_bytes(const WaveInfo *info) {
  const DWORD block = info->format->nBlockAlign;
  DWORD bytes = info->format->nAvgBytesPerSec / 10;
  bytes -= bytes % block;
  return bytes ? bytes : block;
}

static HRESULT queue_event_value(IMFMediaEventQueue *queue, MediaEventType type, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(queue, type, &GUID_NULL, status, value);
}
static HRESULT queue_event_empty(IMFMediaEventQueue *queue, MediaEventType type) {
  PROPVARIANT empty;
  PropVariantInit(&empty);
  return queue_event_value(queue, type, S_OK, &empty);
}

static void source_drop_pending(WaveSource *me) {
  for (UINT32 i = 0; i < me->pending_count; ++i)
    if (me->pending[i]) IUnknown_Release(me->pending[i]);
  me->pending_count = 0;
}

/* Answers one request: the next sample, or - once, when the data is used up - the end of the stream and of the presentation. An error of the byte stream
 * goes out as MEError on both queues. The token is given to the sample (or let go of). */
static void source_deliver(WaveSource *me, IUnknown *token) {
  WaveStream *stream = me->stream;
  IMFMediaBuffer *buffer = NULL;
  IMFSample *sample = NULL;
  BYTE *data = NULL;
  ULONG got = 0;
  HRESULT hr = S_OK;
  const QWORD left = me->info.data_bytes - me->position;
  DWORD wanted = wave_sample_bytes(&me->info);
  if (wanted > left) wanted = (DWORD)left;
  if (wanted) {
    if (SUCCEEDED(hr = MFCreateMemoryBuffer(wanted, &buffer)) && SUCCEEDED(hr = IMFMediaBuffer_Lock(buffer, &data, NULL, NULL))) {
      if (SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->bytes, me->info.data_offset + me->position))) {
        /* (a stream may give less than was asked for: read until the sample is whole or the stream gives nothing) */
        while (got < wanted) {
          ULONG read = 0;
          if (FAILED(hr = IMFByteStream_Read(me->bytes, data + got, wanted - got, &read)) || !read || read > wanted - got) break;
          got += read;
        }
      }
      IMFMediaBuffer_Unlock(buffer);
    }
    got -= got % me->info.format->nBlockAlign;
    if (got) hr = S_OK;      /* (what was read before an error is still delivered; the error comes back with the next request) */
  }
  if (SUCCEEDED(hr) && got) {
    const LONGLONG time = wave_time_of(&me->info, me->position), end = wave_time_of(&me->info, me->position + got);
    if (SUCCEEDED(hr = IMFMediaBuffer_SetCurrentLength(buffer, got)) && SUCCEEDED(hr = MFCreateSample(&sample)) && SUCCEEDED(hr = IMFSample_AddBuffer(sample, buffer)) &&
        SUCCEEDED(hr = IMFSample_SetSampleTime(sample, time)) && SUCCEEDED(hr = IMFSample_SetSampleDuration(sample, end - time))) {
      if (token) hr = IMFSample_SetUnknown(sample, &MFSampleExtension_Token, token);
      if (SUCCEEDED(hr) && me->discontinuity) hr = IMFSample_SetUINT32(sample, &MFSampleExtension_Discontinuity, 1);
      if (SUCCEEDED(hr)) hr = IMFMediaEventQueue_QueueEventParamUnk(stream->queue, MEMediaSample, &GUID_NULL, S_OK, (IUnknown *)sample);
    }
    if (SUCCEEDED(hr)) {
      me->position += got;
      me->discontinuity = FALSE;
    }
  }
  if (FAILED(hr)) {
    PROPVARIANT empty;
    PropVariantInit(&empty);
    queue_event_value(stream->queue, MEError, hr, &empty);
    queue_event_value(me->queue, MEError, hr, &empty);
  } else if (!me->ended && (!got || me->position >= me->info.data_bytes)) {
    /* (the data is used up, or the stream holds less than it did when it was opened) */
    me->ended = TRUE;
    queue_event_empty(stream->queue, MEEndOfStream);
    queue_event_empty(me->queue, MEEndOfPresentation);
  }
  if (sample) IMFSample_Release(sample);
  if (buffer) IMFMediaBuffer_Release(buffer);
  if (token) IUnknown_Release(token);
}

/* -- IMFMediaStream -- */

static WaveStream *stream_of(IMFMediaStream *iface) { return CONTAINING_RECORD(iface, WaveStream, IMFMediaStream_iface); }
static HRESULT WINAPI wstream_QueryInterface(IMFMediaStream *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFMediaStream) || guid_equal(riid, &IID_IMFMediaEventGenerator) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaStream_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI wstream_AddRef(IMFMediaStream *iface) { return (ULONG)InterlockedIncrement(&stream_of(iface)->ref); }
static ULONG WINAPI wstream_Release(IMFMediaStream *iface) {
  WaveStream *me = stream_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    IMFMediaEventQueue_Shutdown(me->queue);
    IMFMediaEventQueue_Release(me->queue);
    IMFStreamDescriptor_Release(me->descriptor);
    IMFMediaSource_Release(&me->source->IMFMediaSource_iface);
    mf_free(me);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)ref;
}
/* (the event methods answer MF_E_SHUTDOWN by themselves once the queue is shut down) */
static HRESULT WINAPI wstream_GetEvent(IMFMediaStream *iface, DWORD flags, IMFMediaEvent **event) { return IMFMediaEventQueue_GetEvent(stream_of(iface)->queue, flags, event); }
static HRESULT WINAPI wstream_BeginGetEvent(IMFMediaStream *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(stream_of(iface)->queue, callback, state);
}
static HRESULT WINAPI wstream_EndGetEvent(IMFMediaStream *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(stream_of(iface)->queue, result, event);
}
static HRESULT WINAPI wstream_QueueEvent(IMFMediaStream *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(stream_of(iface)->queue, type, extended, status, value);
}
static HRESULT WINAPI wstream_GetMediaSource(IMFMediaStream *iface, IMFMediaSource **source) {
  WaveStream *me = stream_of(iface);
  HRESULT hr = S_OK;
  if (!source) return E_POINTER;
  *source = NULL;
  EnterCriticalSection(&me->source->cs);
  if (me->source->shut_down) hr = MF_E_SHUTDOWN;
  else {
    *source = &me->source->IMFMediaSource_iface;
    IMFMediaSource_AddRef(*source);
  }
  LeaveCriticalSection(&me->source->cs);
  return hr;
}
static HRESULT WINAPI wstream_GetStreamDescriptor(IMFMediaStream *iface, IMFStreamDescriptor **descriptor) {
  WaveStream *me = stream_of(iface);
  HRESULT hr = S_OK;
  if (!descriptor) return E_POINTER;
  *descriptor = NULL;
  EnterCriticalSection(&me->source->cs);
  if (me->source->shut_down) hr = MF_E_SHUTDOWN;
  else {
    *descriptor = me->descriptor;
    IMFStreamDescriptor_AddRef(*descriptor);
  }
  LeaveCriticalSection(&me->source->cs);
  return hr;
}
/* A request is answered at once while the source runs and kept while it is paused; a stopped source takes none, and one whose stream has ended (or is
 * not selected) has nothing to give. */
static HRESULT WINAPI wstream_RequestSample(IMFMediaStream *iface, IUnknown *token) {
  WaveStream *me = stream_of(iface);
  WaveSource *source = me->source;
  HRESULT hr = S_OK;
  EnterCriticalSection(&source->cs);
  if (source->shut_down) hr = MF_E_SHUTDOWN;
  else if (source->state == SOURCE_STOPPED) hr = MF_E_MEDIA_SOURCE_WRONGSTATE;
  else if (!source->selected) hr = MF_E_INVALIDREQUEST;
  else if (source->ended) hr = MF_E_END_OF_STREAM;
  else if (source->state == SOURCE_PAUSED) {
    if (source->pending_count == source->pending_capacity) {
      const UINT32 capacity = source->pending_capacity ? source->pending_capacity * 2 : 8;
      IUnknown **grown = capacity <= 0x100000      /* (more requests than anything asks for while paused: refused) */
                             ? (source->pending ? HeapReAlloc(GetProcessHeap(), 0, source->pending, capacity * sizeof *grown)
                                                : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof *grown))
                             : NULL;
      if (!grown) hr = E_OUTOFMEMORY;
      else {
        source->pending = grown;
        source->pending_capacity = capacity;
      }
    }
    if (SUCCEEDED(hr)) {
      if (token) IUnknown_AddRef(token);
      source->pending[source->pending_count++] = token;
    }
  } else {
    if (token) IUnknown_AddRef(token);
    source_deliver(source, token);
  }
  LeaveCriticalSection(&source->cs);
  return hr;
}
static const IMFMediaStreamVtbl wstream_vtbl = {
  wstream_QueryInterface, wstream_AddRef, wstream_Release, wstream_GetEvent, wstream_BeginGetEvent, wstream_EndGetEvent, wstream_QueueEvent,
  wstream_GetMediaSource, wstream_GetStreamDescriptor, wstream_RequestSample,
};

/* -- IMFMediaSource -- */

static WaveSource *source_of(IMFMediaSource *iface) { return CONTAINING_RECORD(iface, WaveSource, IMFMediaSource_iface); }
static HRESULT WINAPI wsource_QueryInterface(IMFMediaSource *iface, REFIID riid, void **out) {
  WaveSource *me = source_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFMediaSource) || guid_equal(riid, &IID_IMFMediaEventGenerator) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFMediaSource_iface;
  else if (guid_equal(riid, &IID_IMFGetService)) *out = &me->IMFGetService_iface;
  else if (guid_equal(riid, &IID_IMFRateControl)) *out = &me->IMFRateControl_iface;
  else if (guid_equal(riid, &IID_IMFRateSupport)) *out = &me->IMFRateSupport_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI wsource_AddRef(IMFMediaSource *iface) { return (ULONG)InterlockedIncrement(&source_of(iface)->ref); }
static ULONG WINAPI wsource_Release(IMFMediaSource *iface) {
  WaveSource *me = source_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    /* (the stream holds the source: it is gone already, or was never made) */
    source_drop_pending(me);
    mf_free(me->pending);
    if (me->queue) {
      IMFMediaEventQueue_Shutdown(me->queue);
      IMFMediaEventQueue_Release(me->queue);
    }
    if (me->presentation) IMFPresentationDescriptor_Release(me->presentation);
    if (me->descriptor) IMFStreamDescriptor_Release(me->descriptor);
    if (me->bytes) IMFByteStream_Release(me->bytes);
    wave_info_free(&me->info);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI wsource_GetEvent(IMFMediaSource *iface, DWORD flags, IMFMediaEvent **event) { return IMFMediaEventQueue_GetEvent(source_of(iface)->queue, flags, event); }
static HRESULT WINAPI wsource_BeginGetEvent(IMFMediaSource *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(source_of(iface)->queue, callback, state);
}
static HRESULT WINAPI wsource_EndGetEvent(IMFMediaSource *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(source_of(iface)->queue, result, event);
}
static HRESULT WINAPI wsource_QueueEvent(IMFMediaSource *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(source_of(iface)->queue, type, extended, status, value);
}
static HRESULT WINAPI wsource_GetCharacteristics(IMFMediaSource *iface, DWORD *characteristics) {
  WaveSource *me = source_of(iface);
  HRESULT hr = S_OK;
  if (!characteristics) return E_POINTER;
  *characteristics = 0;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else *characteristics = MFMEDIASOURCE_CAN_PAUSE | (me->capabilities & MFBYTESTREAM_IS_SEEKABLE ? MFMEDIASOURCE_CAN_SEEK : 0);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A copy of the source's presentation each time: the caller selects in the copy and gives it to Start. */
static HRESULT WINAPI wsource_CreatePresentationDescriptor(IMFMediaSource *iface, IMFPresentationDescriptor **descriptor) {
  WaveSource *me = source_of(iface);
  HRESULT hr;
  if (!descriptor) return E_POINTER;
  *descriptor = NULL;
  EnterCriticalSection(&me->cs);
  hr = me->shut_down ? MF_E_SHUTDOWN : IMFPresentationDescriptor_Clone(me->presentation, descriptor);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Whether the presentation a caller starts with selects the stream. FALSE in `*valid` for a descriptor that is not this source's. */
static BOOL start_selection(WaveSource *me, IMFPresentationDescriptor *presentation, BOOL *valid) {
  IMFStreamDescriptor *descriptor = NULL;
  DWORD count = 0, id = 1;
  BOOL selected = FALSE;
  *valid = FALSE;
  if (FAILED(IMFPresentationDescriptor_GetStreamDescriptorCount(presentation, &count)) || count != 1) return FALSE;
  if (FAILED(IMFPresentationDescriptor_GetStreamDescriptorByIndex(presentation, 0, &selected, &descriptor)) || !descriptor) return FALSE;
  *valid = SUCCEEDED(IMFStreamDescriptor_GetStreamIdentifier(descriptor, &id)) && id == 0;
  IMFStreamDescriptor_Release(descriptor);
  return selected;
}
/* Starts, restarts or seeks. The position is VT_EMPTY (from the beginning when stopped, from where it is otherwise) or VT_I8 in 100 ns units (the time
 * format GUID_NULL, the only one). A stopped or resumed source tells MESourceStarted / MEStreamStarted, a source that was running or paused and is given a
 * position MESourceSeeked / MEStreamSeeked; before them MENewStream for a stream made now, MEUpdatedStream for one there was. */
static HRESULT WINAPI wsource_Start(IMFMediaSource *iface, IMFPresentationDescriptor *presentation, const GUID *time_format, const PROPVARIANT *position) {
  WaveSource *me = source_of(iface);
  PROPVARIANT value;
  BOOL valid = FALSE;
  HRESULT hr = S_OK;
  if (!presentation || !position) return E_INVALIDARG;
  if (time_format && !guid_equal(time_format, &GUID_NULL)) return MF_E_UNSUPPORTED_TIME_FORMAT;
  if (position->vt != VT_EMPTY && position->vt != VT_I8) return MF_E_UNSUPPORTED_TIME_FORMAT;
  EnterCriticalSection(&me->cs);
  const BOOL selected = start_selection(me, presentation, &valid);
  const BOOL seeking = position->vt == VT_I8, was_stopped = me->state == SOURCE_STOPPED;
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!valid) hr = E_INVALIDARG;
  else if (seeking && (position->hVal.QuadPart < 0 || position->hVal.QuadPart > me->info.duration)) hr = MF_E_INVALIDREQUEST;
  else if (seeking && !was_stopped && !(me->capabilities & MFBYTESTREAM_IS_SEEKABLE)) hr = MF_E_INVALIDREQUEST;
  if (SUCCEEDED(hr) && selected && !me->stream) {
    WaveStream *stream = mf_calloc(sizeof *stream);
    if (!stream) hr = E_OUTOFMEMORY;
    else if (FAILED(hr = MFCreateEventQueue(&stream->queue))) mf_free(stream);
    else {
      stream->IMFMediaStream_iface.lpVtbl = (IMFMediaStreamVtbl *)&wstream_vtbl;
      stream->ref = 1;
      stream->source = me;
      IMFMediaSource_AddRef(iface);
      stream->descriptor = me->descriptor;
      IMFStreamDescriptor_AddRef(stream->descriptor);
      InterlockedIncrement(&g_objects);
      me->stream = stream;
      hr = IMFMediaEventQueue_QueueEventParamUnk(me->queue, MENewStream, &GUID_NULL, S_OK, (IUnknown *)&stream->IMFMediaStream_iface);
    }
  } else if (SUCCEEDED(hr) && selected) {
    hr = IMFMediaEventQueue_QueueEventParamUnk(me->queue, MEUpdatedStream, &GUID_NULL, S_OK, (IUnknown *)&me->stream->IMFMediaStream_iface);
  }
  if (SUCCEEDED(hr)) {
    if (seeking || was_stopped) {
      /* (a new position: what was asked for before it is not owed any more) */
      me->position = seeking ? wave_offset_of(&me->info, position->hVal.QuadPart) : 0;
      me->ended = FALSE;
      me->discontinuity = TRUE;
      source_drop_pending(me);
    }
    me->selected = selected;
    if (!selected) source_drop_pending(me);
    const int before = me->state;
    me->state = SOURCE_STARTED;
    const MediaEventType source_event = seeking && !was_stopped ? MESourceSeeked : MESourceStarted;
    const MediaEventType stream_event = seeking && !was_stopped ? MEStreamSeeked : MEStreamStarted;
    PropVariantInit(&value);
    if (seeking) {
      value.vt = VT_I8;
      value.hVal.QuadPart = position->hVal.QuadPart;
    }
    /* (resumed from where it was: the event says where that is) */
    IMFMediaEvent *event = NULL;
    if (SUCCEEDED(hr = MFCreateMediaEvent(source_event, &GUID_NULL, S_OK, &value, &event))) {
      if (!seeking && before != SOURCE_STOPPED) IMFMediaEvent_SetUINT64(event, &MF_EVENT_SOURCE_ACTUAL_START, (UINT64)wave_time_of(&me->info, me->position));
      hr = IMFMediaEventQueue_QueueEvent(me->queue, event);
      IMFMediaEvent_Release(event);
    }
    if (SUCCEEDED(hr) && selected) hr = queue_event_value(me->stream->queue, stream_event, S_OK, &value);
    /* The requests kept while it was paused. */
    if (selected) {
      const UINT32 count = me->pending_count;
      me->pending_count = 0;
      for (UINT32 i = 0; i < count; ++i) {
        if (!me->ended) source_deliver(me, me->pending[i]);
        else if (me->pending[i]) IUnknown_Release(me->pending[i]);
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI wsource_Stop(IMFMediaSource *iface) {
  WaveSource *me = source_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    me->state = SOURCE_STOPPED;
    me->position = 0;
    me->ended = FALSE;
    source_drop_pending(me);
    hr = queue_event_empty(me->queue, MESourceStopped);
    if (SUCCEEDED(hr) && me->stream && me->selected) hr = queue_event_empty(me->stream->queue, MEStreamStopped);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Only a running source can be paused. */
static HRESULT WINAPI wsource_Pause(IMFMediaSource *iface) {
  WaveSource *me = source_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->state != SOURCE_STARTED) hr = MF_E_INVALID_STATE_TRANSITION;
  else {
    me->state = SOURCE_PAUSED;
    hr = queue_event_empty(me->queue, MESourcePaused);
    if (SUCCEEDED(hr) && me->stream && me->selected) hr = queue_event_empty(me->stream->queue, MEStreamPaused);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* After Shutdown every method but the reference counting answers MF_E_SHUTDOWN, and so do the event queues. The byte stream is let go of, not closed: it is
 * the caller's (or the resolver's, which gave its only reference to the source). */
static HRESULT WINAPI wsource_Shutdown(IMFMediaSource *iface) {
  WaveSource *me = source_of(iface);
  WaveStream *stream = NULL;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    me->shut_down = TRUE;
    me->state = SOURCE_STOPPED;
    source_drop_pending(me);
    IMFMediaEventQueue_Shutdown(me->queue);
    if (me->stream) IMFMediaEventQueue_Shutdown(me->stream->queue);
    stream = me->stream;
    me->stream = NULL;
    if (me->bytes) IMFByteStream_Release(me->bytes);
    me->bytes = NULL;
  }
  LeaveCriticalSection(&me->cs);
  if (stream) IMFMediaStream_Release(&stream->IMFMediaStream_iface);
  return hr;
}
static const IMFMediaSourceVtbl wsource_vtbl = {
  wsource_QueryInterface, wsource_AddRef, wsource_Release, wsource_GetEvent, wsource_BeginGetEvent, wsource_EndGetEvent, wsource_QueueEvent,
  wsource_GetCharacteristics, wsource_CreatePresentationDescriptor, wsource_Start, wsource_Stop, wsource_Pause, wsource_Shutdown,
};

/* -- IMFGetService: the rate control service -- */

static WaveSource *source_of_service(IMFGetService *iface) { return CONTAINING_RECORD(iface, WaveSource, IMFGetService_iface); }
static HRESULT WINAPI wservice_QueryInterface(IMFGetService *iface, REFIID riid, void **out) {
  return wsource_QueryInterface(&source_of_service(iface)->IMFMediaSource_iface, riid, out);
}
static ULONG WINAPI wservice_AddRef(IMFGetService *iface) { return wsource_AddRef(&source_of_service(iface)->IMFMediaSource_iface); }
static ULONG WINAPI wservice_Release(IMFGetService *iface) { return wsource_Release(&source_of_service(iface)->IMFMediaSource_iface); }
static HRESULT WINAPI wservice_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  WaveSource *me = source_of_service(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!service || !riid) return E_INVALIDARG;
  if (!guid_equal(service, &MF_RATE_CONTROL_SERVICE)) return MF_E_UNSUPPORTED_SERVICE;
  if (!guid_equal(riid, &IID_IMFRateControl) && !guid_equal(riid, &IID_IMFRateSupport)) return E_NOINTERFACE;
  return wsource_QueryInterface(&me->IMFMediaSource_iface, riid, out);
}
static const IMFGetServiceVtbl wservice_vtbl = {wservice_QueryInterface, wservice_AddRef, wservice_Release, wservice_GetService};

/* The rates: any rate forwards, zero (scrubbing) included; no thinning (every sample of audio is needed) and no playing backwards. */
static HRESULT rate_check(BOOL thin, float rate) {
  if (thin) return MF_E_THINNING_UNSUPPORTED;
  if (rate < 0.0f) return MF_E_REVERSE_UNSUPPORTED;
  return S_OK;
}
#define WAVE_FASTEST_RATE 1.0e6f

static WaveSource *source_of_rate(IMFRateControl *iface) { return CONTAINING_RECORD(iface, WaveSource, IMFRateControl_iface); }
static HRESULT WINAPI wrate_QueryInterface(IMFRateControl *iface, REFIID riid, void **out) {
  return wsource_QueryInterface(&source_of_rate(iface)->IMFMediaSource_iface, riid, out);
}
static ULONG WINAPI wrate_AddRef(IMFRateControl *iface) { return wsource_AddRef(&source_of_rate(iface)->IMFMediaSource_iface); }
static ULONG WINAPI wrate_Release(IMFRateControl *iface) { return wsource_Release(&source_of_rate(iface)->IMFMediaSource_iface); }
static HRESULT WINAPI wrate_SetRate(IMFRateControl *iface, BOOL thin, float rate) {
  WaveSource *me = source_of_rate(iface);
  HRESULT hr = rate_check(thin, rate);
  if (FAILED(hr)) return hr;
  if (rate > WAVE_FASTEST_RATE) return MF_E_UNSUPPORTED_RATE;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    PROPVARIANT value;
    PropVariantInit(&value);
    value.vt = VT_R4;
    value.fltVal = rate;
    me->rate = rate;
    hr = queue_event_value(me->queue, MESourceRateChanged, S_OK, &value);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI wrate_GetRate(IMFRateControl *iface, BOOL *thin, float *rate) {
  WaveSource *me = source_of_rate(iface);
  HRESULT hr = S_OK;
  if (!rate) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    if (thin) *thin = FALSE;
    *rate = me->rate;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFRateControlVtbl wrate_vtbl = {wrate_QueryInterface, wrate_AddRef, wrate_Release, wrate_SetRate, wrate_GetRate};

static WaveSource *source_of_support(IMFRateSupport *iface) { return CONTAINING_RECORD(iface, WaveSource, IMFRateSupport_iface); }
static HRESULT WINAPI wsupport_QueryInterface(IMFRateSupport *iface, REFIID riid, void **out) {
  return wsource_QueryInterface(&source_of_support(iface)->IMFMediaSource_iface, riid, out);
}
static ULONG WINAPI wsupport_AddRef(IMFRateSupport *iface) { return wsource_AddRef(&source_of_support(iface)->IMFMediaSource_iface); }
static ULONG WINAPI wsupport_Release(IMFRateSupport *iface) { return wsource_Release(&source_of_support(iface)->IMFMediaSource_iface); }
static HRESULT WINAPI wsupport_GetSlowestRate(IMFRateSupport *iface, MFRATE_DIRECTION direction, BOOL thin, float *rate) {
  if (!rate) return E_POINTER;
  *rate = 0.0f;
  if (thin) return MF_E_THINNING_UNSUPPORTED;
  return direction == MFRATE_REVERSE ? MF_E_REVERSE_UNSUPPORTED : S_OK;
}
static HRESULT WINAPI wsupport_GetFastestRate(IMFRateSupport *iface, MFRATE_DIRECTION direction, BOOL thin, float *rate) {
  if (!rate) return E_POINTER;
  *rate = 0.0f;
  if (thin) return MF_E_THINNING_UNSUPPORTED;
  if (direction == MFRATE_REVERSE) return MF_E_REVERSE_UNSUPPORTED;
  *rate = WAVE_FASTEST_RATE;
  return S_OK;
}
/* (the nearest supported rate of one that is not: the fastest for one too fast, zero for one backwards) */
static HRESULT WINAPI wsupport_IsRateSupported(IMFRateSupport *iface, BOOL thin, float rate, float *nearest) {
  HRESULT hr = rate_check(thin, rate);
  if (SUCCEEDED(hr) && rate > WAVE_FASTEST_RATE) hr = MF_E_UNSUPPORTED_RATE;
  if (nearest) *nearest = rate < 0.0f ? 0.0f : rate > WAVE_FASTEST_RATE ? WAVE_FASTEST_RATE : rate;
  return hr;
}
static const IMFRateSupportVtbl wsupport_vtbl = {
  wsupport_QueryInterface, wsupport_AddRef, wsupport_Release, wsupport_GetSlowestRate, wsupport_GetFastestRate, wsupport_IsRateSupported,
};

/* The media source of a RIFF/WAVE byte stream (which must say how long it is and be readable). */
static HRESULT wave_source_create(IMFByteStream *bytes, IMFMediaSource **source) {
  IMFMediaTypeHandler *handler = NULL;
  IMFMediaType *type = NULL;
  DWORD capabilities = 0;
  HRESULT hr;
  *source = NULL;
  if (FAILED(hr = IMFByteStream_GetCapabilities(bytes, &capabilities))) return hr;
  if (!(capabilities & MFBYTESTREAM_IS_READABLE)) return E_ACCESSDENIED;
  if (!(capabilities & MFBYTESTREAM_IS_SEEKABLE)) return MF_E_BYTESTREAM_NOT_SEEKABLE;      /* (the chunks are found by their offsets) */
  WaveSource *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFMediaSource_iface.lpVtbl = (IMFMediaSourceVtbl *)&wsource_vtbl;
  me->IMFGetService_iface.lpVtbl = (IMFGetServiceVtbl *)&wservice_vtbl;
  me->IMFRateControl_iface.lpVtbl = (IMFRateControlVtbl *)&wrate_vtbl;
  me->IMFRateSupport_iface.lpVtbl = (IMFRateSupportVtbl *)&wsupport_vtbl;
  me->ref = 1;
  me->rate = 1.0f;
  me->capabilities = capabilities;
  InitializeCriticalSection(&me->cs);
  InterlockedIncrement(&g_objects);
  me->bytes = bytes;
  IMFByteStream_AddRef(bytes);
  if (SUCCEEDED(hr = wave_parse(bytes, &me->info)) && SUCCEEDED(hr = MFCreateMediaType(&type))) {
    /* (a format the platform cannot describe is a file this source cannot play) */
    if (FAILED(MFInitMediaTypeFromWaveFormatEx(type, me->info.format, me->info.format_bytes))) hr = MF_E_INVALID_FILE_FORMAT;
  }
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateStreamDescriptor(0, 1, &type, &me->descriptor)) &&
      SUCCEEDED(hr = IMFStreamDescriptor_GetMediaTypeHandler(me->descriptor, &handler))) {
    hr = IMFMediaTypeHandler_SetCurrentMediaType(handler, type);
    IMFMediaTypeHandler_Release(handler);
  }
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreatePresentationDescriptor(1, &me->descriptor, &me->presentation)) &&
      SUCCEEDED(hr = IMFPresentationDescriptor_SelectStream(me->presentation, 0)) &&
      SUCCEEDED(hr = IMFPresentationDescriptor_SetUINT64(me->presentation, &MF_PD_DURATION, (UINT64)me->info.duration)) &&
      SUCCEEDED(hr = IMFPresentationDescriptor_SetUINT64(me->presentation, &kPdTotalFileSize, me->info.file_bytes))) {
    const UINT64 bits = (UINT64)me->info.format->nAvgBytesPerSec * 8;
    hr = IMFPresentationDescriptor_SetUINT32(me->presentation, &kPdAudioEncodingBitrate, bits > 0xffffffffu ? 0xffffffffu : (UINT32)bits);
  }
  if (SUCCEEDED(hr)) hr = MFCreateEventQueue(&me->queue);
  if (type) IMFMediaType_Release(type);
  if (FAILED(hr)) {
    wsource_Release(&me->IMFMediaSource_iface);
    return hr;
  }
  *source = &me->IMFMediaSource_iface;
  return S_OK;
}

/* ---- The byte stream handler ----
 * The stream is read when the creation begins (a header and the names of a few chunks); the caller's callback is then invoked through the platform, and
 * EndCreateObject hands the source over. What a creation made is kept by the object of its result. */

typedef struct WaveCreation {
  IUnknown IUnknown_iface;      /* the object of the result, and the cancellation cookie */
  LONG ref;
  IMFMediaSource *source;      /* (NULL when the stream was not a WAVE; the result's status says why) */
  LONG cancelled;
} WaveCreation;
static HRESULT WINAPI creation_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI creation_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, WaveCreation, IUnknown_iface)->ref); }
static ULONG WINAPI creation_Release(IUnknown *iface) {
  WaveCreation *me = CONTAINING_RECORD(iface, WaveCreation, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    /* (a source nobody took: it must not keep the byte stream) */
    if (me->source) {
      IMFMediaSource_Shutdown(me->source);
      IMFMediaSource_Release(me->source);
    }
    mf_free(me);
  }
  return (ULONG)ref;
}
static const IUnknownVtbl creation_vtbl = {creation_QueryInterface, creation_AddRef, creation_Release};

typedef struct WaveHandler {
  IMFByteStreamHandler IMFByteStreamHandler_iface;
  LONG ref;
} WaveHandler;
static HRESULT WINAPI whandler_QueryInterface(IMFByteStreamHandler *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFByteStreamHandler) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI whandler_AddRef(IMFByteStreamHandler *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, WaveHandler, IMFByteStreamHandler_iface)->ref); }
static ULONG WINAPI whandler_Release(IMFByteStreamHandler *iface) {
  WaveHandler *me = CONTAINING_RECORD(iface, WaveHandler, IMFByteStreamHandler_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    mf_free(me);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)ref;
}
/* A media source is all this handler makes (MF_RESOLUTION_MEDIASOURCE must be asked for). */
static HRESULT WINAPI whandler_BeginCreateObject(IMFByteStreamHandler *iface, IMFByteStream *stream, LPCWSTR url, DWORD flags, IPropertyStore *props, IUnknown **cancel,
                                                 IMFAsyncCallback *callback, IUnknown *state) {
  IMFAsyncResult *result = NULL;
  HRESULT hr;
  if (cancel) *cancel = NULL;
  if (!stream || !callback) return E_INVALIDARG;
  if (!(flags & MF_RESOLUTION_MEDIASOURCE)) return E_INVALIDARG;
  WaveCreation *creation = mf_calloc(sizeof *creation);
  if (!creation) return E_OUTOFMEMORY;
  creation->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&creation_vtbl;
  creation->ref = 1;
  const HRESULT made = wave_source_create(stream, &creation->source);
  if (SUCCEEDED(hr = MFCreateAsyncResult(&creation->IUnknown_iface, callback, state, &result))) {
    IMFAsyncResult_SetStatus(result, made);
    if (SUCCEEDED(hr = MFInvokeCallback(result)) && cancel) {
      *cancel = &creation->IUnknown_iface;
      IUnknown_AddRef(*cancel);
    }
    IMFAsyncResult_Release(result);
  }
  creation_Release(&creation->IUnknown_iface);
  return hr;
}
static HRESULT WINAPI whandler_EndCreateObject(IMFByteStreamHandler *iface, IMFAsyncResult *result, MF_OBJECT_TYPE *type, IUnknown **object) {
  IUnknown *unknown = NULL;
  HRESULT hr;
  if (object) *object = NULL;
  if (type) *type = MF_OBJECT_INVALID;
  if (!result || !type || !object) return E_POINTER;
  if (FAILED(IMFAsyncResult_GetObject(result, &unknown)) || !unknown) return E_INVALIDARG;
  if (unknown->lpVtbl != &creation_vtbl) hr = E_INVALIDARG;
  else {
    WaveCreation *creation = CONTAINING_RECORD(unknown, WaveCreation, IUnknown_iface);
    if (creation->cancelled) hr = MF_E_OPERATION_CANCELLED;
    else if (SUCCEEDED(hr = IMFAsyncResult_GetStatus(result))) {
      /* (handed over once: the source is the caller's from here on) */
      IMFMediaSource *source = InterlockedExchangePointer((void **)&creation->source, NULL);
      if (!source) hr = E_UNEXPECTED;
      else {
        *type = MF_OBJECT_MEDIASOURCE;
        *object = (IUnknown *)source;
      }
    }
  }
  IUnknown_Release(unknown);
  return hr;
}
/* The creation has finished by the time its cookie is handed out: cancelling keeps the source from being handed over. */
static HRESULT WINAPI whandler_CancelObjectCreation(IMFByteStreamHandler *iface, IUnknown *cancel) {
  if (!cancel) return E_POINTER;
  if (cancel->lpVtbl != &creation_vtbl) return E_INVALIDARG;
  InterlockedExchange(&CONTAINING_RECORD(cancel, WaveCreation, IUnknown_iface)->cancelled, 1);
  return S_OK;
}
/* "RIFF", the size and "WAVE" say whether a stream is this handler's. */
static HRESULT WINAPI whandler_GetMaxNumberOfBytesRequiredForResolution(IMFByteStreamHandler *iface, QWORD *bytes) {
  if (!bytes) return E_POINTER;
  *bytes = 12;
  return S_OK;
}
static const IMFByteStreamHandlerVtbl whandler_vtbl = {
  whandler_QueryInterface, whandler_AddRef, whandler_Release, whandler_BeginCreateObject, whandler_EndCreateObject, whandler_CancelObjectCreation,
  whandler_GetMaxNumberOfBytesRequiredForResolution,
};
static IMFByteStreamHandler *wave_handler_new(void) {
  WaveHandler *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  me->IMFByteStreamHandler_iface.lpVtbl = &whandler_vtbl;
  me->ref = 1;
  InterlockedIncrement(&g_objects);
  return &me->IMFByteStreamHandler_iface;
}
