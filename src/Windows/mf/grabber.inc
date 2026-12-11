/* mf.dll: the sample grabber sink. Included by mf.c. */

/* ---- MFCreateSampleGrabberSinkActivate: a media sink that gives every sample to the program ----
 * The activation object carries the media type and the program's callback (IMFSampleGrabberSinkCallback, or IMFSampleGrabberSinkCallback2 if the
 * callback answers to it: that one gets the sample's attributes too) and, as attributes the program may set before activating it,
 * MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET (added to each sample's time to find when it is due) and MF_SAMPLEGRABBERSINK_IGNORE_CLOCK.
 *
 * The sink it makes has one stream, number 0, whose media type handler takes the types that have everything the given type says (a type of a major
 * type and a subtype alone lets the topology loader pick the rest). It follows the presentation clock:
 *  - started, it says MEStreamSinkStarted and asks for samples (MEStreamSinkRequestSample) until it has four waiting; each sample waits for its time on
 *    the clock, is given to the callback then, and another one is asked for. With MF_SAMPLEGRABBERSINK_IGNORE_CLOCK a sample goes to the callback the
 *    moment it arrives (the sink is rateless);
 *  - paused, it says MEStreamSinkPaused and what waits keeps waiting; stopped, it says MEStreamSinkStopped and what waits is dropped;
 *  - a marker is answered with MEStreamSinkMarker once every sample placed before it has gone to the callback (at once when none waits), or with the
 *    status E_ABORT when the samples before it are flushed or the sink stops.
 * Every change of the clock's state and rate, the clock itself, and the shutdown are passed on to the callback. */
typedef struct GrabberItem {
  struct GrabberItem *next;
  IMFSample *sample;      /* NULL: a marker */
  PROPVARIANT context;      /* a marker's context value */
} GrabberItem;
enum { kGrabberStopped, kGrabberPaused, kGrabberRunning };
enum { kGrabberQueue = 4 };      /* how many samples it keeps waiting */
typedef struct Grabber {
  IMFMediaSink sink_iface;
  IMFClockStateSink clock_iface;
  IMFMediaEventGenerator events_iface;
  IMFGetService service_iface;
  IMFRateSupport rate_iface;
  IMFStreamSink stream_iface;
  IMFMediaTypeHandler handler_iface;
  IMFAsyncCallback due_callback;
  LONG ref;
  CRITICAL_SECTION cs;
  BOOL shut_down;
  IMFSampleGrabberSinkCallback *callback;
  IMFSampleGrabberSinkCallback2 *callback2;
  IMFMediaType *type, *current_type;
  IMFMediaEventQueue *events, *stream_events;
  IMFPresentationClock *clock;
  IMFTimer *timer;
  IUnknown *timer_key;
  BOOL waiting;      /* the first sample's due callback is on its way */
  GrabberItem *head, *tail;
  DWORD queued, requested;      /* samples waiting; samples asked for that have not arrived */
  int state;
  UINT32 ignore_clock;
  LONGLONG time_offset;
} Grabber;

static HRESULT grabber_sink_query(Grabber *me, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFMediaSink) || guid_equal(riid, &IID_IUnknown)) *out = &me->sink_iface;
  else if (guid_equal(riid, &IID_IMFClockStateSink)) *out = &me->clock_iface;
  else if (guid_equal(riid, &IID_IMFMediaEventGenerator)) *out = &me->events_iface;
  else if (guid_equal(riid, &IID_IMFGetService)) *out = &me->service_iface;
  else if (guid_equal(riid, &IID_IMFRateSupport)) *out = &me->rate_iface;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
/* (the stream is a part of the sink, with the sink's lifetime, but an object of its own to ask for interfaces) */
static HRESULT grabber_stream_query(Grabber *me, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFStreamSink) || guid_equal(riid, &IID_IMFMediaEventGenerator) || guid_equal(riid, &IID_IUnknown)) *out = &me->stream_iface;
  else if (guid_equal(riid, &IID_IMFMediaTypeHandler)) *out = &me->handler_iface;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static void grabber_item_free(GrabberItem *item) {
  if (item->sample) IMFSample_Release(item->sample);
  PropVariantClear(&item->context);
  mf_free(item);
}
static ULONG grabber_release(Grabber *me) {
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    while (me->head) {
      GrabberItem *next = me->head->next;
      grabber_item_free(me->head);
      me->head = next;
    }
    if (me->timer_key) IUnknown_Release(me->timer_key);
    if (me->timer) IMFTimer_Release(me->timer);
    if (me->clock) IMFPresentationClock_Release(me->clock);
    if (me->events) IMFMediaEventQueue_Release(me->events);
    if (me->stream_events) IMFMediaEventQueue_Release(me->stream_events);
    if (me->type) IMFMediaType_Release(me->type);
    if (me->current_type) IMFMediaType_Release(me->current_type);
    if (me->callback2) me->callback2->lpVtbl->Release(me->callback2);
    if (me->callback) IMFSampleGrabberSinkCallback_Release(me->callback);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}

