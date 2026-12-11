/* mfsrcsnk.dll: the WAVE media sink (MFCreateWAVEMediaSink). Included by mfsrcsnk.c.
 *
 * An archive sink over a byte stream that can be written and positioned. It has one stream sink, of the audio format the sink was made for, and no
 * streams can be added or removed. The header - "RIFF" <size> "WAVE", "fmt " with the format (the 16 bytes of a PCMWAVEFORMAT for PCM, the WAVEFORMATEX
 * with its extra bytes for anything else), "fact" with the number of frames for a format that is not PCM, "data" <size> - is written when the sink is made,
 * at the position the byte stream then has; the bytes of every sample follow it as they come, and the sizes are written when the sink is finalized
 * (IMFFinalizableMediaSink) or, if it never was, when it is shut down. A RIFF file holds at most 4 GiB: a sample that would pass that is refused.
 *
 * The sink is rateless: it asks for a sample when the clock starts and again after each one it has written. The states and what each allows are those of
 * the Windows SDK's WAVE sink sample: samples only while the clock runs or is paused, markers from the first media type on, nothing after the end.
 * The media sink and its stream sink are one object with one reference count. */

enum { SINK_READY, SINK_STARTED, SINK_PAUSED, SINK_STOPPED, SINK_FINALIZED };

typedef struct WaveSink {
  IMFFinalizableMediaSink IMFFinalizableMediaSink_iface;
  IMFClockStateSink IMFClockStateSink_iface;
  IMFStreamSink IMFStreamSink_iface;
  IMFMediaTypeHandler IMFMediaTypeHandler_iface;
  LONG ref;
  CRITICAL_SECTION cs;      /* everything below */
  BOOL shut_down;
  int state;
  IMFByteStream *target;
  IMFMediaType *type;
  IMFPresentationClock *clock;
  IMFMediaEventQueue *queue;      /* the stream sink's events */
  WAVEFORMATEX *format;      /* (the task allocator's) */
  QWORD base;      /* where the file begins in the byte stream */
  DWORD header_bytes, fact_offset, data_size_offset;      /* (offsets from `base`; no "fact" chunk: 0) */
  QWORD data_bytes;
  LONGLONG duration;      /* of the samples written, for the frames of a format that is not linear */
  HRESULT write_status;      /* the first failure of the byte stream */
} WaveSink;

#define WAVE_SINK_STREAM_ID 0
/* The largest "data" a header can describe: the RIFF size (everything after its own eight bytes, the pad byte included) is 32 bits. */
static QWORD wsink_data_limit(const WaveSink *me) { return 0xffffffffull - (me->header_bytes - 8) - 1; }

