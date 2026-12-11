/* mfreadwrite.dll: the sink writer. Included by mfreadwrite.c.
 *
 * The writer feeds a media sink. Each of its streams is a stream sink of the media sink with a target type (what the sink stores), an input type (what
 * the program writes) and, where the two differ, a chain of transforms (transforms.inc) from the one to the other: an encoder found with MFTEnumEx,
 * with a converter before it if it does not take the input as it is.
 *
 * A media sink takes a sample only when it has asked for one (MEStreamSinkRequestSample) and its clock runs. So what the program writes goes through
 * the chain onto the stream's list, in order with the markers (stream ticks, the program's markers, ends of segments); the stream sink's events, which
 * arrive on work queue threads of mfplat.dll, take from the list. WriteSample waits until the sink has taken what it put there - that is the
 * throttling, which MF_SINK_WRITER_DISABLE_THROTTLING turns off - and Finalize waits until every list is empty and every marker has come back
 * (MEStreamSinkMarker), then stops the clock, finalizes the sink (IMFFinalizableMediaSink) and shuts it down. With MF_SINK_WRITER_ASYNC_CALLBACK,
 * Finalize does that on a work queue thread and tells the callback (OnFinalize), and the program's markers are told too (OnMarker).
 *
 * MFCreateSinkWriterFromURL makes the sink itself. A container's sink is made from its streams' types, so it is made by the first AddStream: for
 * WAVE (MF_TRANSCODE_CONTAINERTYPE, or a URL ending in .wav) that is MFCreateWAVEMediaSink of mfsrcsnk.dll over the byte stream given or the file
 * created at the URL. The system has no sink for any other container: MF_E_NOT_FOUND, before any file is created. */

typedef struct WriteItem {
  struct WriteItem *next;
  IMFSample *sample;      /* or NULL: a marker */
  MFSTREAMSINK_MARKER_TYPE marker;
  LONGLONG tick;      /* the time of a stream tick */
  ULONGLONG serial;      /* the marker's number, which the sink hands back */
  DWORD bytes;
} WriteItem;
/* A marker on a list or in the sink: by its number the sink's MEStreamSinkMarker is matched to it. */
typedef struct WriterMarker {
  struct WriterMarker *next;
  ULONGLONG serial;
  DWORD stream;
  BOOL told;      /* the program's (IMFSinkWriter::PlaceMarker): OnMarker with `context` */
  void *context;
} WriterMarker;

typedef struct Writer Writer;
typedef struct WriterStream {
  Writer *writer;
  DWORD index;
  IMFStreamSink *sink;
  IMFMediaTypeHandler *handler;
  IMFMediaType *target, *input;
  Chain chain;
  WriteItem *head, **tail;
  UINT32 requests;      /* samples the sink has asked for and not yet been given */
  /* (the statistics) */
  LONGLONG last_received, last_encoded, last_processed, last_tick, last_request;
  QWORD received, encoded, processed, ticks, bytes_processed;
  QWORD bytes_queued;
} WriterStream;

enum { WRITER_INITIAL, WRITER_WRITING, WRITER_FINALIZING, WRITER_FINALIZED };

struct Writer {
  IMFSinkWriterEx IMFSinkWriterEx_iface;
  IMFAsyncCallback stream_events, finalize_work;
  LONG ref;      /* the program's references */
  LONG inner_ref;      /* those, as one, and the callbacks' */
  CRITICAL_SECTION cs;      /* everything below */
  CONDITION_VARIABLE changed;
  IMFMediaSink *sink;      /* (NULL until the first AddStream of a writer that makes its own) */
  IMFByteStream *bytes;      /* what a sink of the writer's own writes to */
  BOOL own_bytes;      /* the writer created the file: it closes it */
  GUID container;
  WriterStream **streams;
  DWORD stream_count;
  WriterMarker *markers;
  ULONGLONG next_serial;
  int state;
  HRESULT error;      /* a failure of the sink: every later call fails with it */
  IMFPresentationClock *clock;
  LONGLONG started;      /* the system time of BeginWriting */
  IMFSinkWriterCallback *callback;
  BOOL throttle;
  TransformPolicy policy;
};

/* ---- Streams ---- */