/* ---- The queue of what waits (all with the lock held) ---- */
static void grabber_stream_event(Grabber *me, MediaEventType type, HRESULT status, const PROPVARIANT *value) {
  IMFMediaEventQueue_QueueEventParamVar(me->stream_events, type, &GUID_NULL, status, value);
}
static void grabber_request(Grabber *me) {
  ++me->requested;
  grabber_stream_event(me, MEStreamSinkRequestSample, S_OK, NULL);
}
static GrabberItem *grabber_pop(Grabber *me) {
  GrabberItem *item = me->head;
  if (!(me->head = item->next)) me->tail = NULL;
  item->next = NULL;
  if (item->sample) --me->queued;
  return item;
}
/* The markers at the front have nothing before them any more: each is answered. */
static void grabber_answer_markers(Grabber *me, HRESULT status) {
  while (me->head && !me->head->sample) {
    GrabberItem *item = grabber_pop(me);
    grabber_stream_event(me, MEStreamSinkMarker, status, &item->context);
    grabber_item_free(item);
  }
}
static void grabber_cancel_due(Grabber *me) {
  if (me->timer_key) {
    if (me->timer) IMFTimer_CancelTimer(me->timer, me->timer_key);
    IUnknown_Release(me->timer_key);
    me->timer_key = NULL;
  }
  me->waiting = FALSE;
}
/* Drops the samples that wait; the markers among them are answered with E_ABORT. */
static void grabber_flush(Grabber *me) {
  grabber_cancel_due(me);
  while (me->head) {
    GrabberItem *item = grabber_pop(me);
    if (!item->sample) grabber_stream_event(me, MEStreamSinkMarker, E_ABORT, &item->context);
    grabber_item_free(item);
  }
}
/* Makes the first waiting sample come due: a timer of the clock at the sample's time (with the offset); a clock without timers makes it due at once. */
static HRESULT grabber_schedule(Grabber *me) {
  LONGLONG time = 0;
  HRESULT hr;
  grabber_answer_markers(me, S_OK);
  if (me->waiting || !me->head || me->state != kGrabberRunning) return S_OK;
  IMFSample_GetSampleTime(me->head->sample, &time);
  if (me->timer) hr = IMFTimer_SetTimer(me->timer, 0, time + me->time_offset, &me->due_callback, NULL, &me->timer_key);
  else hr = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &me->due_callback, NULL);
  if (SUCCEEDED(hr)) me->waiting = TRUE;
  else me->timer_key = NULL;
  return hr;
}
/* Gives a sample to the callback: its data as one block, with the major type, the flags, the time and the duration (zero if the sample has none). */
static HRESULT grabber_deliver(Grabber *me, IMFSample *sample) {
  IMFMediaType *type;
  IMFMediaBuffer *buffer = NULL;
  GUID major = GUID_NULL;
  LONGLONG time = 0, duration = 0;
  DWORD flags = 0, size = 0;
  BYTE *data = NULL;
  HRESULT hr;
  EnterCriticalSection(&me->cs);
  { type = me->current_type; IMFMediaType_AddRef(type); }
  LeaveCriticalSection(&me->cs);
  IMFMediaType_GetMajorType(type, &major);
  IMFMediaType_Release(type);
  if (FAILED(hr = IMFSample_GetSampleTime(sample, &time))) return hr;
  if (FAILED(IMFSample_GetSampleDuration(sample, &duration))) duration = 0;
  if (FAILED(IMFSample_GetSampleFlags(sample, &flags))) flags = 0;
  if (FAILED(hr = IMFSample_ConvertToContiguousBuffer(sample, &buffer))) return hr;
  if (SUCCEEDED(hr = IMFMediaBuffer_Lock(buffer, &data, NULL, &size))) {
    if (me->callback2) hr = me->callback2->lpVtbl->OnProcessSampleEx(me->callback2, &major, flags, time, duration, data, size, (IMFAttributes *)sample);
    else hr = IMFSampleGrabberSinkCallback_OnProcessSample(me->callback, &major, flags, time, duration, data, size);
    IMFMediaBuffer_Unlock(buffer);
  }
  IMFMediaBuffer_Release(buffer);
  return hr;
}

