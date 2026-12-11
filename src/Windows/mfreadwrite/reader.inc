/* mfreadwrite.dll: the source reader. Included by mfreadwrite.c.
 *
 * The reader drives a media source by its events. It subscribes to the source (MENewStream / MEUpdatedStream give it the stream objects, MESourceStarted /
 * MESourceSeeked say that a start or a seek has happened, MENewPresentation brings the next presentation, MEError ends everything) and to every stream
 * (MEMediaSample answers a RequestSample, MEEndOfStream ends the stream, MEStreamTick marks a gap, MEStreamFormatChanged changes the native type). The
 * events arrive on work queue threads of mfplat.dll; what they bring is put, through the stream's chain of transforms (transforms.inc), on the stream's
 * list of things ready to be read. A read takes from that list; when it is empty and the stream has not ended, the read asks the stream for one more
 * sample and waits.
 *
 * Synchronous mode: ReadSample, Flush and SetCurrentPosition wait on the reader's condition variable until the events have brought what they need.
 * Asynchronous mode (MF_SOURCE_READER_ASYNC_CALLBACK): ReadSample and Flush put an operation on a list and return; the operations are completed in
 * order, one thread at a time, by whichever work queue thread finds the first one ready, and the program's callback is called with no lock held.
 *
 * Samples asked for before a Flush are not wanted when they come: each request carries a token with the stream's flush count, which the source hands
 * back on the sample (MFSampleExtension_Token), and a sample with an old count is dropped. After a seek everything that arrives on a stream before its
 * MEStreamSeeked / MEStreamStarted is from before the seek, and is dropped too.
 *
 * The reader holds the source, and the source's event queues hold the reader's callbacks: so the callbacks hold an inner reference, and the last
 * release of the program's references shuts the source down (or, with MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, leaves it running and stops
 * listening), which lets the queues go of the callbacks. */

typedef struct ReadItem {
  struct ReadItem *next;
  IMFSample *sample;      /* (NULL: a stream tick) */
  LONGLONG time;
  DWORD flags;
} ReadItem;

typedef struct Reader Reader;
typedef struct ReaderStream {
  Reader *reader;
  IMFStreamDescriptor *descriptor;
  IMFMediaTypeHandler *handler;      /* the native types, and the one the source delivers */
  DWORD id;
  GUID major;
  BOOL selected;
  IMFMediaStream *stream;      /* (once the source has made it) */
  IMFMediaType *current;      /* what ReadSample gives: the native type, or the output of the last transform */
  Chain chain;
  ReadItem *head, **tail;      /* ready to be read, in order */
  UINT32 requests;      /* samples asked of the source and not yet come */
  LONG generation;      /* counts the flushes: a sample asked for before the last one is dropped */
  BOOL ended;      /* the source said MEEndOfStream (and the transforms were drained) */
  BOOL seeking;      /* a seek was begun and the stream has not said MEStreamSeeked / MEStreamStarted yet */
  DWORD flags;      /* MF_SOURCE_READERF_... for the next read of this stream */
  HRESULT error;
} ReaderStream;

enum { READER_STOPPED, READER_STARTING, READER_STARTED };
enum { OP_READ, OP_FLUSH };
typedef struct ReaderOp {
  struct ReaderOp *next;
  int kind;
  DWORD index, control;
} ReaderOp;

struct Reader {
  IMFSourceReaderEx IMFSourceReaderEx_iface;
  IMFAsyncCallback source_events, stream_events, pump;
  LONG ref;      /* the program's references */
  LONG inner_ref;      /* those, as one, and the callbacks' */
  CRITICAL_SECTION cs;      /* everything below */
  CONDITION_VARIABLE changed;      /* an event has brought something */
  IMFMediaSource *source;
  DWORD characteristics;
  IMFPresentationDescriptor *presentation, *next_presentation;
  ReaderStream *streams;
  DWORD stream_count;
  int state;
  BOOL closed;
  HRESULT error;      /* the source's MEError, or a start that failed: every read fails with it */
  BOOL shutdown_source;
  TransformPolicy policy;
  IMFSourceReaderCallback *callback;      /* asynchronous mode */
  IMFSourceReaderCallback2 *callback2;      /* (the same object, when it has the newer interface: stream errors and changes of the transforms) */
  ReaderOp *ops, **ops_tail;
  UINT32 flushes;      /* flush operations not yet completed (ReadSample is MF_E_NOTACCEPTING meanwhile) */
  BOOL delivering;      /* a thread is completing operations */
};

/* What one read gives. */
typedef struct ReadResult {
  HRESULT hr;
  DWORD index, flags;
  LONGLONG time;
  IMFSample *sample;
} ReadResult;

/* ---- The token of a request ---- */

typedef struct Token {
  IUnknown IUnknown_iface;
  LONG ref;
  LONG generation;
} Token;
static HRESULT WINAPI token_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI token_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Token, IUnknown_iface)->ref); }
static ULONG WINAPI token_Release(IUnknown *iface) {
  Token *me = CONTAINING_RECORD(iface, Token, IUnknown_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) mf_free(me);
  return (ULONG)ref;
}
static const IUnknownVtbl token_vtbl = {token_QueryInterface, token_AddRef, token_Release};

/* ---- Streams ---- */

static void rstream_drop_items(ReaderStream *s) {
  while (s->head) {
    ReadItem *item = s->head;
    s->head = item->next;
    if (item->sample) IMFSample_Release(item->sample);
    mf_free(item);
  }
  s->tail = &s->head;
}
static HRESULT rstream_append(ReaderStream *s, IMFSample *sample, LONGLONG time, DWORD flags) {
  ReadItem *item = mf_calloc(sizeof *item);
  if (!item) return E_OUTOFMEMORY;
  if ((item->sample = sample)) IMFSample_AddRef(sample);
  item->time = time;
  item->flags = flags;
  *s->tail = item;
  s->tail = &item->next;
  return S_OK;
}
/* (the chain's owner: a sample that has passed every transform is ready to be read) */
static HRESULT rstream_output(void *owner, IMFSample *sample) {
  LONGLONG time = 0;
  if (FAILED(IMFSample_GetSampleTime(sample, &time))) time = 0;
  return rstream_append(owner, sample, time, 0);
}
static HRESULT rstream_set_current(ReaderStream *s, IMFMediaType *type) {
  IMFMediaType *copy = NULL;
  const HRESULT hr = type_clone(type, &copy);
  if (FAILED(hr)) return hr;
  if (s->current) IMFMediaType_Release(s->current);
  s->current = copy;
  return S_OK;
}
/* (the last transform has a new output type: it is the stream's, and the next read says so) */
static HRESULT rstream_type_changed(void *owner, IMFMediaType *type) {
  ReaderStream *s = owner;
  const HRESULT hr = rstream_set_current(s, type);
  if (SUCCEEDED(hr)) s->flags |= MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED;
  return hr;
}
static ChainSink rstream_sink(ReaderStream *s) {
  const ChainSink sink = {rstream_output, rstream_type_changed, s};
  return sink;
}
/* Throws away what the stream has ready and what its transforms hold, and disowns the samples asked for. */
static void rstream_flush(ReaderStream *s, BOOL disown) {
  rstream_drop_items(s);
  chain_flush(&s->chain);
  s->requests = 0;
  if (disown) ++s->generation;
}
static void rstream_release(ReaderStream *s) {
  rstream_drop_items(s);
  chain_clear(&s->chain);
  if (s->current) IMFMediaType_Release(s->current);
  if (s->stream) IMFMediaStream_Release(s->stream);
  if (s->handler) IMFMediaTypeHandler_Release(s->handler);
  if (s->descriptor) IMFStreamDescriptor_Release(s->descriptor);
  memset(s, 0, sizeof *s);
}
/* The type the source delivers on a stream: the handler's current one, or - when none is set - its first, which is then set. */
static HRESULT rstream_native_type(ReaderStream *s, IMFMediaType **type) {
  HRESULT hr;
  *type = NULL;
  if (SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(s->handler, type)) && *type) return S_OK;
  *type = NULL;
  if (FAILED(hr = IMFMediaTypeHandler_GetMediaTypeByIndex(s->handler, 0, type))) return hr;
  IMFMediaTypeHandler_SetCurrentMediaType(s->handler, *type);
  return S_OK;
}
/* The streams of a presentation, selected as the presentation selects them, each reading its native type. */
static HRESULT reader_build_streams(Reader *me, IMFPresentationDescriptor *presentation, ReaderStream **streams, DWORD *count) {
  DWORD n = 0;
  HRESULT hr;
  *streams = NULL;
  *count = 0;
  if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorCount(presentation, &n))) return hr;
  ReaderStream *list = mf_realloc_array(NULL, n, sizeof *list);
  if (!list) return E_OUTOFMEMORY;
  memset(list, 0, (SIZE_T)n * sizeof *list);
  for (DWORD i = 0; i < n && SUCCEEDED(hr); ++i) {
    ReaderStream *s = &list[i];
    IMFMediaType *native = NULL;
    s->reader = me;
    s->tail = &s->head;
    if (SUCCEEDED(hr = IMFPresentationDescriptor_GetStreamDescriptorByIndex(presentation, i, &s->selected, &s->descriptor)) &&
        SUCCEEDED(hr = IMFStreamDescriptor_GetStreamIdentifier(s->descriptor, &s->id)) &&
        SUCCEEDED(hr = IMFStreamDescriptor_GetMediaTypeHandler(s->descriptor, &s->handler)) &&
        SUCCEEDED(hr = IMFMediaTypeHandler_GetMajorType(s->handler, &s->major)) && SUCCEEDED(hr = rstream_native_type(s, &native))) {
      hr = rstream_set_current(s, native);
      IMFMediaType_Release(native);
    }
  }
  if (FAILED(hr)) {
    for (DWORD i = 0; i < n; ++i) rstream_release(&list[i]);
    mf_free(list);
    return hr;
  }
  *streams = list;
  *count = n;
  return S_OK;
}
static void reader_free_streams(ReaderStream *streams, DWORD count) {
  for (DWORD i = 0; i < count; ++i) rstream_release(&streams[i]);
  mf_free(streams);
}