static WriterMarker *writer_take_marker(Writer *me, ULONGLONG serial) {
  for (WriterMarker **link = &me->markers; *link; link = &(*link)->next) {
    if ((*link)->serial != serial) continue;
    WriterMarker *marker = *link;
    *link = marker->next;
    return marker;
  }
  return NULL;
}
static void wstream_drop_items(WriterStream *s) {
  while (s->head) {
    WriteItem *item = s->head;
    s->head = item->next;
    if (item->sample) IMFSample_Release(item->sample);
    else mf_free(writer_take_marker(s->writer, item->serial));
    mf_free(item);
  }
  s->tail = &s->head;
  s->bytes_queued = 0;
}
static HRESULT wstream_append_sample(WriterStream *s, IMFSample *sample) {
  DWORD bytes = 0;
  WriteItem *item = mf_calloc(sizeof *item);
  if (!item) return E_OUTOFMEMORY;
  item->sample = sample;
  IMFSample_AddRef(sample);
  if (SUCCEEDED(IMFSample_GetTotalLength(sample, &bytes))) item->bytes = bytes;
  s->bytes_queued += item->bytes;
  *s->tail = item;
  s->tail = &item->next;
  return S_OK;
}
static HRESULT wstream_append_marker(WriterStream *s, MFSTREAMSINK_MARKER_TYPE type, LONGLONG tick, BOOL told, void *context) {
  Writer *me = s->writer;
  WriteItem *item = mf_calloc(sizeof *item);
  WriterMarker *marker = mf_calloc(sizeof *marker);
  if (!item || !marker) {
    mf_free(item);
    mf_free(marker);
    return E_OUTOFMEMORY;
  }
  marker->serial = item->serial = ++me->next_serial;
  marker->stream = s->index;
  marker->told = told;
  marker->context = context;
  marker->next = me->markers;
  me->markers = marker;
  item->marker = type;
  item->tick = tick;
  *s->tail = item;
  s->tail = &item->next;
  return S_OK;
}
/* (the chain's owner: an encoded sample waits for the sink to ask for it) */
static HRESULT wstream_output(void *owner, IMFSample *sample) {
  WriterStream *s = owner;
  LONGLONG time = 0;
  const HRESULT hr = wstream_append_sample(s, sample);
  if (SUCCEEDED(hr)) {
    ++s->encoded;
    if (SUCCEEDED(IMFSample_GetSampleTime(sample, &time))) s->last_encoded = time;
  }
  return hr;
}
/* (the encoder makes another type from here on: the stream sink must take it) */
static HRESULT wstream_type_changed(void *owner, IMFMediaType *type) {
  WriterStream *s = owner;
  IMFMediaType *copy = NULL;
  HRESULT hr;
  if (FAILED(IMFMediaTypeHandler_SetCurrentMediaType(s->handler, type))) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(hr = type_clone(type, &copy))) return hr;
  if (s->target) IMFMediaType_Release(s->target);
  s->target = copy;
  return S_OK;
}
static ChainSink wstream_sink(WriterStream *s) {
  const ChainSink sink = {wstream_output, wstream_type_changed, s};
  return sink;
}
/* Gives the stream sink what is at the front of the list: markers at once, samples as far as it has asked for them. */
static void wstream_deliver(WriterStream *s) {
  Writer *me = s->writer;
  while (s->head) {
    WriteItem *item = s->head;
    HRESULT hr;
    if (item->sample && !s->requests) break;
    s->head = item->next;
    if (!s->head) s->tail = &s->head;
    if (item->sample) {
      LONGLONG time = 0;
      --s->requests;
      s->bytes_queued -= item->bytes;
      if (SUCCEEDED(hr = IMFStreamSink_ProcessSample(s->sink, item->sample))) {
        ++s->processed;
        s->bytes_processed += item->bytes;
        if (SUCCEEDED(IMFSample_GetSampleTime(item->sample, &time))) s->last_processed = time;
      }
      IMFSample_Release(item->sample);
    } else {
      PROPVARIANT value, context;
      PropVariantInit(&value);
      PropVariantInit(&context);
      context.vt = VT_UI8;
      context.uhVal.QuadPart = item->serial;
      if (item->marker == MFSTREAMSINK_MARKER_TICK) {
        value.vt = VT_I8;
        value.hVal.QuadPart = item->tick;
      }
      if (FAILED(hr = IMFStreamSink_PlaceMarker(s->sink, item->marker, &value, &context))) mf_free(writer_take_marker(me, item->serial));
    }
    mf_free(item);
    if (FAILED(hr) && SUCCEEDED(me->error)) me->error = hr;
  }
}
static void wstream_release(WriterStream *s) {
  wstream_drop_items(s);
  chain_clear(&s->chain);
  if (s->target) IMFMediaType_Release(s->target);
  if (s->input) IMFMediaType_Release(s->input);
  if (s->handler) IMFMediaTypeHandler_Release(s->handler);
  if (s->sink) IMFStreamSink_Release(s->sink);
  mf_free(s);
}
/* A stream of the writer for a stream sink; its target is the type given, or the one the stream sink has. */
static HRESULT writer_add_stream(Writer *me, IMFStreamSink *sink, IMFMediaType *target, DWORD *index) {
  HRESULT hr;
  WriterStream **grown = mf_realloc_array(me->streams, (SIZE_T)me->stream_count + 1, sizeof *grown);
  if (!grown) return E_OUTOFMEMORY;
  me->streams = grown;
  WriterStream *s = mf_calloc(sizeof *s);
  if (!s) return E_OUTOFMEMORY;
  s->writer = me;
  s->index = me->stream_count;
  s->tail = &s->head;
  s->sink = sink;
  IMFStreamSink_AddRef(sink);
  if (SUCCEEDED(hr = IMFStreamSink_GetMediaTypeHandler(sink, &s->handler))) {
    if (target) hr = type_clone(target, &s->target);
    else {
      IMFMediaType *current = NULL;
      if (SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(s->handler, &current)) && current) {
        hr = type_clone(current, &s->target);
        IMFMediaType_Release(current);
      }
    }
  }
  if (FAILED(hr)) {
    wstream_release(s);
    return hr;
  }
  me->streams[me->stream_count++] = s;
  if (index) *index = s->index;
  return S_OK;
}
static HRESULT writer_stream(const Writer *me, DWORD index, WriterStream **stream) {
  if (index >= me->stream_count) return MF_E_INVALIDSTREAMNUMBER;
  *stream = me->streams[index];
  return S_OK;
}
/* Whether anything is still on its way to the sink: a list that is not empty, or a marker that has not come back. */
static BOOL writer_pending(const Writer *me) {
  if (me->markers) return TRUE;
  for (DWORD i = 0; i < me->stream_count; ++i)
    if (me->streams[i]->head) return TRUE;
  return FALSE;
}

/* ---- The container sinks ---- */