/* ---- The first waiting sample is due ---- */
#define DUE(iface) OBJECT_OF(Grabber, due_callback, iface)
static HRESULT WINAPI grabber_due_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) { return callback_query(iface, riid, out); }
static ULONG WINAPI grabber_due_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&DUE(iface)->ref); }
static ULONG WINAPI grabber_due_Release(IMFAsyncCallback *iface) { return grabber_release(DUE(iface)); }
static HRESULT WINAPI grabber_due_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Grabber *me = DUE(iface);
  GrabberItem *item = NULL;
  EnterCriticalSection(&me->cs);
  if (me->waiting) {      /* (not flushed or stopped since it was set) */
    me->waiting = FALSE;
    if (me->timer_key) {
      IUnknown_Release(me->timer_key);
      me->timer_key = NULL;
    }
    if (!me->shut_down && me->state == kGrabberRunning && me->head && me->head->sample) item = grabber_pop(me);
  }
  LeaveCriticalSection(&me->cs);
  if (!item) return S_OK;
  grabber_deliver(me, item->sample);
  grabber_item_free(item);
  EnterCriticalSection(&me->cs);
  if (!me->shut_down && me->state != kGrabberStopped) {
    grabber_schedule(me);
    grabber_request(me);
  }
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static const IMFAsyncCallbackVtbl grabber_due_vtbl = {grabber_due_QueryInterface, grabber_due_AddRef, grabber_due_Release, callback_GetParameters, grabber_due_Invoke};

/* ---- IMFMediaSink ---- */
#define SINK(iface) OBJECT_OF(Grabber, sink_iface, iface)
static HRESULT WINAPI grabber_QueryInterface(IMFMediaSink *iface, REFIID riid, void **out) { return grabber_sink_query(SINK(iface), riid, out); }
static ULONG WINAPI grabber_AddRef(IMFMediaSink *iface) { return (ULONG)InterlockedIncrement(&SINK(iface)->ref); }
static ULONG WINAPI grabber_Release(IMFMediaSink *iface) { return grabber_release(SINK(iface)); }
static HRESULT WINAPI grabber_GetCharacteristics(IMFMediaSink *iface, DWORD *characteristics) {
  Grabber *me = SINK(iface);
  if (!characteristics) return E_POINTER;
  if (me->shut_down) return MF_E_SHUTDOWN;
  *characteristics = MEDIASINK_FIXED_STREAMS | (me->ignore_clock ? MEDIASINK_RATELESS : 0);
  return S_OK;
}
static HRESULT WINAPI grabber_AddStreamSink(IMFMediaSink *iface, DWORD id, IMFMediaType *type, IMFStreamSink **stream) {
  CLEAR_OUT(stream);
  return SINK(iface)->shut_down ? MF_E_SHUTDOWN : MF_E_STREAMSINKS_FIXED;
}
static HRESULT WINAPI grabber_RemoveStreamSink(IMFMediaSink *iface, DWORD id) { return SINK(iface)->shut_down ? MF_E_SHUTDOWN : MF_E_STREAMSINKS_FIXED; }
static HRESULT WINAPI grabber_GetStreamSinkCount(IMFMediaSink *iface, DWORD *count) {
  if (!count) return E_POINTER;
  if (SINK(iface)->shut_down) return MF_E_SHUTDOWN;
  *count = 1;
  return S_OK;
}
static HRESULT grabber_stream(Grabber *me, BOOL exists, HRESULT missing, IMFStreamSink **stream) {
  if (!stream) return E_POINTER;
  *stream = NULL;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (!exists) return missing;
  *stream = &me->stream_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static HRESULT WINAPI grabber_GetStreamSinkByIndex(IMFMediaSink *iface, DWORD index, IMFStreamSink **stream) {
  return grabber_stream(SINK(iface), index == 0, MF_E_INVALIDINDEX, stream);
}
static HRESULT WINAPI grabber_GetStreamSinkById(IMFMediaSink *iface, DWORD id, IMFStreamSink **stream) {
  return grabber_stream(SINK(iface), id == 0, MF_E_INVALIDSTREAMNUMBER, stream);
}
/* The callback hears of the clock first, and may refuse it. The sink then listens to the new clock instead of the old one. */
static HRESULT WINAPI grabber_SetPresentationClock(IMFMediaSink *iface, IMFPresentationClock *clock) {
  Grabber *me = SINK(iface);
  IMFPresentationClock *old_clock;
  IMFTimer *old_timer, *timer = NULL;
  HRESULT hr;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (FAILED(hr = IMFSampleGrabberSinkCallback_OnSetPresentationClock(me->callback, clock))) return hr;
  if (clock) {
    IMFPresentationClock_AddRef(clock);
    if (FAILED(IMFPresentationClock_QueryInterface(clock, &IID_IMFTimer, (void **)&timer))) timer = NULL;
  }
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    hr = MF_E_SHUTDOWN;
    old_clock = clock;
    old_timer = timer;
    clock = NULL;
  } else {
    grabber_cancel_due(me);
    old_clock = me->clock;
    old_timer = me->timer;
    me->clock = clock;
    me->timer = timer;
  }
  LeaveCriticalSection(&me->cs);
  if (old_clock && SUCCEEDED(hr)) IMFPresentationClock_RemoveClockStateSink(old_clock, &me->clock_iface);
  if (clock) IMFPresentationClock_AddClockStateSink(clock, &me->clock_iface);
  if (old_clock) IMFPresentationClock_Release(old_clock);
  if (old_timer) IMFTimer_Release(old_timer);
  if (SUCCEEDED(hr)) {      /* (what waited for the old clock's timer waits for the new clock's) */
    EnterCriticalSection(&me->cs);
    if (!me->shut_down && !me->ignore_clock && me->clock) grabber_schedule(me);
    LeaveCriticalSection(&me->cs);
  }
  return hr;
}
static HRESULT WINAPI grabber_GetPresentationClock(IMFMediaSink *iface, IMFPresentationClock **clock) {
  Grabber *me = SINK(iface);
  HRESULT hr = S_OK;
  if (!clock) return E_POINTER;
  *clock = NULL;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!me->clock) hr = MF_E_NO_CLOCK;
  else { *clock = me->clock; IMFPresentationClock_AddRef(*clock); }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI grabber_Shutdown(IMFMediaSink *iface) {
  Grabber *me = SINK(iface);
  IMFPresentationClock *clock;
  IMFTimer *timer;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  me->shut_down = TRUE;
  grabber_cancel_due(me);
  while (me->head) grabber_item_free(grabber_pop(me));
  clock = me->clock;
  timer = me->timer;
  me->clock = NULL;
  me->timer = NULL;
  LeaveCriticalSection(&me->cs);
  if (clock) {
    IMFPresentationClock_RemoveClockStateSink(clock, &me->clock_iface);
    IMFPresentationClock_Release(clock);
  }
  if (timer) IMFTimer_Release(timer);
  IMFMediaEventQueue_Shutdown(me->stream_events);
  IMFMediaEventQueue_Shutdown(me->events);
  IMFSampleGrabberSinkCallback_OnShutdown(me->callback);
  return S_OK;
}
static const IMFMediaSinkVtbl grabber_vtbl = {
  grabber_QueryInterface, grabber_AddRef, grabber_Release, grabber_GetCharacteristics, grabber_AddStreamSink, grabber_RemoveStreamSink, grabber_GetStreamSinkCount,
  grabber_GetStreamSinkByIndex, grabber_GetStreamSinkById, grabber_SetPresentationClock, grabber_GetPresentationClock, grabber_Shutdown,
};