static HRESULT wsink_write_header(WaveSink *me, UINT32 format_bytes) {
  BYTE header[12 + 8 + 12 + 8];
  const BOOL pcm = me->format->wFormatTag == WAVE_FORMAT_PCM;
  const DWORD fmt_bytes = pcm ? (DWORD)sizeof(PCMWAVEFORMAT) : format_bytes;
  static const BYTE pad = 0;
  DWORD offset = 12 + 8 + fmt_bytes + (fmt_bytes & 1), used = 0;
  HRESULT hr;
  memcpy(header, "RIFF\0\0\0\0WAVEfmt ", 16);
  write_le32(header + 16, fmt_bytes);
  if (FAILED(hr = stream_write_all(me->target, header, 20)) || FAILED(hr = stream_write_all(me->target, me->format, fmt_bytes))) return hr;
  if ((fmt_bytes & 1) && FAILED(hr = stream_write_all(me->target, &pad, 1))) return hr;
  if (!pcm) {
    memcpy(header, "fact\4\0\0\0\0\0\0\0", 12);
    me->fact_offset = offset + 8;
    offset += 12;
    used = 12;
  }
  memcpy(header + used, "data\0\0\0\0", 8);
  me->data_size_offset = offset + 4;
  me->header_bytes = offset + 8;
  return stream_write_all(me->target, header, used + 8);
}
/* Completes the file: the pad byte of an odd "data", then the sizes. The byte stream is left at the end of the file, and flushed. */
static HRESULT wsink_finish_file(WaveSink *me) {
  BYTE number[4];
  static const BYTE pad = 0;
  HRESULT hr = me->write_status;
  const QWORD end = me->base + me->header_bytes + me->data_bytes;
  if (SUCCEEDED(hr) && (me->data_bytes & 1)) {
    if (SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->target, end))) hr = stream_write_all(me->target, &pad, 1);
  }
  write_le32(number, (DWORD)(me->header_bytes - 8 + me->data_bytes + (me->data_bytes & 1)));
  if (SUCCEEDED(hr) && SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->target, me->base + 4))) hr = stream_write_all(me->target, number, 4);
  if (SUCCEEDED(hr) && me->fact_offset) {
    /* (the frames: counted for a format of fixed frames, else what the samples said they last) */
    const QWORD frames = format_is_linear(me->format) ? me->data_bytes / me->format->nBlockAlign
                                                      : (QWORD)MFllMulDiv(me->duration, me->format->nSamplesPerSec, 10000000, 0);
    write_le32(number, frames > 0xffffffffull ? 0xffffffffu : (DWORD)frames);
    if (SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->target, me->base + me->fact_offset))) hr = stream_write_all(me->target, number, 4);
  }
  write_le32(number, (DWORD)me->data_bytes);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->target, me->base + me->data_size_offset))) hr = stream_write_all(me->target, number, 4);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = IMFByteStream_SetCurrentPosition(me->target, end + (me->data_bytes & 1)))) hr = IMFByteStream_Flush(me->target);
  return hr;
}
static HRESULT wsink_queue(WaveSink *me, MediaEventType type, HRESULT status, const PROPVARIANT *value) {
  PROPVARIANT empty;
  PropVariantInit(&empty);
  return IMFMediaEventQueue_QueueEventParamVar(me->queue, type, &GUID_NULL, status, value ? value : &empty);
}

/* -- IMFFinalizableMediaSink (IMFMediaSink) -- */

static WaveSink *wsink_of(IMFFinalizableMediaSink *iface) { return CONTAINING_RECORD(iface, WaveSink, IMFFinalizableMediaSink_iface); }
static HRESULT WINAPI wsink_QueryInterface(IMFFinalizableMediaSink *iface, REFIID riid, void **out) {
  WaveSink *me = wsink_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFFinalizableMediaSink) || guid_equal(riid, &IID_IMFMediaSink) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFFinalizableMediaSink_iface;
  else if (guid_equal(riid, &IID_IMFClockStateSink)) *out = &me->IMFClockStateSink_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI wsink_AddRef(IMFFinalizableMediaSink *iface) { return (ULONG)InterlockedIncrement(&wsink_of(iface)->ref); }