static const struct { const WCHAR *extension; const GUID *container; } kContainerExtensions[] = {
  {L".wav", &MFTranscodeContainerType_WAVE},   {L".mp4", &MFTranscodeContainerType_MPEG4}, {L".m4a", &MFTranscodeContainerType_MPEG4},
  {L".m4v", &MFTranscodeContainerType_MPEG4},  {L".mov", &MFTranscodeContainerType_MPEG4}, {L".3gp", &MFTranscodeContainerType_3GP},
  {L".3g2", &MFTranscodeContainerType_3GP},    {L".wma", &MFTranscodeContainerType_ASF},   {L".wmv", &MFTranscodeContainerType_ASF},
  {L".asf", &MFTranscodeContainerType_ASF},    {L".mp3", &MFTranscodeContainerType_MP3},   {L".avi", &MFTranscodeContainerType_AVI},
  {L".aac", &MFTranscodeContainerType_ADTS},   {L".adts", &MFTranscodeContainerType_ADTS}, {L".ac3", &MFTranscodeContainerType_AC3},
  {L".amr", &MFTranscodeContainerType_AMR},    {L".flac", &MFTranscodeContainerType_FLAC},
};
/* The container a URL's extension names. */
static BOOL container_of_url(const WCHAR *url, GUID *container) {
  const WCHAR *dot = NULL;
  for (const WCHAR *c = url; *c; ++c) {
    if (*c == '.') dot = c;
    else if (*c == '/' || *c == '\\' || *c == ':') dot = NULL;
  }
  if (!dot) return FALSE;
  for (SIZE_T i = 0; i < sizeof kContainerExtensions / sizeof kContainerExtensions[0]; ++i) {
    if (wide_equal_nocase(dot, kContainerExtensions[i].extension)) {
      *container = *kContainerExtensions[i].container;
      return TRUE;
    }
  }
  return FALSE;
}
/* The WAVE sink of mfsrcsnk.dll (the library stays loaded: the sink's code is in it). */
static HRESULT create_wave_sink(IMFByteStream *bytes, IMFMediaType *type, IMFMediaSink **sink) {
  typedef HRESULT (WINAPI *CreateWaveSink)(IMFByteStream *, IMFMediaType *, IMFMediaSink **);
  static CreateWaveSink create;
  if (!create) {
    HMODULE module = LoadLibraryW(L"mfsrcsnk.dll");
    if (module) create = (CreateWaveSink)(void *)GetProcAddress(module, "MFCreateWAVEMediaSink");
    if (!create) return MF_E_NOT_FOUND;
  }
  return create(bytes, type, sink);
}
/* The first stream of a writer that makes its own sink: the sink is made for its type, and the sink's stream sink is the writer's stream. */
static HRESULT writer_make_sink(Writer *me, IMFMediaType *type, DWORD *index) {
  IMFMediaSink *sink = NULL;
  IMFStreamSink *stream = NULL;
  HRESULT hr;
  if (!guid_equal(&me->container, &MFTranscodeContainerType_WAVE)) return MF_E_NOT_FOUND;
  if (FAILED(hr = create_wave_sink(me->bytes, type, &sink))) return hr;
  if (SUCCEEDED(hr = IMFMediaSink_GetStreamSinkByIndex(sink, 0, &stream))) {
    hr = writer_add_stream(me, stream, type, index);
    IMFStreamSink_Release(stream);
  }
  if (FAILED(hr)) {
    IMFMediaSink_Shutdown(sink);
    IMFMediaSink_Release(sink);
    return hr;
  }
  me->sink = sink;
  return S_OK;
}

/* ---- The callbacks ---- */

static void writer_inner_release(Writer *me) {
  if (InterlockedDecrement(&me->inner_ref)) return;
  for (DWORD i = 0; i < me->stream_count; ++i) wstream_release(me->streams[i]);
  mf_free(me->streams);
  while (me->markers) {
    WriterMarker *marker = me->markers;
    me->markers = marker->next;
    mf_free(marker);
  }
  if (me->clock) IMFPresentationClock_Release(me->clock);
  if (me->sink) IMFMediaSink_Release(me->sink);
  if (me->bytes) IMFByteStream_Release(me->bytes);
  if (me->callback) IMFSinkWriterCallback_Release(me->callback);
  if (me->policy.d3d_manager) IUnknown_Release(me->policy.d3d_manager);
  DeleteCriticalSection(&me->cs);
  mf_free(me);
  InterlockedDecrement(&g_objects);
}
static HRESULT WINAPI wcallback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static HRESULT WINAPI wcallback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }

/* -- A stream sink's events -- */

static Writer *writer_of_stream_events(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, Writer, stream_events); }
static ULONG WINAPI wevents_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&writer_of_stream_events(iface)->inner_ref); }
static ULONG WINAPI wevents_Release(IMFAsyncCallback *iface) {
  Writer *me = writer_of_stream_events(iface);
  const ULONG left = (ULONG)me->inner_ref - 1;
  writer_inner_release(me);
  return left;
}
static HRESULT WINAPI wevents_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Writer *me = writer_of_stream_events(iface);
  IMFSinkWriterCallback *callback = NULL;
  WriterMarker *marker = NULL;
  IMFStreamSink *sink = NULL;
  IMFMediaEvent *event = NULL;
  IUnknown *state = NULL;
  MediaEventType type = MEUnknown;
  HRESULT status = S_OK;
  WriterStream *s = NULL;
  PROPVARIANT value;
  PropVariantInit(&value);
  if (FAILED(IMFAsyncResult_GetState(result, &state)) || !state) return S_OK;
  const HRESULT is_sink = IUnknown_QueryInterface(state, &IID_IMFStreamSink, (void **)&sink);
  IUnknown_Release(state);
  if (FAILED(is_sink)) return S_OK;
  EnterCriticalSection(&me->cs);
  /* (a sink that was shut down ends the listening here: MF_E_SHUTDOWN) */
  if (FAILED(IMFStreamSink_EndGetEvent(sink, result, &event)) || !event) goto done;
  for (DWORD i = 0; i < me->stream_count && !s; ++i)
    if (me->streams[i]->sink == sink) s = me->streams[i];
  if (!s) goto done;
  IMFMediaEvent_GetType(event, &type);
  IMFMediaEvent_GetStatus(event, &status);
  IMFMediaEvent_GetValue(event, &value);
  if (type == MEStreamSinkRequestSample) {
    ++s->requests;
    s->last_request = MFGetSystemTime();
    wstream_deliver(s);
  } else if (type == MEStreamSinkMarker) {
    if (value.vt == VT_UI8 && (marker = writer_take_marker(me, value.uhVal.QuadPart)) && marker->told && me->callback) {
      callback = me->callback;
      IMFSinkWriterCallback_AddRef(callback);
    }
  } else if (type == MEError) {
    if (SUCCEEDED(me->error)) me->error = FAILED(status) ? status : E_FAIL;
  }
  IMFStreamSink_BeginGetEvent(sink, &me->stream_events, (IUnknown *)sink);
done:
  WakeAllConditionVariable(&me->changed);
  LeaveCriticalSection(&me->cs);
  PropVariantClear(&value);
  if (callback) {
    IMFSinkWriterCallback_OnMarker(callback, marker->stream, marker->context);
    IMFSinkWriterCallback_Release(callback);
  }
  mf_free(marker);
  if (event) IMFMediaEvent_Release(event);
  IMFStreamSink_Release(sink);
  return S_OK;
}
static const IMFAsyncCallbackVtbl wevents_vtbl = {wcallback_QueryInterface, wevents_AddRef, wevents_Release, wcallback_GetParameters, wevents_Invoke};