/* ---- IMFClockStateSink: what the presentation clock tells the sink ---- */
#define CLOCKSINK(iface) OBJECT_OF(Grabber, clock_iface, iface)
static HRESULT WINAPI grabber_clock_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) { return grabber_sink_query(CLOCKSINK(iface), riid, out); }
static ULONG WINAPI grabber_clock_AddRef(IMFClockStateSink *iface) { return (ULONG)InterlockedIncrement(&CLOCKSINK(iface)->ref); }
static ULONG WINAPI grabber_clock_Release(IMFClockStateSink *iface) { return grabber_release(CLOCKSINK(iface)); }
/* Running (again): the stream says so, asks for the samples it is short of, and lets what waits come due. After a start nothing that was asked for
 * before is still on its way (the pipeline starts anew); after a restart it is. */
static HRESULT grabber_run(Grabber *me, BOOL restart) {
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  me->state = kGrabberRunning;
  grabber_stream_event(me, MEStreamSinkStarted, S_OK, NULL);
  if (!restart) me->requested = 0;
  while (me->queued + me->requested < kGrabberQueue) grabber_request(me);
  if (!me->ignore_clock) grabber_schedule(me);
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI grabber_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG offset) {
  Grabber *me = CLOCKSINK(iface);
  const HRESULT hr = grabber_run(me, FALSE);
  return FAILED(hr) ? hr : IMFSampleGrabberSinkCallback_OnClockStart(me->callback, system_time, offset);
}
static HRESULT WINAPI grabber_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) {
  Grabber *me = CLOCKSINK(iface);
  const HRESULT hr = grabber_run(me, TRUE);
  return FAILED(hr) ? hr : IMFSampleGrabberSinkCallback_OnClockRestart(me->callback, system_time);
}
static HRESULT WINAPI grabber_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) {
  Grabber *me = CLOCKSINK(iface);
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  me->state = kGrabberStopped;
  grabber_flush(me);
  me->requested = 0;
  grabber_stream_event(me, MEStreamSinkStopped, S_OK, NULL);
  LeaveCriticalSection(&me->cs);
  return IMFSampleGrabberSinkCallback_OnClockStop(me->callback, system_time);
}
/* (a stopped sink stays stopped: there is nothing to pause) */
static HRESULT WINAPI grabber_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) {
  Grabber *me = CLOCKSINK(iface);
  BOOL paused = FALSE;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  if (me->state != kGrabberStopped) {
    me->state = kGrabberPaused;
    grabber_stream_event(me, MEStreamSinkPaused, S_OK, NULL);
    paused = TRUE;
  }
  LeaveCriticalSection(&me->cs);
  return paused ? IMFSampleGrabberSinkCallback_OnClockPause(me->callback, system_time) : S_OK;
}
static HRESULT WINAPI grabber_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) {
  Grabber *me = CLOCKSINK(iface);
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  grabber_stream_event(me, MEStreamSinkRateChanged, S_OK, NULL);
  LeaveCriticalSection(&me->cs);
  return IMFSampleGrabberSinkCallback_OnClockSetRate(me->callback, system_time, rate);
}
static const IMFClockStateSinkVtbl grabber_clock_vtbl = {
  grabber_clock_QueryInterface, grabber_clock_AddRef, grabber_clock_Release, grabber_OnClockStart, grabber_OnClockStop, grabber_OnClockPause, grabber_OnClockRestart,
  grabber_OnClockSetRate,
};