/* A stream index of the program as an index into the streams: the first video or audio stream, or the number itself. */
static HRESULT reader_stream_index(const Reader *me, DWORD index, DWORD *resolved) {
  if (index == (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM || index == (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM) {
    const GUID *major = index == (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM ? &MFMediaType_Video : &MFMediaType_Audio;
    for (DWORD i = 0; i < me->stream_count; ++i) {
      if (guid_equal(&me->streams[i].major, major)) {
        *resolved = i;
        return S_OK;
      }
    }
    return MF_E_INVALIDSTREAMNUMBER;
  }
  if (index >= me->stream_count) return MF_E_INVALIDSTREAMNUMBER;
  *resolved = index;
  return S_OK;
}

/* ---- Starting the source and asking it for samples ---- */

static HRESULT reader_start(Reader *me, const PROPVARIANT *position) {
  const int before = me->state;
  me->state = READER_STARTING;
  const HRESULT hr = IMFMediaSource_Start(me->source, me->presentation, &GUID_NULL, position);
  if (FAILED(hr)) me->state = before;
  return hr;
}
static HRESULT reader_start_if_stopped(Reader *me) {
  PROPVARIANT empty;
  if (me->state != READER_STOPPED) return S_OK;
  PropVariantInit(&empty);
  return reader_start(me, &empty);
}
static ChainSink rstream_sink(ReaderStream *s);
/* One more sample of a stream that has nothing ready, once the source runs and has made the stream. TRUE: the stream turned out to be at its end
 * (a source that has said so before - its event went by, say with a seek that failed - only answers MF_E_END_OF_STREAM). */
static BOOL rstream_request(ReaderStream *s) {
  if (s->ended || s->requests || !s->stream || s->seeking || FAILED(s->error) || s->reader->state != READER_STARTED) return FALSE;
  Token *token = mf_calloc(sizeof *token);
  if (token) {
    token->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&token_vtbl;
    token->ref = 1;
    token->generation = s->generation;
  }
  const HRESULT hr = IMFMediaStream_RequestSample(s->stream, token ? &token->IUnknown_iface : NULL);
  if (SUCCEEDED(hr)) ++s->requests;
  else if (hr != MF_E_END_OF_STREAM) s->error = hr;
  else {
    const ChainSink sink = rstream_sink(s);
    const HRESULT drained = chain_drain(&s->chain, &sink);
    if (FAILED(drained)) s->error = drained;
    s->ended = TRUE;
  }
  if (token) token_Release(&token->IUnknown_iface);
  return hr == MF_E_END_OF_STREAM;
}

/* The next presentation of the source takes the place of the one that has ended: its streams, selected as it selects them, and the source started on it. */
static HRESULT reader_adopt_presentation(Reader *me) {
  ReaderStream *streams = NULL;
  DWORD count = 0;
  HRESULT hr = reader_build_streams(me, me->next_presentation, &streams, &count);
  if (FAILED(hr)) return hr;
  reader_free_streams(me->streams, me->stream_count);
  me->streams = streams;
  me->stream_count = count;
  IMFPresentationDescriptor_Release(me->presentation);
  me->presentation = me->next_presentation;
  me->next_presentation = NULL;
  me->state = READER_STOPPED;
  return reader_start_if_stopped(me);
}

/* ---- One read ---- */

static void read_take(ReaderStream *s, DWORD index, ReadResult *result) {
  ReadItem *item = s->head;
  s->head = item->next;
  if (!s->head) s->tail = &s->head;
  result->hr = S_OK;
  result->index = index;
  result->flags = item->flags | s->flags;
  result->time = item->time;
  result->sample = item->sample;
  s->flags = 0;
  mf_free(item);
}
static void read_fail(ReadResult *result, DWORD index, HRESULT hr) {
  result->hr = hr;
  result->index = index;
  result->flags = MF_SOURCE_READERF_ERROR;
  result->time = 0;
  result->sample = NULL;
}
static void read_nothing(ReaderStream *s, DWORD index, DWORD flags, ReadResult *result) {
  result->hr = S_OK;
  result->index = index;
  result->flags = flags | s->flags;
  result->time = 0;
  result->sample = NULL;
  s->flags = 0;
}
/* Tries to complete a read of stream `index` (resolved; MF_SOURCE_READER_ANY_STREAM for whichever selected stream is next). TRUE: `*result` is the
 * outcome. FALSE: nothing is ready; what is missing has been asked for, and an event will bring it. */
static BOOL reader_try_read(Reader *me, DWORD index, DWORD control, ReadResult *result) {
  if (FAILED(me->error)) {
    read_fail(result, index, me->error);
    return TRUE;
  }
  if (index == (DWORD)MF_SOURCE_READER_ANY_STREAM) {
    ReaderStream *best = NULL, *failed = NULL, *first = NULL;
    BOOL all_ended = TRUE;
    for (DWORD i = 0; i < me->stream_count; ++i) {
      ReaderStream *s = &me->streams[i];
      if (!s->selected) continue;
      if (!first) first = s;
      if (s->head && (!best || s->head->time < best->head->time)) best = s;
      if (FAILED(s->error) && !failed) failed = s;
      if (!s->ended) all_ended = FALSE;
    }
    if (!first) {
      read_fail(result, index, MF_E_INVALIDREQUEST);      /* (no stream is selected) */
      return TRUE;
    }
    if (best) {
      read_take(best, (DWORD)(best - me->streams), result);
      return TRUE;
    }
    if (failed) {
      read_fail(result, (DWORD)(failed - me->streams), failed->error);
      return TRUE;
    }
    if (all_ended) {
      if (me->next_presentation) {
        const HRESULT hr = reader_adopt_presentation(me);
        if (FAILED(hr)) read_fail(result, index, hr);
        else {
          result->hr = S_OK;
          result->index = 0;
          result->flags = MF_SOURCE_READERF_NEWSTREAM;
          result->time = 0;
          result->sample = NULL;
        }
        return TRUE;
      }
      read_nothing(first, (DWORD)(first - me->streams), MF_SOURCE_READERF_ENDOFSTREAM, result);
      return TRUE;
    }
    BOOL ended = FALSE;
    for (DWORD i = 0; i < me->stream_count; ++i)
      if (me->streams[i].selected && rstream_request(&me->streams[i])) ended = TRUE;
    /* (a stream that has just been found at its end changes the answer; it is not asked again, so this ends) */
    return ended ? reader_try_read(me, index, control, result) : FALSE;
  }
  ReaderStream *s = &me->streams[index];
  if (!s->selected) {
    read_fail(result, index, MF_E_INVALIDREQUEST);
    return TRUE;
  }
  if (!s->head && (control & MF_SOURCE_READER_CONTROLF_DRAIN) && !s->ended && SUCCEEDED(s->error)) {
    /* (what the transforms hold, without asking the source for more: a sample if they had one, else nothing) */
    const ChainSink sink = rstream_sink(s);
    const HRESULT hr = chain_drain(&s->chain, &sink);
    if (FAILED(hr)) s->error = hr;
    else if (!s->head) {
      read_nothing(s, index, 0, result);
      return TRUE;
    }
  }
  if (s->head) {
    read_take(s, index, result);
    return TRUE;
  }
  if (FAILED(s->error)) {
    read_fail(result, index, s->error);
    return TRUE;
  }
  if (s->ended) {
    if (me->next_presentation) {
      const HRESULT hr = reader_adopt_presentation(me);
      if (FAILED(hr)) read_fail(result, index, hr);
      else {
        result->hr = S_OK;
        result->index = index;
        result->flags = MF_SOURCE_READERF_NEWSTREAM;
        result->time = 0;
        result->sample = NULL;
      }
      return TRUE;
    }
    read_nothing(s, index, MF_SOURCE_READERF_ENDOFSTREAM, result);
    return TRUE;
  }
  if (rstream_request(s)) return reader_try_read(me, index, control, result);
  if (FAILED(s->error)) {
    read_fail(result, index, s->error);
    return TRUE;
  }
  return FALSE;
}

/* ---- Asynchronous mode: the operations ---- */

static void reader_drop_ops(Reader *me, int kind, DWORD index, BOOL all) {
  ReaderOp **link = &me->ops;
  while (*link) {
    ReaderOp *op = *link;
    if (op->kind == kind && (all || op->index == index)) {
      *link = op->next;
      mf_free(op);
    } else link = &op->next;
  }
  me->ops_tail = link;
}
static HRESULT reader_add_op(Reader *me, int kind, DWORD index, DWORD control) {
  ReaderOp *op = mf_calloc(sizeof *op);
  if (!op) return E_OUTOFMEMORY;
  op->kind = kind;
  op->index = index;
  op->control = control;
  *me->ops_tail = op;
  me->ops_tail = &op->next;
  return S_OK;
}
/* Completes the operations that can be, in order; the callback is called with the lock let go. One thread at a time: another that finds something
 * to do leaves it to the one that is at it, which looks again before it stops. */
static void reader_pump(Reader *me) {
  EnterCriticalSection(&me->cs);
  if (me->delivering || !me->callback) {
    LeaveCriticalSection(&me->cs);
    return;
  }
  me->delivering = TRUE;
  IMFSourceReaderCallback *callback = me->callback;
  IMFSourceReaderCallback_AddRef(callback);
  while (me->ops && !me->closed) {
    ReaderOp *op = me->ops;
    ReadResult result;
    if (op->kind == OP_READ && !reader_try_read(me, op->index, op->control, &result)) break;
    me->ops = op->next;
    if (!me->ops) me->ops_tail = &me->ops;
    if (op->kind == OP_FLUSH && me->flushes) --me->flushes;
    LeaveCriticalSection(&me->cs);
    if (op->kind == OP_READ) {
      IMFSourceReaderCallback_OnReadSample(callback, result.hr, result.index, result.flags, result.time, result.sample);
      if (result.sample) IMFSample_Release(result.sample);
    } else IMFSourceReaderCallback_OnFlush(callback, op->index);
    mf_free(op);
    EnterCriticalSection(&me->cs);
  }
  me->delivering = FALSE;
  LeaveCriticalSection(&me->cs);
  IMFSourceReaderCallback_Release(callback);
}

/* ---- The callbacks the source and its streams are given ---- */

static void reader_inner_release(Reader *me) {
  if (InterlockedDecrement(&me->inner_ref)) return;
  reader_free_streams(me->streams, me->stream_count);
  reader_drop_ops(me, OP_READ, 0, TRUE);
  reader_drop_ops(me, OP_FLUSH, 0, TRUE);
  if (me->presentation) IMFPresentationDescriptor_Release(me->presentation);
  if (me->next_presentation) IMFPresentationDescriptor_Release(me->next_presentation);
  if (me->source) IMFMediaSource_Release(me->source);
  if (me->callback) IMFSourceReaderCallback_Release(me->callback);
  if (me->callback2) IMFSourceReaderCallback2_Release(me->callback2);
  if (me->policy.d3d_manager) IUnknown_Release(me->policy.d3d_manager);
  DeleteCriticalSection(&me->cs);
  mf_free(me);
  InterlockedDecrement(&g_objects);
}
static HRESULT WINAPI rcallback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static HRESULT WINAPI rcallback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }

/* The program's callback, to be told of an event (with a reference), or NULL. */
static IMFSourceReaderCallback *reader_event_callback(Reader *me) {
  IMFSourceReaderCallback *callback = me->closed ? NULL : me->callback;
  if (callback) IMFSourceReaderCallback_AddRef(callback);
  return callback;
}

/* -- The source's events -- */

static Reader *reader_of_source_events(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, Reader, source_events); }
static ULONG WINAPI rsource_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&reader_of_source_events(iface)->inner_ref); }
static ULONG WINAPI rsource_Release(IMFAsyncCallback *iface) {
  Reader *me = reader_of_source_events(iface);
  const ULONG left = (ULONG)me->inner_ref - 1;
  reader_inner_release(me);
  return left;
}
/* The source has made (or kept) a stream: the reader's stream with its identifier listens to it. */
static void reader_attach_stream(Reader *me, IMFMediaStream *stream) {
  IMFStreamDescriptor *descriptor = NULL;
  DWORD id = 0;
  if (FAILED(IMFMediaStream_GetStreamDescriptor(stream, &descriptor)) || !descriptor) return;
  const HRESULT hr = IMFStreamDescriptor_GetStreamIdentifier(descriptor, &id);
  IMFStreamDescriptor_Release(descriptor);
  if (FAILED(hr)) return;
  for (DWORD i = 0; i < me->stream_count; ++i) {
    ReaderStream *s = &me->streams[i];
    if (s->id != id || s->stream == stream) continue;
    if (s->stream) IMFMediaStream_Release(s->stream);
    s->stream = stream;
    IMFMediaStream_AddRef(stream);
    if (FAILED(IMFMediaStream_BeginGetEvent(stream, &me->stream_events, (IUnknown *)stream))) s->error = MF_E_INVALIDREQUEST;
    return;
  }
}
static HRESULT WINAPI rsource_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Reader *me = reader_of_source_events(iface);
  IMFSourceReaderCallback *callback = NULL;
  IMFMediaEvent *event = NULL;
  MediaEventType type = MEUnknown;
  HRESULT status = S_OK;
  PROPVARIANT value;
  PropVariantInit(&value);
  EnterCriticalSection(&me->cs);
  /* (a source that was shut down ends the listening here: MF_E_SHUTDOWN) */
  if (FAILED(IMFMediaSource_EndGetEvent(me->source, result, &event)) || !event || me->closed) {
    LeaveCriticalSection(&me->cs);
    if (event) IMFMediaEvent_Release(event);
    return S_OK;
  }
  IMFMediaEvent_GetType(event, &type);
  IMFMediaEvent_GetStatus(event, &status);
  IMFMediaEvent_GetValue(event, &value);
  if (type == MENewStream || type == MEUpdatedStream) {
    IMFMediaStream *stream = NULL;
    if (value.vt == VT_UNKNOWN && value.punkVal && SUCCEEDED(IUnknown_QueryInterface(value.punkVal, &IID_IMFMediaStream, (void **)&stream))) {
      reader_attach_stream(me, stream);
      IMFMediaStream_Release(stream);
    }
  } else if (type == MESourceStarted || type == MESourceSeeked) {
    if (FAILED(status)) me->error = status;
    me->state = READER_STARTED;
  } else if (type == MENewPresentation) {
    IMFPresentationDescriptor *next = NULL;
    if (value.vt == VT_UNKNOWN && value.punkVal && SUCCEEDED(IUnknown_QueryInterface(value.punkVal, &IID_IMFPresentationDescriptor, (void **)&next))) {
      if (me->next_presentation) IMFPresentationDescriptor_Release(me->next_presentation);
      me->next_presentation = next;
    }
  } else if (type == MEError) {
    me->error = FAILED(status) ? status : E_FAIL;
  }
  IMFMediaSource_BeginGetEvent(me->source, &me->source_events, NULL);
  callback = reader_event_callback(me);
  WakeAllConditionVariable(&me->changed);
  LeaveCriticalSection(&me->cs);
  PropVariantClear(&value);
  if (callback) {
    IMFSourceReaderCallback_OnEvent(callback, (DWORD)MF_SOURCE_READER_MEDIASOURCE, event);
    IMFSourceReaderCallback_Release(callback);
    reader_pump(me);
  }
  IMFMediaEvent_Release(event);
  return S_OK;
}
static const IMFAsyncCallbackVtbl rsource_vtbl = {rcallback_QueryInterface, rsource_AddRef, rsource_Release, rcallback_GetParameters, rsource_Invoke};