/* ---- Finalizing ---- */

/* Everything the transforms hold goes to the lists, each list ends with the end of the segment, and the sink takes it all; then the clock stops, the
 * sink is finalized and shut down, and a file the writer created is closed. The first failure is the result; the sink is shut down whatever happens. */
static HRESULT writer_finalize(Writer *me) {
  IMFFinalizableMediaSink *finalizable = NULL;
  IMFPresentationClock *clock = NULL;
  IMFMediaSink *sink = NULL;
  IMFByteStream *bytes = NULL;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  for (DWORD i = 0; i < me->stream_count; ++i) {
    WriterStream *s = me->streams[i];
    const ChainSink chain_sink = wstream_sink(s);
    HRESULT drained = chain_drain(&s->chain, &chain_sink);
    if (SUCCEEDED(drained)) drained = wstream_append_marker(s, MFSTREAMSINK_MARKER_ENDOFSEGMENT, 0, FALSE, NULL);
    if (FAILED(drained) && SUCCEEDED(hr)) hr = drained;
    wstream_deliver(s);
  }
  while (SUCCEEDED(me->error) && SUCCEEDED(hr) && writer_pending(me)) SleepConditionVariableCS(&me->changed, &me->cs, INFINITE);
  if (SUCCEEDED(hr)) hr = me->error;
  if ((clock = me->clock)) IMFPresentationClock_AddRef(clock);
  if ((sink = me->sink)) IMFMediaSink_AddRef(sink);
  if (me->own_bytes && (bytes = me->bytes)) IMFByteStream_AddRef(bytes);
  LeaveCriticalSection(&me->cs);
  if (clock) {
    IMFPresentationClock_Stop(clock);
    IMFPresentationClock_Release(clock);
  }
  if (sink) {
    if (SUCCEEDED(hr) && SUCCEEDED(IMFMediaSink_QueryInterface(sink, &IID_IMFFinalizableMediaSink, (void **)&finalizable)) && finalizable) {
      Waiter *waiter = waiter_new();
      if (!waiter) hr = E_OUTOFMEMORY;
      else {
        if (SUCCEEDED(hr = IMFFinalizableMediaSink_BeginFinalize(finalizable, &waiter->IMFAsyncCallback_iface, NULL))) {
          WaitForSingleObject(waiter->done, INFINITE);
          hr = IMFFinalizableMediaSink_EndFinalize(finalizable, waiter->result);
        }
        waiter_finish(waiter);
      }
      IMFFinalizableMediaSink_Release(finalizable);
    }
    IMFMediaSink_Shutdown(sink);
    IMFMediaSink_Release(sink);
  }
  if (bytes) {
    const HRESULT flushed = IMFByteStream_Flush(bytes);
    const HRESULT closed = IMFByteStream_Close(bytes);
    if (SUCCEEDED(hr)) hr = FAILED(flushed) ? flushed : closed;
    IMFByteStream_Release(bytes);
  }
  EnterCriticalSection(&me->cs);
  me->state = WRITER_FINALIZED;
  WakeAllConditionVariable(&me->changed);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static Writer *writer_of_finalize_work(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, Writer, finalize_work); }
static ULONG WINAPI wfinalize_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&writer_of_finalize_work(iface)->inner_ref); }
static ULONG WINAPI wfinalize_Release(IMFAsyncCallback *iface) {
  Writer *me = writer_of_finalize_work(iface);
  const ULONG left = (ULONG)me->inner_ref - 1;
  writer_inner_release(me);
  return left;
}
static HRESULT WINAPI wfinalize_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Writer *me = writer_of_finalize_work(iface);
  const HRESULT hr = writer_finalize(me);
  if (me->callback) IMFSinkWriterCallback_OnFinalize(me->callback, hr);
  return S_OK;
}
static const IMFAsyncCallbackVtbl wfinalize_vtbl = {wcallback_QueryInterface, wfinalize_AddRef, wfinalize_Release, wcallback_GetParameters, wfinalize_Invoke};

/* ---- IMFSinkWriter ---- */