/* ---- IMFMediaEventGenerator of the sink ---- */
#define EVENTS(iface) OBJECT_OF(Grabber, events_iface, iface)
static HRESULT WINAPI grabber_events_QueryInterface(IMFMediaEventGenerator *iface, REFIID riid, void **out) { return grabber_sink_query(EVENTS(iface), riid, out); }
static ULONG WINAPI grabber_events_AddRef(IMFMediaEventGenerator *iface) { return (ULONG)InterlockedIncrement(&EVENTS(iface)->ref); }
static ULONG WINAPI grabber_events_Release(IMFMediaEventGenerator *iface) { return grabber_release(EVENTS(iface)); }
static HRESULT WINAPI grabber_events_GetEvent(IMFMediaEventGenerator *iface, DWORD flags, IMFMediaEvent **event) {
  return IMFMediaEventQueue_GetEvent(EVENTS(iface)->events, flags, event);
}
static HRESULT WINAPI grabber_events_BeginGetEvent(IMFMediaEventGenerator *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(EVENTS(iface)->events, callback, state);
}
static HRESULT WINAPI grabber_events_EndGetEvent(IMFMediaEventGenerator *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(EVENTS(iface)->events, result, event);
}
static HRESULT WINAPI grabber_events_QueueEvent(IMFMediaEventGenerator *iface, MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(EVENTS(iface)->events, type, extended_type, status, value);
}
static const IMFMediaEventGeneratorVtbl grabber_events_vtbl = {
  grabber_events_QueryInterface, grabber_events_AddRef, grabber_events_Release, grabber_events_GetEvent, grabber_events_BeginGetEvent, grabber_events_EndGetEvent,
  grabber_events_QueueEvent,
};

/* ---- IMFGetService and IMFRateSupport: the sink takes samples at any rate, in either direction ---- */
#define GRABSERVICE(iface) OBJECT_OF(Grabber, service_iface, iface)
static HRESULT WINAPI grabber_service_QueryInterface(IMFGetService *iface, REFIID riid, void **out) { return grabber_sink_query(GRABSERVICE(iface), riid, out); }
static ULONG WINAPI grabber_service_AddRef(IMFGetService *iface) { return (ULONG)InterlockedIncrement(&GRABSERVICE(iface)->ref); }
static ULONG WINAPI grabber_service_Release(IMFGetService *iface) { return grabber_release(GRABSERVICE(iface)); }
static HRESULT WINAPI grabber_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  Grabber *me = GRABSERVICE(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!service || !guid_equal(service, &MF_RATE_CONTROL_SERVICE)) return MF_E_UNSUPPORTED_SERVICE;
  if (!guid_equal(riid, &IID_IMFRateSupport)) return E_NOINTERFACE;
  *out = &me->rate_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static const IMFGetServiceVtbl grabber_service_vtbl = {grabber_service_QueryInterface, grabber_service_AddRef, grabber_service_Release, grabber_GetService};

#define GRABRATE(iface) OBJECT_OF(Grabber, rate_iface, iface)
#define kLargestFloat 3.402823466e+38f
static HRESULT WINAPI grabber_rate_QueryInterface(IMFRateSupport *iface, REFIID riid, void **out) { return grabber_sink_query(GRABRATE(iface), riid, out); }
static ULONG WINAPI grabber_rate_AddRef(IMFRateSupport *iface) { return (ULONG)InterlockedIncrement(&GRABRATE(iface)->ref); }
static ULONG WINAPI grabber_rate_Release(IMFRateSupport *iface) { return grabber_release(GRABRATE(iface)); }
static HRESULT WINAPI grabber_GetSlowestRate(IMFRateSupport *iface, MFRATE_DIRECTION direction, BOOL thin, float *rate) {
  if (!rate) return E_POINTER;
  if (GRABRATE(iface)->shut_down) return MF_E_SHUTDOWN;
  *rate = 0.0f;
  return S_OK;
}
static HRESULT WINAPI grabber_GetFastestRate(IMFRateSupport *iface, MFRATE_DIRECTION direction, BOOL thin, float *rate) {
  if (!rate) return E_POINTER;
  if (GRABRATE(iface)->shut_down) return MF_E_SHUTDOWN;
  *rate = direction == MFRATE_REVERSE ? -kLargestFloat : kLargestFloat;
  return S_OK;
}
static HRESULT WINAPI grabber_IsRateSupported(IMFRateSupport *iface, BOOL thin, float rate, float *nearest) {
  if (GRABRATE(iface)->shut_down) return MF_E_SHUTDOWN;
  if (nearest) *nearest = rate;
  return S_OK;
}
static const IMFRateSupportVtbl grabber_rate_vtbl = {
  grabber_rate_QueryInterface, grabber_rate_AddRef, grabber_rate_Release, grabber_GetSlowestRate, grabber_GetFastestRate, grabber_IsRateSupported,
};