/* -- A stream's events -- */

static Reader *reader_of_stream_events(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, Reader, stream_events); }
static ULONG WINAPI rstream_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&reader_of_stream_events(iface)->inner_ref); }
static ULONG WINAPI rstream_Release(IMFAsyncCallback *iface) {
  Reader *me = reader_of_stream_events(iface);
  const ULONG left = (ULONG)me->inner_ref - 1;
  reader_inner_release(me);
  return left;
}
/* A sample of the source: through the transforms onto the list, unless nobody wants it any more. */
static void rstream_sample(ReaderStream *s, IMFSample *sample) {
  IUnknown *token = NULL;
  BOOL stale = FALSE;
  if (SUCCEEDED(IMFSample_GetUnknown(sample, &MFSampleExtension_Token, &IID_IUnknown, (void **)&token)) && token) {
    stale = token->lpVtbl == &token_vtbl && CONTAINING_RECORD(token, Token, IUnknown_iface)->generation != s->generation;
    IUnknown_Release(token);
    IMFSample_DeleteItem(sample, &MFSampleExtension_Token);
  }
  if (stale || !s->selected || s->seeking) return;
  if (s->requests) --s->requests;
  const ChainSink sink = rstream_sink(s);
  const HRESULT hr = chain_push(&s->chain, 0, sample, &sink);
  if (FAILED(hr)) s->error = hr;
}
/* The source delivers another type from here on: what the transforms hold is of the old one and is taken out first; then the first transform is given
 * the new type, or - with none - the type is what the reader gives. */