static Writer *writer_of(IMFSinkWriterEx *iface) { return CONTAINING_RECORD(iface, Writer, IMFSinkWriterEx_iface); }
static HRESULT WINAPI writer_QueryInterface(IMFSinkWriterEx *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFSinkWriterEx) || guid_equal(riid, &IID_IMFSinkWriter) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFSinkWriterEx_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI writer_AddRef(IMFSinkWriterEx *iface) { return (ULONG)InterlockedIncrement(&writer_of(iface)->ref); }
/* A writer let go of without Finalize shuts its sink down as it is (the WAVE sink completes its file then). */
static ULONG WINAPI writer_Release(IMFSinkWriterEx *iface) {
  Writer *me = writer_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    IMFMediaSink *sink = NULL;
    EnterCriticalSection(&me->cs);
    if (me->state == WRITER_INITIAL || me->state == WRITER_WRITING) {
      me->state = WRITER_FINALIZED;
      if ((sink = me->sink)) IMFMediaSink_AddRef(sink);
    }
    WakeAllConditionVariable(&me->changed);
    LeaveCriticalSection(&me->cs);
    if (sink) {
      IMFMediaSink_Shutdown(sink);
      IMFMediaSink_Release(sink);
    }
    writer_inner_release(me);
  }
  return (ULONG)ref;
}
/* A new stream of the sink for a target type. A writer with a sink of its own makes the sink for its first stream. */
static HRESULT WINAPI writer_AddStream(IMFSinkWriterEx *iface, IMFMediaType *target, DWORD *index) {
  Writer *me = writer_of(iface);
  IMFStreamSink *stream = NULL;
  HRESULT hr;
  if (!index) return E_POINTER;
  *index = (DWORD)MF_SINK_WRITER_INVALID_STREAM_INDEX;
  if (!target) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->state != WRITER_INITIAL) hr = MF_E_INVALIDREQUEST;
  else if (!me->sink) hr = writer_make_sink(me, target, index);
  else {
    /* (an identifier no stream sink of the sink has) */
    DWORD id = me->stream_count;
    for (BOOL taken = TRUE; taken;) {
      IMFStreamSink *existing = NULL;
      taken = SUCCEEDED(IMFMediaSink_GetStreamSinkById(me->sink, id, &existing)) && existing;
      if (taken) {
        IMFStreamSink_Release(existing);
        ++id;
      }
    }
    if (SUCCEEDED(hr = IMFMediaSink_AddStreamSink(me->sink, id, target, &stream))) {
      IMFMediaTypeHandler *handler = NULL;
      if (SUCCEEDED(IMFStreamSink_GetMediaTypeHandler(stream, &handler)) && handler) {
        IMFMediaTypeHandler_SetCurrentMediaType(handler, target);
        IMFMediaTypeHandler_Release(handler);
      }
      hr = writer_add_stream(me, stream, target, index);
      IMFStreamSink_Release(stream);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* An encoder that makes `target`, set to it, with `input` as its input - directly, or through a converter to an input type the encoder offers. */
static HRESULT wstream_find_encoder(Writer *me, const GUID *encoders, const GUID *converters, IMFMediaType *input, IMFMediaType *target, Chain *chain) {
  MFT_REGISTER_TYPE_INFO out_info;
  IMFActivate **activates = NULL;
  UINT32 count = 0;
  BOOL found = FALSE, done = FALSE;
  memset(&out_info, 0, sizeof out_info);
  if (!type_major(target, &out_info.guidMajorType) || !type_subtype(target, &out_info.guidSubtype)) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(MFTEnumEx(*encoders, policy_enum_flags(&me->policy), NULL, &out_info, &activates, &count))) count = 0;
  for (UINT32 i = 0; i < count; ++i) {
    IMFTransform *transform = NULL;
    Stage stage;
    if (!done && SUCCEEDED(IMFActivate_ActivateObject(activates[i], &IID_IMFTransform, (void **)&transform)) && transform &&
        SUCCEEDED(stage_init(&stage, transform, activates[i], encoders, &me->policy))) {
      found = TRUE;
      if (SUCCEEDED(transform_set_output(stage.transform, target))) {
        if (SUCCEEDED(IMFTransform_SetInputType(stage.transform, 0, input, 0))) done = SUCCEEDED(chain_append(chain, &stage));
        else if (me->policy.converters) {
          for (DWORD k = 0; !done; ++k) {
            IMFMediaType *offered = NULL, *converted = NULL;
            Chain before = {NULL, 0};
            if (FAILED(IMFTransform_GetInputAvailableType(stage.transform, 0, k, &offered)) || !offered) break;
            if (SUCCEEDED(chain_add_found(&before, converters, input, offered, FALSE, &me->policy, NULL)) && SUCCEEDED(chain_output_type(&before, &converted))) {
              if (SUCCEEDED(IMFTransform_SetInputType(stage.transform, 0, converted, 0)) && SUCCEEDED(chain_append(&before, &stage))) {
                *chain = before;
                before.stages = NULL;
                before.count = 0;
                done = TRUE;
              }
              IMFMediaType_Release(converted);
            }
            chain_clear(&before);
            IMFMediaType_Release(offered);
          }
        }
      }
      if (!done) stage_release(&stage);
    }
    IMFActivate_Release(activates[i]);
  }
  CoTaskMemFree(activates);
  if (done) return S_OK;
  return found ? MF_E_INVALIDMEDIATYPE : MF_E_TOPO_CODEC_NOT_FOUND;
}
/* The encoder's settings the program gave with the input type: onto the attributes of every transform of the chain that has any. */
static void chain_apply_parameters(Chain *chain, IMFAttributes *parameters) {
  UINT32 count = 0;
  if (!parameters || FAILED(IMFAttributes_GetCount(parameters, &count))) return;
  for (UINT32 i = 0; i < chain->count; ++i) {
    IMFAttributes *attributes = NULL;
    if (FAILED(IMFTransform_GetAttributes(chain->stages[i].transform, &attributes)) || !attributes) continue;
    for (UINT32 k = 0; k < count; ++k) {
      PROPVARIANT value;
      GUID key;
      PropVariantInit(&value);
      if (SUCCEEDED(IMFAttributes_GetItemByIndex(parameters, k, &key, &value))) IMFAttributes_SetItem(attributes, &key, &value);
      PropVariantClear(&value);
    }
    IMFAttributes_Release(attributes);
  }
}
/* What the program will write to a stream. A type that names the target's format is passed through; for another subtype an encoder is found, for
 * the same subtype in another shape (a sample rate, a frame size) a converter. MF_E_TOPO_CODEC_NOT_FOUND: there is no encoder for the target;
 * MF_E_INVALIDMEDIATYPE: nothing takes this input. While writing, what the old transforms hold is written first. */
static HRESULT WINAPI writer_SetInputMediaType(IMFSinkWriterEx *iface, DWORD index, IMFMediaType *type, IMFAttributes *parameters) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  IMFMediaType *copy = NULL;
  GUID major, target_major, subtype, target_subtype;
  Chain chain = {NULL, 0};
  HRESULT hr;
  if (!type) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (FAILED(hr = writer_stream(me, index, &s))) goto done;
  if (me->state != WRITER_INITIAL && me->state != WRITER_WRITING) { hr = MF_E_INVALIDREQUEST; goto done; }
  if (!s->target) {
    /* (a stream sink the sink came with, which had no type: the input is what it stores, if it will) */
    if (FAILED(IMFMediaTypeHandler_IsMediaTypeSupported(s->handler, type, NULL)) || FAILED(IMFMediaTypeHandler_SetCurrentMediaType(s->handler, type))) {
      hr = MF_E_INVALIDMEDIATYPE;
      goto done;
    }
    if (FAILED(hr = type_clone(type, &s->target))) goto done;
  }
  if (!type_major(type, &major) || !type_major(s->target, &target_major) || !guid_equal(&major, &target_major) || !type_subtype(type, &subtype) ||
      !type_subtype(s->target, &target_subtype)) {
    hr = MF_E_INVALIDMEDIATYPE;
    goto done;
  }
  if (!types_agree(type, s->target)) {
    const BOOL video = guid_equal(&major, &MFMediaType_Video);
    const GUID *converters = video ? &MFT_CATEGORY_VIDEO_PROCESSOR : &MFT_CATEGORY_AUDIO_EFFECT;
    if (guid_equal(&subtype, &target_subtype)) {
      hr = me->policy.converters ? chain_add_found(&chain, converters, type, s->target, FALSE, &me->policy, NULL) : MF_E_INVALIDMEDIATYPE;
      if (FAILED(hr)) hr = MF_E_INVALIDMEDIATYPE;
    } else hr = wstream_find_encoder(me, video ? &MFT_CATEGORY_VIDEO_ENCODER : &MFT_CATEGORY_AUDIO_ENCODER, converters, type, s->target, &chain);
    if (FAILED(hr)) goto done;
  }
  if (FAILED(hr = type_clone(type, &copy))) goto done;
  if (me->state == WRITER_WRITING) {
    const ChainSink sink = wstream_sink(s);
    if (FAILED(hr = chain_drain(&s->chain, &sink))) {
      IMFMediaType_Release(copy);
      goto done;
    }
    wstream_deliver(s);
  }
  chain_apply_parameters(&chain, parameters);
  chain_clear(&s->chain);
  s->chain = chain;
  chain.stages = NULL;
  chain.count = 0;
  if (s->input) IMFMediaType_Release(s->input);
  s->input = copy;
  if (me->state == WRITER_WRITING) chain_start(&s->chain);
done:
  chain_clear(&chain);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Starts the sink: it is given the writer's clock, the stream sinks are listened to, and the clock is started - on which the sink asks for samples.
 * A stream whose input type was never set is written in its target type. */
static HRESULT WINAPI writer_BeginWriting(IMFSinkWriterEx *iface) {
  Writer *me = writer_of(iface);
  IMFPresentationClock *clock = NULL;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->state != WRITER_INITIAL) hr = MF_E_INVALIDREQUEST;
  else if (!me->stream_count || !me->sink) hr = MF_E_SINK_NO_STREAMS;
  for (DWORD i = 0; i < me->stream_count && SUCCEEDED(hr); ++i) {
    WriterStream *s = me->streams[i];
    if (s->input) continue;
    if (!s->target) hr = MF_E_INVALIDREQUEST;      /* (a stream sink that was never given a type) */
    else hr = type_clone(s->target, &s->input);
  }
  if (SUCCEEDED(hr) && SUCCEEDED(hr = writer_clock_create(&me->clock))) {
    if (FAILED(hr = IMFMediaSink_SetPresentationClock(me->sink, me->clock))) {
      IMFPresentationClock_Release(me->clock);
      me->clock = NULL;
    }
  }
  for (DWORD i = 0; i < me->stream_count && SUCCEEDED(hr); ++i) {
    WriterStream *s = me->streams[i];
    hr = IMFStreamSink_BeginGetEvent(s->sink, &me->stream_events, (IUnknown *)s->sink);
    if (hr == MF_S_MULTIPLE_BEGIN) hr = S_OK;
    chain_start(&s->chain);
  }
  if (SUCCEEDED(hr)) {
    me->state = WRITER_WRITING;
    me->started = MFGetSystemTime();
    clock = me->clock;
    IMFPresentationClock_AddRef(clock);
  }
  LeaveCriticalSection(&me->cs);
  if (clock) {
    hr = IMFPresentationClock_Start(clock, 0);
    IMFPresentationClock_Release(clock);
  }
  return hr;
}
static HRESULT writer_check_writing(const Writer *me) {
  if (me->state != WRITER_WRITING) return MF_E_INVALIDREQUEST;
  return me->error;
}
/* A sample of a stream, in the stream's input type: through the transforms, and to the sink as it asks. Unless throttling is disabled the call
 * returns when the sink has taken what it produced. */