static ULONG WINAPI wsink_Release(IMFFinalizableMediaSink *iface) {
  WaveSink *me = wsink_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    /* (let go of without Finalize or Shutdown: the file is completed all the same) */
    if (me->target && me->header_bytes && me->state != SINK_FINALIZED) wsink_finish_file(me);
    if (me->queue) {
      IMFMediaEventQueue_Shutdown(me->queue);
      IMFMediaEventQueue_Release(me->queue);
    }
    if (me->clock) IMFPresentationClock_Release(me->clock);
    if (me->type) IMFMediaType_Release(me->type);
    if (me->target) IMFByteStream_Release(me->target);
    CoTaskMemFree(me->format);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI wsink_GetCharacteristics(IMFFinalizableMediaSink *iface, DWORD *characteristics) {
  WaveSink *me = wsink_of(iface);
  if (!characteristics) return E_POINTER;
  *characteristics = 0;
  if (me->shut_down) return MF_E_SHUTDOWN;
  *characteristics = MEDIASINK_FIXED_STREAMS | MEDIASINK_RATELESS;
  return S_OK;
}
static HRESULT WINAPI wsink_AddStreamSink(IMFFinalizableMediaSink *iface, DWORD id, IMFMediaType *type, IMFStreamSink **stream) {
  if (stream) *stream = NULL;
  return wsink_of(iface)->shut_down ? MF_E_SHUTDOWN : MF_E_STREAMSINKS_FIXED;
}
static HRESULT WINAPI wsink_RemoveStreamSink(IMFFinalizableMediaSink *iface, DWORD id) { return wsink_of(iface)->shut_down ? MF_E_SHUTDOWN : MF_E_STREAMSINKS_FIXED; }
static HRESULT WINAPI wsink_GetStreamSinkCount(IMFFinalizableMediaSink *iface, DWORD *count) {
  if (!count) return E_POINTER;
  *count = 0;
  if (wsink_of(iface)->shut_down) return MF_E_SHUTDOWN;
  *count = 1;
  return S_OK;
}
static HRESULT WINAPI wsink_GetStreamSinkByIndex(IMFFinalizableMediaSink *iface, DWORD index, IMFStreamSink **stream) {
  WaveSink *me = wsink_of(iface);
  if (!stream) return E_POINTER;
  *stream = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (index != 0) return MF_E_INVALIDINDEX;
  *stream = &me->IMFStreamSink_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static HRESULT WINAPI wsink_GetStreamSinkById(IMFFinalizableMediaSink *iface, DWORD id, IMFStreamSink **stream) {
  WaveSink *me = wsink_of(iface);
  if (!stream) return E_POINTER;
  *stream = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (id != WAVE_SINK_STREAM_ID) return MF_E_INVALIDSTREAMNUMBER;
  *stream = &me->IMFStreamSink_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
/* The sink follows the clock it is given (IMFClockStateSink); NULL takes it off the clock it had. */
static HRESULT WINAPI wsink_SetPresentationClock(IMFFinalizableMediaSink *iface, IMFPresentationClock *clock) {
  WaveSink *me = wsink_of(iface);
  IMFPresentationClock *old = NULL;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (clock != me->clock) {
    if (clock && SUCCEEDED(hr = IMFPresentationClock_AddClockStateSink(clock, &me->IMFClockStateSink_iface))) IMFPresentationClock_AddRef(clock);
    if (SUCCEEDED(hr)) {
      old = me->clock;
      me->clock = clock;
    }
  }
  LeaveCriticalSection(&me->cs);
  if (old) {
    IMFPresentationClock_RemoveClockStateSink(old, &me->IMFClockStateSink_iface);
    IMFPresentationClock_Release(old);
  }
  return hr;
}
static HRESULT WINAPI wsink_GetPresentationClock(IMFFinalizableMediaSink *iface, IMFPresentationClock **clock) {
  WaveSink *me = wsink_of(iface);
  HRESULT hr = S_OK;
  if (!clock) return E_POINTER;
  *clock = NULL;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!me->clock) hr = MF_E_NO_CLOCK;
  else {
    *clock = me->clock;
    IMFPresentationClock_AddRef(*clock);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A sink that was not finalized completes its file here, so that what was written can be read. */
static HRESULT WINAPI wsink_Shutdown(IMFFinalizableMediaSink *iface) {
  WaveSink *me = wsink_of(iface);
  IMFPresentationClock *clock = NULL;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    if (me->state != SINK_FINALIZED) wsink_finish_file(me);
    me->state = SINK_FINALIZED;
    me->shut_down = TRUE;
    IMFMediaEventQueue_Shutdown(me->queue);
    clock = me->clock;
    me->clock = NULL;
    IMFByteStream_Release(me->target);
    me->target = NULL;
  }
  LeaveCriticalSection(&me->cs);
  if (clock) {
    IMFPresentationClock_RemoveClockStateSink(clock, &me->IMFClockStateSink_iface);
    IMFPresentationClock_Release(clock);
  }
  return hr;
}
/* The file is completed by the call; the callback is invoked through the platform with the result, whose status EndFinalize returns. */
static HRESULT WINAPI wsink_BeginFinalize(IMFFinalizableMediaSink *iface, IMFAsyncCallback *callback, IUnknown *state) {
  WaveSink *me = wsink_of(iface);
  IMFAsyncResult *result = NULL;
  HRESULT hr = S_OK, finished = S_OK;
  if (!callback) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->state == SINK_FINALIZED) hr = MF_E_INVALIDREQUEST;
  else {
    finished = wsink_finish_file(me);
    me->state = SINK_FINALIZED;
  }
  LeaveCriticalSection(&me->cs);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateAsyncResult(NULL, callback, state, &result))) {
    IMFAsyncResult_SetStatus(result, finished);
    hr = MFInvokeCallback(result);
    IMFAsyncResult_Release(result);
  }
  return hr;
}
static HRESULT WINAPI wsink_EndFinalize(IMFFinalizableMediaSink *iface, IMFAsyncResult *result) {
  if (!result) return E_POINTER;
  return IMFAsyncResult_GetStatus(result);
}
static const IMFFinalizableMediaSinkVtbl wsink_vtbl = {
  wsink_QueryInterface, wsink_AddRef, wsink_Release, wsink_GetCharacteristics, wsink_AddStreamSink, wsink_RemoveStreamSink, wsink_GetStreamSinkCount,
  wsink_GetStreamSinkByIndex, wsink_GetStreamSinkById, wsink_SetPresentationClock, wsink_GetPresentationClock, wsink_Shutdown, wsink_BeginFinalize,
  wsink_EndFinalize,
};