static void rstream_native_changed(ReaderStream *s, IMFMediaType *type) {
  HRESULT hr = S_OK;
  s->flags |= MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED;
  IMFMediaTypeHandler_SetCurrentMediaType(s->handler, type);
  if (s->chain.count) {
    const ChainSink sink = rstream_sink(s);
    if (SUCCEEDED(hr = chain_drain(&s->chain, &sink))) hr = IMFTransform_SetInputType(s->chain.stages[0].transform, 0, type, 0);
  } else if (SUCCEEDED(hr = rstream_set_current(s, type))) s->flags |= MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED;
  if (FAILED(hr)) s->error = hr;
}
static HRESULT WINAPI rstream_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Reader *me = reader_of_stream_events(iface);
  IMFSourceReaderCallback *callback = NULL;
  IMFSourceReaderCallback2 *callback2 = NULL;
  HRESULT failure = S_OK;
  BOOL transforms_changed = FALSE;
  IMFMediaStream *stream = NULL;
  IMFMediaEvent *event = NULL;
  IUnknown *state = NULL;
  MediaEventType type = MEUnknown;
  HRESULT status = S_OK;
  ReaderStream *s = NULL;
  DWORD index = 0;
  PROPVARIANT value;
  PropVariantInit(&value);
  if (FAILED(IMFAsyncResult_GetState(result, &state)) || !state) return S_OK;
  const HRESULT is_stream = IUnknown_QueryInterface(state, &IID_IMFMediaStream, (void **)&stream);
  IUnknown_Release(state);
  if (FAILED(is_stream)) return S_OK;
  EnterCriticalSection(&me->cs);
  if (FAILED(IMFMediaStream_EndGetEvent(stream, result, &event)) || !event || me->closed) goto done;
  for (DWORD i = 0; i < me->stream_count && !s; ++i) {
    if (me->streams[i].stream == stream) {
      s = &me->streams[i];
      index = i;
    }
  }
  if (!s) goto done;      /* (a stream of a presentation that is over) */
  IMFMediaEvent_GetType(event, &type);
  IMFMediaEvent_GetStatus(event, &status);
  IMFMediaEvent_GetValue(event, &value);
  const HRESULT error_before = s->error;
  const DWORD flags_before = s->flags;
  if (type == MEMediaSample) {
    IMFSample *sample = NULL;
    if (value.vt == VT_UNKNOWN && value.punkVal && SUCCEEDED(IUnknown_QueryInterface(value.punkVal, &IID_IMFSample, (void **)&sample))) {
      rstream_sample(s, sample);
      IMFSample_Release(sample);
    }
  } else if (type == MEEndOfStream) {
    if (!s->seeking && !s->ended) {
      const ChainSink sink = rstream_sink(s);
      const HRESULT hr = chain_drain(&s->chain, &sink);
      if (FAILED(hr)) s->error = hr;
      s->ended = TRUE;
      s->requests = 0;
    }
  } else if (type == MEStreamTick) {
    if (!s->seeking && s->selected && FAILED(rstream_append(s, NULL, value.vt == VT_I8 ? value.hVal.QuadPart : 0, MF_SOURCE_READERF_STREAMTICK))) s->error = E_OUTOFMEMORY;
  } else if (type == MEStreamSeeked || type == MEStreamStarted) {
    s->seeking = FALSE;
  } else if (type == MEStreamFormatChanged) {
    IMFMediaType *native = NULL;
    if (value.vt == VT_UNKNOWN && value.punkVal && SUCCEEDED(IUnknown_QueryInterface(value.punkVal, &IID_IMFMediaType, (void **)&native))) {
      rstream_native_changed(s, native);
      IMFMediaType_Release(native);
    }
  } else if (type == MEError) {
    s->error = FAILED(status) ? status : E_FAIL;
  }
  IMFMediaStream_BeginGetEvent(stream, &me->stream_events, (IUnknown *)stream);
  callback = type == MEMediaSample ? NULL : reader_event_callback(me);
  /* (what only the newer callback is told: a stream that has just failed, and transforms that have just changed what they make) */
  if (SUCCEEDED(error_before) && FAILED(s->error)) failure = s->error;
  transforms_changed = s->chain.count && ((s->flags & ~flags_before) & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED);
  if (me->callback2 && !me->closed && (FAILED(failure) || transforms_changed)) {
    callback2 = me->callback2;
    IMFSourceReaderCallback2_AddRef(callback2);
  }
done:
  WakeAllConditionVariable(&me->changed);
  LeaveCriticalSection(&me->cs);
  PropVariantClear(&value);
  if (callback) {
    IMFSourceReaderCallback_OnEvent(callback, index, event);
    IMFSourceReaderCallback_Release(callback);
  }
  if (callback2) {
    if (transforms_changed) IMFSourceReaderCallback2_OnTransformChange(callback2);
    if (FAILED(failure)) IMFSourceReaderCallback2_OnStreamError(callback2, index, failure);
    IMFSourceReaderCallback2_Release(callback2);
  }
  if (s) reader_pump(me);
  if (event) IMFMediaEvent_Release(event);
  IMFMediaStream_Release(stream);
  return S_OK;
}
static const IMFAsyncCallbackVtbl rstream_vtbl = {rcallback_QueryInterface, rstream_AddRef, rstream_Release, rcallback_GetParameters, rstream_Invoke};