static HRESULT WINAPI writer_WriteSample(IMFSinkWriterEx *iface, DWORD index, IMFSample *sample) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  LONGLONG time = 0;
  HRESULT hr;
  if (!sample) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = writer_stream(me, index, &s)) && SUCCEEDED(hr = writer_check_writing(me))) {
    const ChainSink sink = wstream_sink(s);
    ++s->received;
    if (SUCCEEDED(IMFSample_GetSampleTime(sample, &time))) s->last_received = time;
    hr = chain_push(&s->chain, 0, sample, &sink);
    wstream_deliver(s);
    while (SUCCEEDED(hr) && me->throttle && s->head && me->state == WRITER_WRITING && SUCCEEDED(me->error)) SleepConditionVariableCS(&me->changed, &me->cs, INFINITE);
    if (SUCCEEDED(hr)) hr = me->error;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A gap in a stream: the sink is told (a tick marker) in its place among the samples. */
static HRESULT WINAPI writer_SendStreamTick(IMFSinkWriterEx *iface, DWORD index, LONGLONG timestamp) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = writer_stream(me, index, &s)) && SUCCEEDED(hr = writer_check_writing(me)) &&
      SUCCEEDED(hr = wstream_append_marker(s, MFSTREAMSINK_MARKER_TICK, timestamp, FALSE, NULL))) {
    ++s->ticks;
    s->last_tick = timestamp;
    wstream_deliver(s);
    hr = me->error;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A marker of the program: IMFSinkWriterCallback::OnMarker is called with `context` when the sink has taken everything written before it. Only a
 * writer with a callback can tell. */
static HRESULT WINAPI writer_PlaceMarker(IMFSinkWriterEx *iface, DWORD index, void *context) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = writer_stream(me, index, &s)) && SUCCEEDED(hr = writer_check_writing(me))) {
    if (!me->callback) hr = MF_E_INVALIDREQUEST;
    else if (SUCCEEDED(hr = wstream_append_marker(s, MFSTREAMSINK_MARKER_DEFAULT, 0, TRUE, context))) {
      wstream_deliver(s);
      hr = me->error;
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The end of a segment of one stream or of all: the transforms give what they hold, and the sink is told. */
static HRESULT WINAPI writer_NotifyEndOfSegment(IMFSinkWriterEx *iface, DWORD index) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  DWORD first = 0, last = 0;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SINK_WRITER_ALL_STREAMS) last = me->stream_count;
  else if (SUCCEEDED(hr = writer_stream(me, index, &s))) last = (first = index) + 1;
  if (SUCCEEDED(hr)) hr = writer_check_writing(me);
  for (DWORD i = first; i < last && SUCCEEDED(hr); ++i) {
    s = me->streams[i];
    const ChainSink sink = wstream_sink(s);
    if (SUCCEEDED(hr = chain_drain(&s->chain, &sink)) && SUCCEEDED(hr = wstream_append_marker(s, MFSTREAMSINK_MARKER_ENDOFSEGMENT, 0, FALSE, NULL))) {
      wstream_deliver(s);
      hr = me->error;
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Throws away what one stream or all have not yet given the sink, what their transforms hold, and what the stream sinks hold. */
static HRESULT WINAPI writer_Flush(IMFSinkWriterEx *iface, DWORD index) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  DWORD first = 0, last = 0;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SINK_WRITER_ALL_STREAMS) last = me->stream_count;
  else if (SUCCEEDED(hr = writer_stream(me, index, &s))) last = (first = index) + 1;
  if (SUCCEEDED(hr) && me->state != WRITER_WRITING) hr = MF_E_INVALIDREQUEST;
  for (DWORD i = first; i < last && SUCCEEDED(hr); ++i) {
    s = me->streams[i];
    wstream_drop_items(s);
    chain_flush(&s->chain);
    hr = IMFStreamSink_Flush(s->sink);
  }
  WakeAllConditionVariable(&me->changed);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Completes the file (see writer_finalize). Synchronous without a callback; with one the call returns at once and OnFinalize brings the result.
 * Nothing can be written afterwards. */
static HRESULT WINAPI writer_Finalize(IMFSinkWriterEx *iface) {
  Writer *me = writer_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->state != WRITER_WRITING) hr = MF_E_INVALIDREQUEST;
  else me->state = WRITER_FINALIZING;
  LeaveCriticalSection(&me->cs);
  if (FAILED(hr)) return hr;
  if (!me->callback) return writer_finalize(me);
  if (FAILED(hr = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &me->finalize_work, NULL))) {
    /* (nothing will run it: the writer is as it was) */
    EnterCriticalSection(&me->cs);
    me->state = WRITER_WRITING;
    LeaveCriticalSection(&me->cs);
  }
  return hr;
}
/* An interface of the media sink (MF_SINK_WRITER_MEDIASINK), or of a stream's encoder or - when it has none, or the encoder has not the service -
 * of its stream sink; by a service or - GUID_NULL - by itself. */