/* -- IMFClockStateSink: the clock tells the sink to start, stop and pause -- */

static WaveSink *wsink_of_clock(IMFClockStateSink *iface) { return CONTAINING_RECORD(iface, WaveSink, IMFClockStateSink_iface); }
static HRESULT WINAPI wclock_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) {
  return wsink_QueryInterface(&wsink_of_clock(iface)->IMFFinalizableMediaSink_iface, riid, out);
}
static ULONG WINAPI wclock_AddRef(IMFClockStateSink *iface) { return wsink_AddRef(&wsink_of_clock(iface)->IMFFinalizableMediaSink_iface); }
static ULONG WINAPI wclock_Release(IMFClockStateSink *iface) { return wsink_Release(&wsink_of_clock(iface)->IMFFinalizableMediaSink_iface); }
/* A change of state the stream sink tells with an event; a started sink asks for its first sample. */
static HRESULT wsink_change_state(WaveSink *me, int state, MediaEventType event, BOOL request) {
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->state == SINK_FINALIZED) hr = MF_E_INVALIDREQUEST;
  else if (state == SINK_PAUSED && me->state != SINK_STARTED && me->state != SINK_PAUSED) hr = MF_E_INVALID_STATE_TRANSITION;
  else {
    me->state = state;
    hr = wsink_queue(me, event, S_OK, NULL);
    if (SUCCEEDED(hr) && request) hr = wsink_queue(me, MEStreamSinkRequestSample, S_OK, NULL);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI wclock_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG offset) {
  return wsink_change_state(wsink_of_clock(iface), SINK_STARTED, MEStreamSinkStarted, TRUE);
}
static HRESULT WINAPI wclock_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) {
  return wsink_change_state(wsink_of_clock(iface), SINK_STOPPED, MEStreamSinkStopped, FALSE);
}
static HRESULT WINAPI wclock_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) {
  return wsink_change_state(wsink_of_clock(iface), SINK_PAUSED, MEStreamSinkPaused, FALSE);
}
static HRESULT WINAPI wclock_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) {
  return wsink_change_state(wsink_of_clock(iface), SINK_STARTED, MEStreamSinkStarted, TRUE);
}
/* (a rateless sink writes as fast as it is given: the rate changes nothing but is acknowledged) */
static HRESULT WINAPI wclock_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) {
  WaveSink *me = wsink_of_clock(iface);
  PROPVARIANT value;
  HRESULT hr;
  PropVariantInit(&value);
  value.vt = VT_R4;
  value.fltVal = rate;
  EnterCriticalSection(&me->cs);
  hr = me->shut_down ? MF_E_SHUTDOWN : wsink_queue(me, MEStreamSinkRateChanged, S_OK, &value);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFClockStateSinkVtbl wclock_vtbl = {
  wclock_QueryInterface, wclock_AddRef, wclock_Release, wclock_OnClockStart, wclock_OnClockStop, wclock_OnClockPause, wclock_OnClockRestart, wclock_OnClockSetRate,
};

/* -- IMFStreamSink (IMFMediaEventGenerator) -- */

static WaveSink *wsink_of_stream(IMFStreamSink *iface) { return CONTAINING_RECORD(iface, WaveSink, IMFStreamSink_iface); }
static HRESULT WINAPI wsstream_QueryInterface(IMFStreamSink *iface, REFIID riid, void **out) {
  WaveSink *me = wsink_of_stream(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFStreamSink) || guid_equal(riid, &IID_IMFMediaEventGenerator) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFStreamSink_iface;
  else if (guid_equal(riid, &IID_IMFMediaTypeHandler)) *out = &me->IMFMediaTypeHandler_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI wsstream_AddRef(IMFStreamSink *iface) { return wsink_AddRef(&wsink_of_stream(iface)->IMFFinalizableMediaSink_iface); }
static ULONG WINAPI wsstream_Release(IMFStreamSink *iface) { return wsink_Release(&wsink_of_stream(iface)->IMFFinalizableMediaSink_iface); }
static HRESULT WINAPI wsstream_GetEvent(IMFStreamSink *iface, DWORD flags, IMFMediaEvent **event) {
  return IMFMediaEventQueue_GetEvent(wsink_of_stream(iface)->queue, flags, event);
}
static HRESULT WINAPI wsstream_BeginGetEvent(IMFStreamSink *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(wsink_of_stream(iface)->queue, callback, state);
}
static HRESULT WINAPI wsstream_EndGetEvent(IMFStreamSink *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(wsink_of_stream(iface)->queue, result, event);
}
static HRESULT WINAPI wsstream_QueueEvent(IMFStreamSink *iface, MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(wsink_of_stream(iface)->queue, type, extended, status, value);
}
static HRESULT WINAPI wsstream_GetMediaSink(IMFStreamSink *iface, IMFMediaSink **sink) {
  WaveSink *me = wsink_of_stream(iface);
  if (!sink) return E_POINTER;
  *sink = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  *sink = (IMFMediaSink *)&me->IMFFinalizableMediaSink_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static HRESULT WINAPI wsstream_GetIdentifier(IMFStreamSink *iface, DWORD *id) {
  if (!id) return E_POINTER;
  *id = WAVE_SINK_STREAM_ID;
  return wsink_of_stream(iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static HRESULT WINAPI wsstream_GetMediaTypeHandler(IMFStreamSink *iface, IMFMediaTypeHandler **handler) {
  WaveSink *me = wsink_of_stream(iface);
  if (!handler) return E_POINTER;
  *handler = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  *handler = &me->IMFMediaTypeHandler_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
/* The bytes of every buffer of the sample go to the file as they are; then the sink asks for the next sample. */
static HRESULT WINAPI wsstream_ProcessSample(IMFStreamSink *iface, IMFSample *sample) {
  WaveSink *me = wsink_of_stream(iface);
  DWORD count = 0, total = 0;
  LONGLONG duration = 0;
  HRESULT hr = S_OK;
  if (!sample) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->state != SINK_STARTED && me->state != SINK_PAUSED) hr = MF_E_INVALIDREQUEST;
  else if (FAILED(me->write_status)) hr = me->write_status;
  else if (SUCCEEDED(hr = IMFSample_GetBufferCount(sample, &count)) && SUCCEEDED(hr = IMFSample_GetTotalLength(sample, &total))) {
    if (total > wsink_data_limit(me) - me->data_bytes) hr = HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    for (DWORD i = 0; SUCCEEDED(hr) && i < count; ++i) {
      IMFMediaBuffer *buffer = NULL;
      BYTE *data = NULL;
      DWORD length = 0;
      if (FAILED(hr = IMFSample_GetBufferByIndex(sample, i, &buffer))) break;
      if (SUCCEEDED(hr = IMFMediaBuffer_Lock(buffer, &data, NULL, &length))) {
        if (length > wsink_data_limit(me) - me->data_bytes) hr = HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
        else if (SUCCEEDED(hr = stream_write_all(me->target, data, length))) me->data_bytes += length;
        else me->write_status = hr;      /* (the file is no longer what the counts say: nothing more is written) */
        IMFMediaBuffer_Unlock(buffer);
      }
      IMFMediaBuffer_Release(buffer);
    }
    if (SUCCEEDED(hr)) {
      if (SUCCEEDED(IMFSample_GetSampleDuration(sample, &duration)) && duration > 0) me->duration += duration;
      if (me->state == SINK_STARTED) wsink_queue(me, MEStreamSinkRequestSample, S_OK, NULL);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Samples are written by the call that brings them, so a marker is reached as soon as it is placed: MEStreamSinkMarker with the caller's value. */
static HRESULT WINAPI wsstream_PlaceMarker(IMFStreamSink *iface, MFSTREAMSINK_MARKER_TYPE type, const PROPVARIANT *value, const PROPVARIANT *context) {
  WaveSink *me = wsink_of_stream(iface);
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->state == SINK_FINALIZED) hr = MF_E_INVALIDREQUEST;
  else hr = wsink_queue(me, MEStreamSinkMarker, S_OK, context);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* (nothing is ever held back: there is nothing to throw away) */
static HRESULT WINAPI wsstream_Flush(IMFStreamSink *iface) {
  WaveSink *me = wsink_of_stream(iface);
  if (me->shut_down) return MF_E_SHUTDOWN;
  return me->state == SINK_FINALIZED ? MF_E_INVALIDREQUEST : S_OK;
}
static const IMFStreamSinkVtbl wsstream_vtbl = {
  wsstream_QueryInterface, wsstream_AddRef, wsstream_Release, wsstream_GetEvent, wsstream_BeginGetEvent, wsstream_EndGetEvent, wsstream_QueueEvent,
  wsstream_GetMediaSink, wsstream_GetIdentifier, wsstream_GetMediaTypeHandler, wsstream_ProcessSample, wsstream_PlaceMarker, wsstream_Flush,
};

/* -- IMFMediaTypeHandler: the one format -- */

static WaveSink *wsink_of_handler(IMFMediaTypeHandler *iface) { return CONTAINING_RECORD(iface, WaveSink, IMFMediaTypeHandler_iface); }
static HRESULT WINAPI wshandler_QueryInterface(IMFMediaTypeHandler *iface, REFIID riid, void **out) {
  WaveSink *me = wsink_of_handler(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!guid_equal(riid, &IID_IMFMediaTypeHandler) && !guid_equal(riid, &IID_IUnknown)) return E_NOINTERFACE;
  *out = iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI wshandler_AddRef(IMFMediaTypeHandler *iface) { return wsink_AddRef(&wsink_of_handler(iface)->IMFFinalizableMediaSink_iface); }
static ULONG WINAPI wshandler_Release(IMFMediaTypeHandler *iface) { return wsink_Release(&wsink_of_handler(iface)->IMFFinalizableMediaSink_iface); }
/* The format is in the header already: a type is supported when it describes the same WAVEFORMATEX. No closest match is offered. */
static HRESULT WINAPI wshandler_IsMediaTypeSupported(IMFMediaTypeHandler *iface, IMFMediaType *type, IMFMediaType **closest) {
  WaveSink *me = wsink_of_handler(iface);
  WAVEFORMATEX *format = NULL;
  UINT32 bytes = 0;
  GUID major;
  HRESULT hr = S_OK;
  if (closest) *closest = NULL;
  if (!type) return E_POINTER;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || !guid_equal(&major, &MFMediaType_Audio)) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(MFCreateWaveFormatExFromMFMediaType(type, &format, &bytes, MFWaveFormatExConvertFlag_Normal))) return MF_E_INVALIDMEDIATYPE;
  if (bytes != sizeof(WAVEFORMATEX) + me->format->cbSize || memcmp(format, me->format, bytes) != 0) hr = MF_E_INVALIDMEDIATYPE;
  CoTaskMemFree(format);
  return hr;
}
static HRESULT WINAPI wshandler_GetMediaTypeCount(IMFMediaTypeHandler *iface, DWORD *count) {
  if (!count) return E_POINTER;
  *count = 1;
  return wsink_of_handler(iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static HRESULT WINAPI wshandler_GetMediaTypeByIndex(IMFMediaTypeHandler *iface, DWORD index, IMFMediaType **type) {
  WaveSink *me = wsink_of_handler(iface);
  if (!type) return E_POINTER;
  *type = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (index != 0) return MF_E_NO_MORE_TYPES;
  *type = me->type;
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI wshandler_SetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType *type) {
  if (!type) return E_POINTER;
  return wshandler_IsMediaTypeSupported(iface, type, NULL);
}
static HRESULT WINAPI wshandler_GetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType **type) { return wshandler_GetMediaTypeByIndex(iface, 0, type); }
static HRESULT WINAPI wshandler_GetMajorType(IMFMediaTypeHandler *iface, GUID *major) {
  if (!major) return E_POINTER;
  *major = MFMediaType_Audio;
  return wsink_of_handler(iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static const IMFMediaTypeHandlerVtbl wshandler_vtbl = {
  wshandler_QueryInterface, wshandler_AddRef, wshandler_Release, wshandler_IsMediaTypeSupported, wshandler_GetMediaTypeCount, wshandler_GetMediaTypeByIndex,
  wshandler_SetCurrentMediaType, wshandler_GetCurrentMediaType, wshandler_GetMajorType,
};

/* A WAVE sink over a byte stream that can be written and positioned, for an audio type that has a WAVEFORMATEX with a block size. The header is written
 * by this call. */
EXPORT HRESULT WINAPI MFCreateWAVEMediaSink(IMFByteStream *target, IMFMediaType *audio_type, IMFMediaSink **sink) {
  DWORD capabilities = 0;
  UINT32 format_bytes = 0;
  GUID major;
  HRESULT hr;
  if (!sink) return E_POINTER;
  *sink = NULL;
  if (!target || !audio_type) return E_INVALIDARG;
  if (FAILED(IMFMediaType_GetGUID(audio_type, &MF_MT_MAJOR_TYPE, &major)) || !guid_equal(&major, &MFMediaType_Audio)) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(hr = IMFByteStream_GetCapabilities(target, &capabilities))) return hr;
  if (!(capabilities & MFBYTESTREAM_IS_WRITABLE)) return E_ACCESSDENIED;
  if (!(capabilities & MFBYTESTREAM_IS_SEEKABLE)) return MF_E_BYTESTREAM_NOT_SEEKABLE;      /* (the sizes are written last, at the beginning) */
  WaveSink *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFFinalizableMediaSink_iface.lpVtbl = (IMFFinalizableMediaSinkVtbl *)&wsink_vtbl;
  me->IMFClockStateSink_iface.lpVtbl = (IMFClockStateSinkVtbl *)&wclock_vtbl;
  me->IMFStreamSink_iface.lpVtbl = (IMFStreamSinkVtbl *)&wsstream_vtbl;
  me->IMFMediaTypeHandler_iface.lpVtbl = (IMFMediaTypeHandlerVtbl *)&wshandler_vtbl;
  me->ref = 1;
  me->state = SINK_READY;
  InitializeCriticalSection(&me->cs);
  InterlockedIncrement(&g_objects);
  me->target = target;
  IMFByteStream_AddRef(target);
  if (FAILED(MFCreateWaveFormatExFromMFMediaType(audio_type, &me->format, &format_bytes, MFWaveFormatExConvertFlag_Normal)) || !me->format->nBlockAlign ||
      !me->format->nChannels || !me->format->nSamplesPerSec) {
    hr = MF_E_INVALIDMEDIATYPE;
  } else if (SUCCEEDED(hr = MFCreateMediaType(&me->type)) && SUCCEEDED(hr = IMFMediaType_CopyAllItems(audio_type, (IMFAttributes *)me->type)) &&
             SUCCEEDED(hr = MFCreateEventQueue(&me->queue)) && SUCCEEDED(hr = IMFByteStream_GetCurrentPosition(target, &me->base))) {
    hr = wsink_write_header(me, format_bytes);
  }
  if (FAILED(hr)) {
    wsink_Release(&me->IMFFinalizableMediaSink_iface);
    return hr;
  }
  *sink = (IMFMediaSink *)&me->IMFFinalizableMediaSink_iface;
  return S_OK;
}