/* -- A work item that completes operations (so that ReadSample and Flush never call the program's callback themselves) -- */

static Reader *reader_of_pump(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, Reader, pump); }
static ULONG WINAPI rpump_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&reader_of_pump(iface)->inner_ref); }
static ULONG WINAPI rpump_Release(IMFAsyncCallback *iface) {
  Reader *me = reader_of_pump(iface);
  const ULONG left = (ULONG)me->inner_ref - 1;
  reader_inner_release(me);
  return left;
}
static HRESULT WINAPI rpump_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  reader_pump(reader_of_pump(iface));
  return S_OK;
}
static const IMFAsyncCallbackVtbl rpump_vtbl = {rcallback_QueryInterface, rpump_AddRef, rpump_Release, rcallback_GetParameters, rpump_Invoke};

/* ---- IMFSourceReader ---- */

static Reader *reader_of(IMFSourceReaderEx *iface) { return CONTAINING_RECORD(iface, Reader, IMFSourceReaderEx_iface); }
static HRESULT WINAPI reader_QueryInterface(IMFSourceReaderEx *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFSourceReaderEx) || guid_equal(riid, &IID_IMFSourceReader) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFSourceReaderEx_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI reader_AddRef(IMFSourceReaderEx *iface) { return (ULONG)InterlockedIncrement(&reader_of(iface)->ref); }
static ULONG WINAPI reader_Release(IMFSourceReaderEx *iface) {
  Reader *me = reader_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    /* The end of the reader: nothing more is delivered, and the source is shut down unless the program keeps it. */
    EnterCriticalSection(&me->cs);
    me->closed = TRUE;
    IMFSourceReaderCallback *callback = me->callback;
    me->callback = NULL;
    for (DWORD i = 0; i < me->stream_count; ++i) {
      rstream_drop_items(&me->streams[i]);
      chain_clear(&me->streams[i].chain);
    }
    WakeAllConditionVariable(&me->changed);
    LeaveCriticalSection(&me->cs);
    if (me->shutdown_source) IMFMediaSource_Shutdown(me->source);
    if (callback) IMFSourceReaderCallback_Release(callback);
    reader_inner_release(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI reader_GetStreamSelection(IMFSourceReaderEx *iface, DWORD index, BOOL *selected) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  if (!selected) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) *selected = me->streams[i].selected;
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Selects or deselects one stream or all (MF_SOURCE_READER_ALL_STREAMS). A source that runs is started again with the new selection, from where it is;
 * a deselected stream loses what it had ready. */
static HRESULT WINAPI reader_SetStreamSelection(IMFSourceReaderEx *iface, DWORD index, BOOL selected) {
  Reader *me = reader_of(iface);
  DWORD first = 0, last = 0;
  BOOL changed = FALSE;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SOURCE_READER_ALL_STREAMS) last = me->stream_count;
  else if (SUCCEEDED(hr = reader_stream_index(me, index, &first))) last = first + 1;
  for (DWORD i = first; i < last && SUCCEEDED(hr); ++i) {
    ReaderStream *s = &me->streams[i];
    if (!s->selected == !selected) continue;
    if (FAILED(hr = selected ? IMFPresentationDescriptor_SelectStream(me->presentation, i) : IMFPresentationDescriptor_DeselectStream(me->presentation, i))) break;
    s->selected = !!selected;
    changed = TRUE;
    if (!selected) rstream_flush(s, TRUE);
  }
  if (SUCCEEDED(hr) && changed && me->state != READER_STOPPED) {
    PROPVARIANT empty;
    PropVariantInit(&empty);
    hr = reader_start(me, &empty);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A copy of a native type of the stream by its index, or (MF_SOURCE_READER_CURRENT_TYPE_INDEX) of the one the source delivers. */
static HRESULT WINAPI reader_GetNativeMediaType(IMFSourceReaderEx *iface, DWORD index, DWORD type_index, IMFMediaType **type) {
  Reader *me = reader_of(iface);
  IMFMediaType *native = NULL;
  DWORD i = 0;
  HRESULT hr;
  if (!type) return E_POINTER;
  *type = NULL;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    if (type_index == (DWORD)MF_SOURCE_READER_CURRENT_TYPE_INDEX) hr = rstream_native_type(&me->streams[i], &native);
    else hr = IMFMediaTypeHandler_GetMediaTypeByIndex(me->streams[i].handler, type_index, &native);
    if (SUCCEEDED(hr)) {
      hr = type_clone(native, type);
      IMFMediaType_Release(native);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI reader_GetCurrentMediaType(IMFSourceReaderEx *iface, DWORD index, IMFMediaType **type) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  if (!type) return E_POINTER;
  *type = NULL;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) hr = type_clone(me->streams[i].current, type);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Whether a sample request or a read of the stream is under way (the types cannot be changed under it). */
static BOOL rstream_busy(const Reader *me, DWORD index) {
  if (me->streams[index].requests) return TRUE;
  for (const ReaderOp *op = me->ops; op; op = op->next)
    if (op->kind == OP_READ && (op->index == index || op->index == (DWORD)MF_SOURCE_READER_ANY_STREAM)) return TRUE;
  return FALSE;
}
static BOOL transforms_exist(const GUID *category, IMFMediaType *input, const TransformPolicy *policy) {
  MFT_REGISTER_TYPE_INFO info;
  IMFActivate **activates = NULL;
  UINT32 count = 0;
  memset(&info, 0, sizeof info);
  if (!type_major(input, &info.guidMajorType) || !type_subtype(input, &info.guidSubtype)) return FALSE;
  if (FAILED(MFTEnumEx(*category, policy_enum_flags(policy), &info, NULL, &activates, &count))) return FALSE;
  for (UINT32 i = 0; i < count; ++i) IMFActivate_Release(activates[i]);
  CoTaskMemFree(activates);
  return count != 0;
}
/* The output type of the last stage of a chain. */
static HRESULT chain_output_type(const Chain *chain, IMFMediaType **type) { return stage_output_type(&chain->stages[chain->count - 1], type); }

/* Makes the stream give `type`: a native type that it describes is delivered as it is; otherwise a decoder from the native type to its subtype (and,
 * where converters are allowed, a converter after it or alone: the audio resampler or the video processor) is put between the source and the reader. */
static HRESULT rstream_configure(Reader *me, ReaderStream *s, IMFMediaType *type) {
  IMFMediaType *native = NULL, *output = NULL;
  GUID major, subtype, native_subtype = GUID_NULL;
  Chain chain = {NULL, 0};
  DWORD count = 0;
  HRESULT hr;
  if (!type_major(type, &major) || !guid_equal(&major, &s->major) || !type_subtype(type, &subtype)) return MF_E_INVALIDMEDIATYPE;
  IMFMediaTypeHandler_GetMediaTypeCount(s->handler, &count);
  for (DWORD i = 0; i < count; ++i) {
    if (FAILED(IMFMediaTypeHandler_GetMediaTypeByIndex(s->handler, i, &native)) || !native) continue;
    if (type_within(type, native)) {
      if (SUCCEEDED(hr = IMFMediaTypeHandler_SetCurrentMediaType(s->handler, native)) && SUCCEEDED(hr = rstream_set_current(s, native))) chain_clear(&s->chain);
      IMFMediaType_Release(native);
      return hr;
    }
    IMFMediaType_Release(native);
    native = NULL;
  }
  if (FAILED(hr = rstream_native_type(s, &native))) return hr;
  type_subtype(native, &native_subtype);
  const BOOL video = guid_equal(&major, &MFMediaType_Video);
  const GUID *decoders = video ? &MFT_CATEGORY_VIDEO_DECODER : &MFT_CATEGORY_AUDIO_DECODER;
  const GUID *converters = video ? &MFT_CATEGORY_VIDEO_PROCESSOR : &MFT_CATEGORY_AUDIO_EFFECT;
  const BOOL may_convert = me->policy.converters && (!video || me->policy.video_processing);
  if (guid_equal(&native_subtype, &subtype)) {
    /* (the same coding in another shape: only a converter can make it) */
    hr = may_convert ? chain_add_found(&chain, converters, native, type, FALSE, &me->policy, NULL) : MF_E_INVALIDMEDIATYPE;
    if (FAILED(hr)) hr = MF_E_INVALIDMEDIATYPE;
  } else {
    hr = chain_add_found(&chain, decoders, native, type, FALSE, &me->policy, NULL);
    if (FAILED(hr) && may_convert) {
      /* (a decoder to what it makes of the stream, and a converter from that to what is wanted) */
      IMFMediaType *decoded = NULL;
      chain_clear(&chain);
      if (SUCCEEDED(chain_add_found(&chain, decoders, native, NULL, FALSE, &me->policy, NULL)) && SUCCEEDED(chain_output_type(&chain, &decoded))) {
        hr = chain_add_found(&chain, converters, decoded, type, FALSE, &me->policy, NULL);
        IMFMediaType_Release(decoded);
      }
    }
    /* (no decoder for the stream at all, or decoders that do not make this type) */
    if (FAILED(hr)) hr = transforms_exist(decoders, native, &me->policy) ? MF_E_INVALIDMEDIATYPE : MF_E_TOPO_CODEC_NOT_FOUND;
  }
  if (SUCCEEDED(hr) && SUCCEEDED(hr = chain_output_type(&chain, &output))) {
    hr = rstream_set_current(s, output);
    IMFMediaType_Release(output);
  }
  if (SUCCEEDED(hr)) {
    IMFMediaTypeHandler_SetCurrentMediaType(s->handler, native);
    chain_clear(&s->chain);
    s->chain = chain;
    chain_start(&s->chain);
  } else chain_clear(&chain);
  IMFMediaType_Release(native);
  return hr;
}
static HRESULT WINAPI reader_SetCurrentMediaType(IMFSourceReaderEx *iface, DWORD index, DWORD *reserved, IMFMediaType *type) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  if (reserved) return E_INVALIDARG;
  if (!type) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    if (rstream_busy(me, i)) hr = MF_E_INVALIDREQUEST;
    else hr = rstream_configure(me, &me->streams[i], type);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Seeks (the time format GUID_NULL: 100 ns units, VT_I8). Everything read ahead is thrown away; reads made after it get what follows the new position.
 * In synchronous mode the call returns when the source has said that it has seeked (or failed to). */
static HRESULT WINAPI reader_SetCurrentPosition(IMFSourceReaderEx *iface, REFGUID format, REFPROPVARIANT position) {
  Reader *me = reader_of(iface);
  HRESULT hr = S_OK;
  if (!format || !position) return E_POINTER;
  if (!guid_equal(format, &GUID_NULL)) return MF_E_UNSUPPORTED_TIME_FORMAT;
  if (position->vt != VT_I8) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (!(me->characteristics & MFMEDIASOURCE_CAN_SEEK)) hr = MF_E_INVALIDREQUEST;
  else if (me->flushes) hr = MF_E_NOTACCEPTING;
  else if (FAILED(me->error)) hr = me->error;
  else {
    /* (to forget every stream's end, and to know what arrives from before the seek) */
    for (DWORD i = 0; i < me->stream_count; ++i) {
      ReaderStream *s = &me->streams[i];
      rstream_flush(s, FALSE);
      s->ended = FALSE;
      if (FAILED(s->error)) s->error = S_OK;
      s->seeking = s->stream && s->selected && me->state != READER_STOPPED;
    }
    if (FAILED(hr = reader_start(me, position))) {
      for (DWORD i = 0; i < me->stream_count; ++i) me->streams[i].seeking = FALSE;
    } else if (!me->callback) {
      while (me->state == READER_STARTING && SUCCEEDED(me->error)) SleepConditionVariableCS(&me->changed, &me->cs, INFINITE);
      hr = me->error;
    }
  }
  LeaveCriticalSection(&me->cs);
  if (SUCCEEDED(hr) && me->callback) MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &me->pump, NULL);
  return hr;
}
/* Synchronous mode: waits for the next sample of the stream (or of any selected stream), the end of the stream, or an error. `flags` and `sample` must
 * be given. Asynchronous mode: the four out-parameters must be NULL; the outcome goes to IMFSourceReaderCallback::OnReadSample. */
static HRESULT WINAPI reader_ReadSample(IMFSourceReaderEx *iface, DWORD index, DWORD control, DWORD *actual_index, DWORD *flags, LONGLONG *time, IMFSample **sample) {
  Reader *me = reader_of(iface);
  DWORD resolved = index;
  ReadResult result;
  HRESULT hr = S_OK;
  if (me->callback) {
    if (actual_index || flags || time || sample) return E_INVALIDARG;
  } else {
    if (sample) *sample = NULL;
    if (actual_index) *actual_index = index;
    if (time) *time = 0;
    if (flags) *flags = MF_SOURCE_READERF_ERROR;
    if (!flags || !sample) return E_POINTER;
  }
  EnterCriticalSection(&me->cs);
  if (index != (DWORD)MF_SOURCE_READER_ANY_STREAM) hr = reader_stream_index(me, index, &resolved);
  if (SUCCEEDED(hr) && me->callback) {
    if (me->flushes) hr = MF_E_NOTACCEPTING;
    else if (resolved != (DWORD)MF_SOURCE_READER_ANY_STREAM && !me->streams[resolved].selected) hr = MF_E_INVALIDREQUEST;
    else if (SUCCEEDED(hr = reader_start_if_stopped(me))) hr = reader_add_op(me, OP_READ, resolved, control);
    LeaveCriticalSection(&me->cs);
    if (SUCCEEDED(hr)) hr = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &me->pump, NULL);
    return hr;
  }
  if (SUCCEEDED(hr)) {
    if (resolved != (DWORD)MF_SOURCE_READER_ANY_STREAM && !me->streams[resolved].selected) hr = MF_E_INVALIDREQUEST;
    else hr = reader_start_if_stopped(me);
  }
  if (SUCCEEDED(hr)) {
    while (!reader_try_read(me, resolved, control, &result)) SleepConditionVariableCS(&me->changed, &me->cs, INFINITE);
    hr = result.hr;
    if (actual_index) *actual_index = result.index;
    if (time) *time = result.time;
    *flags = result.flags;
    *sample = result.sample;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Throws away what one stream or all have ready, what their transforms hold, and the samples asked of the source. Asynchronous mode: the reads not yet
 * completed are dropped too, and OnFlush is called when the flush has taken its turn; until then ReadSample is MF_E_NOTACCEPTING. */
static HRESULT WINAPI reader_Flush(IMFSourceReaderEx *iface, DWORD index) {
  Reader *me = reader_of(iface);
  DWORD first = 0, last = 0;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  const BOOL all = index == (DWORD)MF_SOURCE_READER_ALL_STREAMS;
  if (all) last = me->stream_count;
  else if (SUCCEEDED(hr = reader_stream_index(me, index, &first))) last = first + 1;
  if (SUCCEEDED(hr)) {
    for (DWORD i = first; i < last; ++i) rstream_flush(&me->streams[i], TRUE);
    if (me->callback) {
      reader_drop_ops(me, OP_READ, first, all);
      if (!all) reader_drop_ops(me, OP_READ, (DWORD)MF_SOURCE_READER_ANY_STREAM, FALSE);
      if (SUCCEEDED(hr = reader_add_op(me, OP_FLUSH, index, 0))) ++me->flushes;
    }
  }
  LeaveCriticalSection(&me->cs);
  if (SUCCEEDED(hr) && me->callback) hr = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &me->pump, NULL);
  return hr;
}
/* An interface of the media source (MF_SOURCE_READER_MEDIASOURCE) or of the first transform of a stream, by a service or - GUID_NULL - by itself. */
static HRESULT WINAPI reader_GetServiceForStream(IMFSourceReaderEx *iface, DWORD index, REFGUID service, REFIID riid, void **object) {
  Reader *me = reader_of(iface);
  IUnknown *target = NULL;
  DWORD i = 0;
  HRESULT hr = S_OK;
  if (!object) return E_POINTER;
  *object = NULL;
  if (!service || !riid) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SOURCE_READER_MEDIASOURCE) target = (IUnknown *)me->source;
  else if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    if (me->streams[i].chain.count) target = (IUnknown *)me->streams[i].chain.stages[0].transform;
    else hr = E_NOINTERFACE;      /* (a stream read as the source delivers it has no object of its own) */
  }
  if (target) IUnknown_AddRef(target);
  LeaveCriticalSection(&me->cs);
  if (!target) return hr;
  hr = object_service(target, service, riid, object);
  IUnknown_Release(target);
  return hr;
}
/* An attribute of the presentation (MF_SOURCE_READER_MEDIASOURCE: MF_PD_DURATION and the others, and MF_SOURCE_READER_MEDIASOURCE_CHARACTERISTICS, the
 * source's capabilities) or of a stream's descriptor. */