/* ---- IMFStreamSink: the one stream. Once the sink is shut down the stream is gone (MF_E_STREAMSINK_REMOVED) ---- */
#define STREAM(iface) OBJECT_OF(Grabber, stream_iface, iface)
static HRESULT WINAPI grabber_stream_QueryInterface(IMFStreamSink *iface, REFIID riid, void **out) { return grabber_stream_query(STREAM(iface), riid, out); }
static ULONG WINAPI grabber_stream_AddRef(IMFStreamSink *iface) { return (ULONG)InterlockedIncrement(&STREAM(iface)->ref); }
static ULONG WINAPI grabber_stream_Release(IMFStreamSink *iface) { return grabber_release(STREAM(iface)); }
static HRESULT WINAPI grabber_stream_GetEvent(IMFStreamSink *iface, DWORD flags, IMFMediaEvent **event) {
  return IMFMediaEventQueue_GetEvent(STREAM(iface)->stream_events, flags, event);
}
static HRESULT WINAPI grabber_stream_BeginGetEvent(IMFStreamSink *iface, IMFAsyncCallback *callback, IUnknown *state) {
  return IMFMediaEventQueue_BeginGetEvent(STREAM(iface)->stream_events, callback, state);
}
static HRESULT WINAPI grabber_stream_EndGetEvent(IMFStreamSink *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  return IMFMediaEventQueue_EndGetEvent(STREAM(iface)->stream_events, result, event);
}
static HRESULT WINAPI grabber_stream_QueueEvent(IMFStreamSink *iface, MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value) {
  return IMFMediaEventQueue_QueueEventParamVar(STREAM(iface)->stream_events, type, extended_type, status, value);
}
static HRESULT WINAPI grabber_stream_GetMediaSink(IMFStreamSink *iface, IMFMediaSink **sink) {
  Grabber *me = STREAM(iface);
  if (!sink) return E_POINTER;
  *sink = NULL;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  *sink = &me->sink_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static HRESULT WINAPI grabber_stream_GetIdentifier(IMFStreamSink *iface, DWORD *id) {
  if (!id) return E_POINTER;
  if (STREAM(iface)->shut_down) return MF_E_STREAMSINK_REMOVED;
  *id = 0;
  return S_OK;
}
static HRESULT WINAPI grabber_stream_GetMediaTypeHandler(IMFStreamSink *iface, IMFMediaTypeHandler **handler) {
  Grabber *me = STREAM(iface);
  if (!handler) return E_POINTER;
  *handler = NULL;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  *handler = &me->handler_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
/* A sample arrives. It must say its time. Stopped, the sink drops it; with the clock ignored it goes to the callback now (whose result is the
 * answer); otherwise it waits for its time. */
static HRESULT WINAPI grabber_stream_ProcessSample(IMFStreamSink *iface, IMFSample *sample) {
  Grabber *me = STREAM(iface);
  LONGLONG time;
  HRESULT hr = S_OK;
  BOOL deliver = FALSE;
  if (!sample) return S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_STREAMSINK_REMOVED;
  else {
    if (me->requested) --me->requested;
    if (me->state == kGrabberStopped) hr = S_OK;
    else if (FAILED(hr = IMFSample_GetSampleTime(sample, &time))) hr = MF_E_NO_SAMPLE_TIMESTAMP;
    else if (me->ignore_clock) deliver = TRUE;
    else if (!me->clock) hr = MF_E_NO_CLOCK;
    else {
      GrabberItem *item = mf_calloc(sizeof *item);
      if (!item) hr = E_OUTOFMEMORY;
      else {
        { item->sample = sample; IMFSample_AddRef(item->sample); }
        if (me->tail) me->tail->next = item;
        else me->head = item;
        me->tail = item;
        ++me->queued;
        if (FAILED(hr = grabber_schedule(me))) {      /* (the clock would not take the timer: the sample is not kept) */
          GrabberItem **link = &me->head, *previous = NULL;
          while (*link != item) {
            previous = *link;
            link = &(*link)->next;
          }
          *link = NULL;
          me->tail = previous;
          --me->queued;
          grabber_item_free(item);
        }
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  if (deliver) {
    hr = grabber_deliver(me, sample);
    EnterCriticalSection(&me->cs);
    if (!me->shut_down && me->state != kGrabberStopped) grabber_request(me);
    LeaveCriticalSection(&me->cs);
  }
  return hr;
}
/* A marker waits behind the samples that were placed before it. */
static HRESULT WINAPI grabber_stream_PlaceMarker(IMFStreamSink *iface, MFSTREAMSINK_MARKER_TYPE marker, const PROPVARIANT *value, const PROPVARIANT *context) {
  Grabber *me = STREAM(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_STREAMSINK_REMOVED;
  else if (!me->head) grabber_stream_event(me, MEStreamSinkMarker, S_OK, context);
  else {
    GrabberItem *item = mf_calloc(sizeof *item);
    if (!item) hr = E_OUTOFMEMORY;
    else if (context && FAILED(hr = PropVariantCopy(&item->context, context))) mf_free(item);
    else {
      me->tail->next = item;
      me->tail = item;
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI grabber_stream_Flush(IMFStreamSink *iface) {
  Grabber *me = STREAM(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_STREAMSINK_REMOVED;
  else grabber_flush(me);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFStreamSinkVtbl grabber_stream_vtbl = {
  grabber_stream_QueryInterface, grabber_stream_AddRef, grabber_stream_Release, grabber_stream_GetEvent, grabber_stream_BeginGetEvent, grabber_stream_EndGetEvent,
  grabber_stream_QueueEvent, grabber_stream_GetMediaSink, grabber_stream_GetIdentifier, grabber_stream_GetMediaTypeHandler, grabber_stream_ProcessSample,
  grabber_stream_PlaceMarker, grabber_stream_Flush,
};

/* ---- IMFMediaTypeHandler of the stream: the one type it was made for ---- */
#define HANDLER(iface) OBJECT_OF(Grabber, handler_iface, iface)
static HRESULT WINAPI grabber_handler_QueryInterface(IMFMediaTypeHandler *iface, REFIID riid, void **out) { return grabber_stream_query(HANDLER(iface), riid, out); }
static ULONG WINAPI grabber_handler_AddRef(IMFMediaTypeHandler *iface) { return (ULONG)InterlockedIncrement(&HANDLER(iface)->ref); }
static ULONG WINAPI grabber_handler_Release(IMFMediaTypeHandler *iface) { return grabber_release(HANDLER(iface)); }
/* A type is taken if it says everything the sink's type says, in the same words; it may say more. No nearer type is ever proposed. */
static HRESULT WINAPI grabber_handler_IsMediaTypeSupported(IMFMediaTypeHandler *iface, IMFMediaType *type, IMFMediaType **closest) {
  Grabber *me = HANDLER(iface);
  CLEAR_OUT(closest);
  if (!type) return E_POINTER;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  return MFCompareFullToPartialMediaType(type, me->type) ? S_OK : MF_E_INVALIDMEDIATYPE;
}
static HRESULT WINAPI grabber_handler_GetMediaTypeCount(IMFMediaTypeHandler *iface, DWORD *count) {
  if (!count) return E_POINTER;
  if (HANDLER(iface)->shut_down) return MF_E_STREAMSINK_REMOVED;
  *count = 1;
  return S_OK;
}
static HRESULT WINAPI grabber_handler_GetMediaTypeByIndex(IMFMediaTypeHandler *iface, DWORD index, IMFMediaType **type) {
  Grabber *me = HANDLER(iface);
  if (!type) return E_POINTER;
  *type = NULL;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  if (index) return MF_E_NO_MORE_TYPES;
  { *type = me->type; IMFMediaType_AddRef(*type); }
  return S_OK;
}
static HRESULT WINAPI grabber_handler_SetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType *type) {
  Grabber *me = HANDLER(iface);
  IMFMediaType *old;
  if (!type) return E_POINTER;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  if (!MFCompareFullToPartialMediaType(type, me->type)) return MF_E_INVALIDMEDIATYPE;
  IMFMediaType_AddRef(type);
  EnterCriticalSection(&me->cs);
  old = me->current_type;
  me->current_type = type;
  LeaveCriticalSection(&me->cs);
  IMFMediaType_Release(old);
  return S_OK;
}
static HRESULT WINAPI grabber_handler_GetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType **type) {
  Grabber *me = HANDLER(iface);
  if (!type) return E_POINTER;
  *type = NULL;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  EnterCriticalSection(&me->cs);
  { *type = me->current_type; IMFMediaType_AddRef(*type); }
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI grabber_handler_GetMajorType(IMFMediaTypeHandler *iface, GUID *major) {
  Grabber *me = HANDLER(iface);
  IMFMediaType *type;
  if (!major) return E_POINTER;
  if (me->shut_down) return MF_E_STREAMSINK_REMOVED;
  EnterCriticalSection(&me->cs);
  { type = me->current_type; IMFMediaType_AddRef(type); }
  LeaveCriticalSection(&me->cs);
  const HRESULT hr = IMFMediaType_GetMajorType(type, major);
  IMFMediaType_Release(type);
  return hr;
}
static const IMFMediaTypeHandlerVtbl grabber_handler_vtbl = {
  grabber_handler_QueryInterface, grabber_handler_AddRef, grabber_handler_Release, grabber_handler_IsMediaTypeSupported, grabber_handler_GetMediaTypeCount,
  grabber_handler_GetMediaTypeByIndex, grabber_handler_SetCurrentMediaType, grabber_handler_GetCurrentMediaType, grabber_handler_GetMajorType,
};

/* ---- The activation object ---- */
typedef struct GrabberContext {
  IMFMediaType *type;
  IMFSampleGrabberSinkCallback *callback;
} GrabberContext;
static void grabber_context_release(void *pointer) {
  GrabberContext *context = pointer;
  if (!context) return;
  if (context->type) IMFMediaType_Release(context->type);
  if (context->callback) IMFSampleGrabberSinkCallback_Release(context->callback);
  mf_free(context);
}
/* Makes the sink: its type is a copy of the activation object's as it is now, and so are the two settings. */
static HRESULT grabber_make(Activate *activate, IUnknown **object) {
  GrabberContext *context = activate->context;
  UINT64 offset = 0;
  HRESULT hr;
  Grabber *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->sink_iface.lpVtbl = (IMFMediaSinkVtbl *)&grabber_vtbl;
  me->clock_iface.lpVtbl = (IMFClockStateSinkVtbl *)&grabber_clock_vtbl;
  me->events_iface.lpVtbl = (IMFMediaEventGeneratorVtbl *)&grabber_events_vtbl;
  me->service_iface.lpVtbl = (IMFGetServiceVtbl *)&grabber_service_vtbl;
  me->rate_iface.lpVtbl = (IMFRateSupportVtbl *)&grabber_rate_vtbl;
  me->stream_iface.lpVtbl = (IMFStreamSinkVtbl *)&grabber_stream_vtbl;
  me->handler_iface.lpVtbl = (IMFMediaTypeHandlerVtbl *)&grabber_handler_vtbl;
  me->due_callback.lpVtbl = (IMFAsyncCallbackVtbl *)&grabber_due_vtbl;
  me->ref = 1;
  me->state = kGrabberStopped;
  InitializeCriticalSection(&me->cs);
  { me->callback = context->callback; IMFSampleGrabberSinkCallback_AddRef(me->callback); }
  if (FAILED(IMFSampleGrabberSinkCallback_QueryInterface(me->callback, &IID_IMFSampleGrabberSinkCallback2, (void **)&me->callback2))) me->callback2 = NULL;
  if (SUCCEEDED(IMFAttributes_GetUINT64(activate->attributes, &MF_SAMPLEGRABBERSINK_SAMPLE_TIME_OFFSET, &offset))) me->time_offset = (LONGLONG)offset;
  if (FAILED(IMFAttributes_GetUINT32(activate->attributes, &MF_SAMPLEGRABBERSINK_IGNORE_CLOCK, &me->ignore_clock))) me->ignore_clock = 0;
  if (SUCCEEDED(hr = media_type_clone(context->type, &me->type)) && SUCCEEDED(hr = MFCreateEventQueue(&me->events)) &&
      SUCCEEDED(hr = MFCreateEventQueue(&me->stream_events))) {
    { me->current_type = me->type; IMFMediaType_AddRef(me->current_type); }
    *object = (IUnknown *)&me->sink_iface;
    return S_OK;
  }
  grabber_release(me);
  return hr;
}
static void grabber_activate_shutdown(IUnknown *object) {
  IMFMediaSink *sink;
  if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFMediaSink, (void **)&sink))) {
    IMFMediaSink_Shutdown(sink);
    IMFMediaSink_Release(sink);
  }
}
static const ActivateKind grabber_activate_kind = {grabber_make, grabber_activate_shutdown, grabber_context_release};
EXPORT HRESULT WINAPI MFCreateSampleGrabberSinkActivate(IMFMediaType *type, IMFSampleGrabberSinkCallback *callback, IMFActivate **activate) {
  CLEAR_OUT(activate);
  if (!type || !callback || !activate) return E_POINTER;
  GrabberContext *context = mf_calloc(sizeof *context);
  if (!context) return E_OUTOFMEMORY;
  { context->type = type; IMFMediaType_AddRef(context->type); }
  { context->callback = callback; IMFSampleGrabberSinkCallback_AddRef(context->callback); }
  return activate_create(&grabber_activate_kind, context, activate);
}