static HRESULT WINAPI writer_GetServiceForStream(IMFSinkWriterEx *iface, DWORD index, REFGUID service, REFIID riid, void **object) {
  Writer *me = writer_of(iface);
  IUnknown *targets[2] = {NULL, NULL};
  WriterStream *s = NULL;
  HRESULT hr = S_OK;
  if (!object) return E_POINTER;
  *object = NULL;
  if (!service || !riid) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SINK_WRITER_MEDIASINK) {
    if (!(targets[0] = (IUnknown *)me->sink)) hr = MF_E_NOT_INITIALIZED;
  } else if (SUCCEEDED(hr = writer_stream(me, index, &s))) {
    if (s->chain.count) targets[0] = (IUnknown *)s->chain.stages[s->chain.count - 1].transform;
    targets[1] = (IUnknown *)s->sink;
  }
  for (int i = 0; i < 2; ++i)
    if (targets[i]) IUnknown_AddRef(targets[i]);
  LeaveCriticalSection(&me->cs);
  if (FAILED(hr)) return hr;
  hr = E_NOINTERFACE;
  for (int i = 0; i < 2; ++i) {
    if (!targets[i]) continue;
    if (!*object) hr = object_service(targets[i], service, riid, object);
    IUnknown_Release(targets[i]);
  }
  return hr;
}
/* The counts of one stream, or of all together (MF_SINK_WRITER_ALL_STREAMS: sums, and the latest of each time). The rates are samples a second
 * since BeginWriting. */