static HRESULT WINAPI reader_GetPresentationAttribute(IMFSourceReaderEx *iface, DWORD index, REFGUID key, PROPVARIANT *value) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  if (!value) return E_POINTER;
  PropVariantInit(value);
  if (!key) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (index == (DWORD)MF_SOURCE_READER_MEDIASOURCE) {
    if (guid_equal(key, &MF_SOURCE_READER_MEDIASOURCE_CHARACTERISTICS)) {
      DWORD characteristics = 0;
      if (SUCCEEDED(hr = IMFMediaSource_GetCharacteristics(me->source, &characteristics))) {
        value->vt = VT_UI4;
        value->ulVal = characteristics;
      }
    } else hr = IMFPresentationDescriptor_GetItem(me->presentation, key, value);
  } else if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) hr = IMFStreamDescriptor_GetItem(me->streams[i].descriptor, key, value);
  LeaveCriticalSection(&me->cs);
  return hr;
}

/* ---- IMFSourceReaderEx ---- */

/* Changes the type the source delivers on a stream to another of its native types. The transforms are given it as their input; if the first does not
 * take it they are all taken out, and the stream gives the native type (the flags say which of these happened). */
static HRESULT WINAPI reader_SetNativeMediaType(IMFSourceReaderEx *iface, DWORD index, IMFMediaType *type, DWORD *flags) {
  Reader *me = reader_of(iface);
  DWORD i = 0, changed = 0;
  HRESULT hr;
  if (flags) *flags = 0;
  if (!type) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    ReaderStream *s = &me->streams[i];
    if (rstream_busy(me, i)) hr = MF_E_INVALIDREQUEST;
    else if (FAILED(IMFMediaTypeHandler_IsMediaTypeSupported(s->handler, type, NULL))) hr = MF_E_INVALIDMEDIATYPE;
    else if (SUCCEEDED(hr = IMFMediaTypeHandler_SetCurrentMediaType(s->handler, type))) {
      if (s->chain.count) {
        chain_flush(&s->chain);
        if (FAILED(IMFTransform_SetInputType(s->chain.stages[0].transform, 0, type, 0))) {
          chain_clear(&s->chain);
          changed |= MF_SOURCE_READERF_ALLEFFECTSREMOVED;
        }
      }
      if (!s->chain.count && !types_agree(s->current, type) && SUCCEEDED(hr = rstream_set_current(s, type))) changed |= MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED;
      else if (!s->chain.count && (changed & MF_SOURCE_READERF_ALLEFFECTSREMOVED) && SUCCEEDED(hr = rstream_set_current(s, type))) {
        changed |= MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED;
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  if (flags && SUCCEEDED(hr)) *flags = changed;
  return hr;
}
/* Puts a transform of the program (an IMFTransform, or an IMFActivate that makes one) after the stream's last transform: its input is the stream's
 * current type, its output the same type if it will make it, else the first it offers; that becomes the stream's current type. */
static HRESULT WINAPI reader_AddTransformForStream(IMFSourceReaderEx *iface, DWORD index, IUnknown *object) {
  Reader *me = reader_of(iface);
  IMFTransform *transform = NULL;
  IMFActivate *activate = NULL;
  IMFMediaType *output = NULL;
  Stage stage;
  DWORD i = 0;
  HRESULT hr;
  if (!object) return E_POINTER;
  if (FAILED(IUnknown_QueryInterface(object, &IID_IMFTransform, (void **)&transform))) {
    transform = NULL;
    if (FAILED(IUnknown_QueryInterface(object, &IID_IMFActivate, (void **)&activate))) return E_INVALIDARG;
    hr = IMFActivate_ActivateObject(activate, &IID_IMFTransform, (void **)&transform);
    if (FAILED(hr) || !transform) {
      IMFActivate_Release(activate);
      return FAILED(hr) ? hr : E_INVALIDARG;
    }
  }
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    ReaderStream *s = &me->streams[i];
    const GUID *category = guid_equal(&s->major, &MFMediaType_Video) ? &MFT_CATEGORY_VIDEO_EFFECT : &MFT_CATEGORY_AUDIO_EFFECT;
    if (rstream_busy(me, i)) hr = MF_E_INVALIDREQUEST;
    else {
      hr = stage_init(&stage, transform, activate, category, &me->policy);
      transform = NULL;      /* (the stage's now, or released with it) */
    }
    if (SUCCEEDED(hr)) {
      stage.added = TRUE;
      if (FAILED(transform_connect(stage.transform, s->current, s->current, FALSE)) && FAILED(transform_connect(stage.transform, s->current, NULL, FALSE))) {
        /* (a transform the program gave is not shut down for not fitting) */
        if (stage.activate) IMFActivate_Release(stage.activate);
        stage.activate = NULL;
        stage_release(&stage);
        hr = MF_E_INVALIDMEDIATYPE;
      } else if (SUCCEEDED(hr = stage_output_type(&stage, &output))) {
        IMFTransform *started = stage.transform;
        if (SUCCEEDED(hr = chain_append(&s->chain, &stage)) && SUCCEEDED(hr = rstream_set_current(s, output))) {
          IMFTransform_ProcessMessage(started, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
          IMFTransform_ProcessMessage(started, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        }
        IMFMediaType_Release(output);
      } else stage_release(&stage);
    }
  }
  LeaveCriticalSection(&me->cs);
  if (transform) IMFTransform_Release(transform);
  if (activate) IMFActivate_Release(activate);
  return hr;
}
/* Takes out the transforms the program added (the decoder and converter the reader put in stay); the stream gives what is left's output again. */
static HRESULT WINAPI reader_RemoveAllTransformsForStream(IMFSourceReaderEx *iface, DWORD index) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    ReaderStream *s = &me->streams[i];
    UINT32 keep = 0;
    while (keep < s->chain.count && !s->chain.stages[keep].added) ++keep;
    if (rstream_busy(me, i)) hr = MF_E_INVALIDREQUEST;
    else if (keep < s->chain.count) {
      IMFMediaType *type = NULL;
      chain_truncate(&s->chain, keep);
      if (SUCCEEDED(hr = keep ? chain_output_type(&s->chain, &type) : rstream_native_type(s, &type))) {
        hr = rstream_set_current(s, type);
        IMFMediaType_Release(type);
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The stream's transforms in order, with the category each was found in (or the effect category, for one the program added). */
static HRESULT WINAPI reader_GetTransformForStream(IMFSourceReaderEx *iface, DWORD index, DWORD transform_index, GUID *category, IMFTransform **transform) {
  Reader *me = reader_of(iface);
  DWORD i = 0;
  HRESULT hr;
  if (!transform) return E_POINTER;
  *transform = NULL;
  EnterCriticalSection(&me->cs);
  if (SUCCEEDED(hr = reader_stream_index(me, index, &i))) {
    const Chain *chain = &me->streams[i].chain;
    if (transform_index >= chain->count) hr = MF_E_INVALIDINDEX;
    else {
      if (category) *category = chain->stages[transform_index].category;
      *transform = chain->stages[transform_index].transform;
      IMFTransform_AddRef(*transform);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFSourceReaderExVtbl reader_vtbl = {
  reader_QueryInterface, reader_AddRef, reader_Release, reader_GetStreamSelection, reader_SetStreamSelection, reader_GetNativeMediaType,
  reader_GetCurrentMediaType, reader_SetCurrentMediaType, reader_SetCurrentPosition, reader_ReadSample, reader_Flush, reader_GetServiceForStream,
  reader_GetPresentationAttribute, reader_SetNativeMediaType, reader_AddTransformForStream, reader_RemoveAllTransformsForStream, reader_GetTransformForStream,
};

/* ---- Making a reader ---- */

/* `owned`: the reader made the source itself (from a URL or a byte stream), so nobody else can shut it down. */
static HRESULT reader_create(IMFMediaSource *source, IMFAttributes *attributes, BOOL owned, IMFSourceReader **reader) {
  IUnknown *unknown = NULL;
  HRESULT hr;
  Reader *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFSourceReaderEx_iface.lpVtbl = (IMFSourceReaderExVtbl *)&reader_vtbl;
  me->source_events.lpVtbl = (IMFAsyncCallbackVtbl *)&rsource_vtbl;
  me->stream_events.lpVtbl = (IMFAsyncCallbackVtbl *)&rstream_vtbl;
  me->pump.lpVtbl = (IMFAsyncCallbackVtbl *)&rpump_vtbl;
  me->ref = 1;
  me->inner_ref = 1;
  me->ops_tail = &me->ops;
  me->state = READER_STOPPED;
  InitializeCriticalSection(&me->cs);
  InitializeConditionVariable(&me->changed);
  InterlockedIncrement(&g_objects);
  me->source = source;
  IMFMediaSource_AddRef(source);
  /* (a reader that fails to be made leaves a source that is not its own as it was) */
  me->shutdown_source = owned;
  me->policy.converters = TRUE;
  if (attributes) {
    if (SUCCEEDED(IMFAttributes_GetUnknown(attributes, &MF_SOURCE_READER_ASYNC_CALLBACK, &IID_IUnknown, (void **)&unknown)) && unknown) {
      hr = IUnknown_QueryInterface(unknown, &IID_IMFSourceReaderCallback, (void **)&me->callback);
      if (SUCCEEDED(hr) && FAILED(IUnknown_QueryInterface(unknown, &IID_IMFSourceReaderCallback2, (void **)&me->callback2))) me->callback2 = NULL;
      IUnknown_Release(unknown);
      if (FAILED(hr)) goto failed;
    }
    me->policy.hardware = attribute_u32(attributes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 0) != 0;
    me->policy.converters = !attribute_u32(attributes, &MF_READWRITE_DISABLE_CONVERTERS, 0);
    me->policy.low_latency = attribute_u32(attributes, &MF_LOW_LATENCY, 0) != 0;
    if (!attribute_u32(attributes, &MF_SOURCE_READER_DISABLE_DXVA, 0) &&
        FAILED(IMFAttributes_GetUnknown(attributes, &MF_SOURCE_READER_D3D_MANAGER, &IID_IUnknown, (void **)&me->policy.d3d_manager))) {
      me->policy.d3d_manager = NULL;
    }
    /* (the plain video processing is the software one, which a Direct3D device manager rules out; the advanced one works with it) */
    me->policy.video_processing = attribute_u32(attributes, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, 0) ||
                                  (attribute_u32(attributes, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, 0) && !me->policy.d3d_manager);
  }
  if (FAILED(hr = IMFMediaSource_GetCharacteristics(source, &me->characteristics))) goto failed;
  if (FAILED(hr = IMFMediaSource_CreatePresentationDescriptor(source, &me->presentation))) goto failed;
  if (FAILED(hr = reader_build_streams(me, me->presentation, &me->streams, &me->stream_count))) goto failed;
  if (FAILED(hr = IMFMediaSource_BeginGetEvent(source, &me->source_events, NULL))) goto failed;
  me->shutdown_source = owned || !attribute_u32(attributes, &MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, 0);
  *reader = (IMFSourceReader *)&me->IMFSourceReaderEx_iface;
  return S_OK;
failed:
  reader_Release(&me->IMFSourceReaderEx_iface);
  return hr;
}

EXPORT HRESULT WINAPI MFCreateSourceReaderFromMediaSource(IMFMediaSource *source, IMFAttributes *attributes, IMFSourceReader **reader) {
  if (!reader) return E_POINTER;
  *reader = NULL;
  if (!source) return E_POINTER;
  return reader_create(source, attributes, FALSE, reader);
}
/* The properties a media source is made with (MF_SOURCE_READER_MEDIASOURCE_CONFIG), with a reference, or NULL. */
static IPropertyStore *reader_source_config(IMFAttributes *attributes) {
  IPropertyStore *config = NULL;
  if (!attributes || FAILED(IMFAttributes_GetUnknown(attributes, &MF_SOURCE_READER_MEDIASOURCE_CONFIG, &IID_IPropertyStore, (void **)&config))) return NULL;
  return config;
}
static HRESULT reader_from_resolved(HRESULT resolved, IUnknown *object, IMFAttributes *attributes, IMFSourceReader **reader) {
  IMFMediaSource *source = NULL;
  HRESULT hr = resolved;
  if (SUCCEEDED(hr) && SUCCEEDED(hr = IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)&source))) {
    if (FAILED(hr = reader_create(source, attributes, TRUE, reader))) IMFMediaSource_Shutdown(source);
    IMFMediaSource_Release(source);
  }
  if (object) IUnknown_Release(object);
  return hr;
}
/* The source resolver makes the media source of the URL; the reader shuts it down when it is released. */
EXPORT HRESULT WINAPI MFCreateSourceReaderFromURL(LPCWSTR url, IMFAttributes *attributes, IMFSourceReader **reader) {
  IMFSourceResolver *resolver = NULL;
  MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
  IUnknown *object = NULL;
  HRESULT hr;
  if (!reader) return E_POINTER;
  *reader = NULL;
  if (!url) return E_INVALIDARG;
  if (FAILED(hr = MFCreateSourceResolver(&resolver))) return hr;
  IPropertyStore *config = reader_source_config(attributes);
  hr = IMFSourceResolver_CreateObjectFromURL(resolver, url, MF_RESOLUTION_MEDIASOURCE, config, &type, &object);
  if (config) IPropertyStore_Release(config);
  IMFSourceResolver_Release(resolver);
  return reader_from_resolved(hr, object, attributes, reader);
}
/* The same for a byte stream, whose name (MF_BYTESTREAM_ORIGIN_NAME) and MIME type say which handler to ask first; the others are asked after it. */
EXPORT HRESULT WINAPI MFCreateSourceReaderFromByteStream(IMFByteStream *stream, IMFAttributes *attributes, IMFSourceReader **reader) {
  IMFSourceResolver *resolver = NULL;
  IMFAttributes *stream_attributes = NULL;
  MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
  IUnknown *object = NULL;
  WCHAR *name = NULL;
  UINT32 length = 0;
  HRESULT hr;
  if (!reader) return E_POINTER;
  *reader = NULL;
  if (!stream) return E_POINTER;
  if (FAILED(hr = MFCreateSourceResolver(&resolver))) return hr;
  if (SUCCEEDED(IMFByteStream_QueryInterface(stream, &IID_IMFAttributes, (void **)&stream_attributes)) && stream_attributes) {
    if (FAILED(IMFAttributes_GetAllocatedString(stream_attributes, &MF_BYTESTREAM_ORIGIN_NAME, &name, &length))) name = NULL;
    IMFAttributes_Release(stream_attributes);
  }
  IPropertyStore *config = reader_source_config(attributes);
  hr = IMFSourceResolver_CreateObjectFromByteStream(resolver, stream, name,
                                                    MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE, config, &type,
                                                    &object);
  if (config) IPropertyStore_Release(config);
  CoTaskMemFree(name);
  IMFSourceResolver_Release(resolver);
  return reader_from_resolved(hr, object, attributes, reader);
}