static HRESULT WINAPI writer_GetStatistics(IMFSinkWriterEx *iface, DWORD index, MF_SINK_WRITER_STATISTICS *stats) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  DWORD first = 0, last = 0;
  QWORD queued = 0;
  HRESULT hr = S_OK;
  if (!stats) return E_POINTER;
  if (stats->cb != sizeof *stats) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SINK_WRITER_ALL_STREAMS) last = me->stream_count;
  else if (SUCCEEDED(hr = writer_stream(me, index, &s))) last = (first = index) + 1;
  if (SUCCEEDED(hr)) {
    memset(stats, 0, sizeof *stats);
    stats->cb = sizeof *stats;
    for (DWORD i = first; i < last; ++i) {
      s = me->streams[i];
      if (s->last_received > stats->llLastTimestampReceived) stats->llLastTimestampReceived = s->last_received;
      if (s->last_encoded > stats->llLastTimestampEncoded) stats->llLastTimestampEncoded = s->last_encoded;
      if (s->last_processed > stats->llLastTimestampProcessed) stats->llLastTimestampProcessed = s->last_processed;
      if (s->last_tick > stats->llLastStreamTickReceived) stats->llLastStreamTickReceived = s->last_tick;
      if (s->last_request > stats->llLastSinkSampleRequest) stats->llLastSinkSampleRequest = s->last_request;
      stats->qwNumSamplesReceived += s->received;
      stats->qwNumSamplesEncoded += s->encoded;
      stats->qwNumSamplesProcessed += s->processed;
      stats->qwNumStreamTicksReceived += s->ticks;
      stats->qwByteCountProcessed += s->bytes_processed;
      stats->dwNumOutstandingSinkSampleRequests += s->requests;
      queued += s->bytes_queued;
    }
    stats->dwByteCountQueued = queued > 0xffffffffull ? 0xffffffffu : (DWORD)queued;
    const LONGLONG elapsed = me->started ? MFGetSystemTime() - me->started : 0;
    if (elapsed > 0) {
      stats->dwAverageSampleRateReceived = (DWORD)MFllMulDiv((LONGLONG)stats->qwNumSamplesReceived, 10000000, elapsed, 0);
      stats->dwAverageSampleRateEncoded = (DWORD)MFllMulDiv((LONGLONG)stats->qwNumSamplesEncoded, 10000000, elapsed, 0);
      stats->dwAverageSampleRateProcessed = (DWORD)MFllMulDiv((LONGLONG)stats->qwNumSamplesProcessed, 10000000, elapsed, 0);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* IMFSinkWriterEx: a stream's transforms in order, with the category each was found in. */
static HRESULT WINAPI writer_GetTransformForStream(IMFSinkWriterEx *iface, DWORD index, DWORD transform_index, GUID *category, IMFTransform **transform) {
  Writer *me = writer_of(iface);
  WriterStream *s = NULL;
  HRESULT hr;
  if (!transform) return E_POINTER;
  *transform = NULL;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = writer_stream(me, index, &s))) {
    if (transform_index >= s->chain.count) hr = MF_E_INVALIDINDEX;
    else {
      if (category) *category = s->chain.stages[transform_index].category;
      *transform = s->chain.stages[transform_index].transform;
      IMFTransform_AddRef(*transform);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFSinkWriterExVtbl writer_vtbl = {
  writer_QueryInterface, writer_AddRef, writer_Release, writer_AddStream, writer_SetInputMediaType, writer_BeginWriting, writer_WriteSample,
  writer_SendStreamTick, writer_PlaceMarker, writer_NotifyEndOfSegment, writer_Flush, writer_Finalize, writer_GetServiceForStream, writer_GetStatistics,
  writer_GetTransformForStream,
};

/* ---- Making a writer ---- */

static HRESULT writer_create(IMFAttributes *attributes, Writer **writer) {
  IUnknown *unknown = NULL;
  *writer = NULL;
  Writer *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFSinkWriterEx_iface.lpVtbl = (IMFSinkWriterExVtbl *)&writer_vtbl;
  me->stream_events.lpVtbl = (IMFAsyncCallbackVtbl *)&wevents_vtbl;
  me->finalize_work.lpVtbl = (IMFAsyncCallbackVtbl *)&wfinalize_vtbl;
  me->ref = 1;
  me->inner_ref = 1;
  me->state = WRITER_INITIAL;
  me->throttle = TRUE;
  me->policy.converters = TRUE;
  me->policy.video_processing = TRUE;
  InitializeCriticalSection(&me->cs);
  InitializeConditionVariable(&me->changed);
  InterlockedIncrement(&g_objects);
  if (attributes) {
    if (SUCCEEDED(IMFAttributes_GetUnknown(attributes, &MF_SINK_WRITER_ASYNC_CALLBACK, &IID_IUnknown, (void **)&unknown)) && unknown) {
      const HRESULT hr = IUnknown_QueryInterface(unknown, &IID_IMFSinkWriterCallback, (void **)&me->callback);
      IUnknown_Release(unknown);
      if (FAILED(hr)) {
        writer_inner_release(me);
        return hr;
      }
    }
    me->throttle = !attribute_u32(attributes, &MF_SINK_WRITER_DISABLE_THROTTLING, 0);
    me->policy.hardware = attribute_u32(attributes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 0) != 0;
    me->policy.converters = !attribute_u32(attributes, &MF_READWRITE_DISABLE_CONVERTERS, 0);
    me->policy.low_latency = attribute_u32(attributes, &MF_LOW_LATENCY, 0) != 0;
    if (FAILED(IMFAttributes_GetUnknown(attributes, &MF_SINK_WRITER_D3D_MANAGER, &IID_IUnknown, (void **)&me->policy.d3d_manager))) me->policy.d3d_manager = NULL;
  }
  *writer = me;
  return S_OK;
}
/* A writer over a media sink of the program: the stream sinks it has are the writer's first streams, each with the type it has. */
EXPORT HRESULT WINAPI MFCreateSinkWriterFromMediaSink(IMFMediaSink *sink, IMFAttributes *attributes, IMFSinkWriter **writer) {
  Writer *me = NULL;
  DWORD count = 0;
  HRESULT hr;
  if (!writer) return E_POINTER;
  *writer = NULL;
  if (!sink) return E_INVALIDARG;
  if (FAILED(hr = writer_create(attributes, &me))) return hr;
  if (SUCCEEDED(hr = IMFMediaSink_GetStreamSinkCount(sink, &count))) {
    for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) {
      IMFStreamSink *stream = NULL;
      if (SUCCEEDED(hr = IMFMediaSink_GetStreamSinkByIndex(sink, i, &stream))) {
        hr = writer_add_stream(me, stream, NULL, NULL);
        IMFStreamSink_Release(stream);
      }
    }
  }
  if (FAILED(hr)) {
    /* (the sink is the program's still: it is not shut down) */
    writer_inner_release(me);
    return hr;
  }
  me->sink = sink;
  IMFMediaSink_AddRef(sink);
  *writer = (IMFSinkWriter *)&me->IMFSinkWriterEx_iface;
  return S_OK;
}
/* A writer that makes its own sink over `bytes` or, without one, over a file created at `url`. The container is the attribute
 * MF_TRANSCODE_CONTAINERTYPE, else what the URL's extension names; one this system has no sink for (anything but WAVE), or none at all, is
 * MF_E_NOT_FOUND - before a file is created. */
EXPORT HRESULT WINAPI MFCreateSinkWriterFromURL(LPCWSTR url, IMFByteStream *bytes, IMFAttributes *attributes, IMFSinkWriter **writer) {
  Writer *me = NULL;
  GUID container = GUID_NULL;
  HRESULT hr;
  if (!writer) return E_POINTER;
  *writer = NULL;
  if (!url && !bytes) return E_INVALIDARG;
  if (!attributes || FAILED(IMFAttributes_GetGUID(attributes, &MF_TRANSCODE_CONTAINERTYPE, &container))) {
    if (!url || !container_of_url(url, &container)) return MF_E_NOT_FOUND;
  }
  if (!guid_equal(&container, &MFTranscodeContainerType_WAVE)) return MF_E_NOT_FOUND;
  if (FAILED(hr = writer_create(attributes, &me))) return hr;
  me->container = container;
  if (bytes) {
    me->bytes = bytes;
    IMFByteStream_AddRef(bytes);
  } else if (SUCCEEDED(hr = MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, url, &me->bytes))) me->own_bytes = TRUE;
  if (FAILED(hr)) {
    writer_inner_release(me);
    return hr;
  }
  *writer = (IMFSinkWriter *)&me->IMFSinkWriterEx_iface;
  return S_OK;
}
