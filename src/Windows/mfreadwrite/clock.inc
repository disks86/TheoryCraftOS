/* mfreadwrite.dll: the presentation clock a sink writer gives its media sink. Included by mfreadwrite.c.
 *
 * A media sink is started and stopped by the clock it is given (IMFMediaSink::SetPresentationClock: the sink subscribes with AddClockStateSink, and the
 * clock calls its IMFClockStateSink). Windows' clock is mf.dll's MFCreatePresentationClock; the writer needs no more of one than this: a time source
 * (the platform's system time source, whose time runs while the clock does), the list of subscribers, and Start / Stop / Pause, which tell the time
 * source and then every subscriber, on the caller's thread, in the order they subscribed. */

typedef struct WriterClock {
  IMFPresentationClock IMFPresentationClock_iface;
  LONG ref;
  CRITICAL_SECTION cs;
  IMFPresentationTimeSource *source;
  IMFClockStateSink *source_sink;      /* the time source's own state sink */
  IMFClockStateSink **sinks;
  UINT32 sink_count;
  MFCLOCK_STATE state;
} WriterClock;

static WriterClock *clock_of(IMFPresentationClock *iface) { return CONTAINING_RECORD(iface, WriterClock, IMFPresentationClock_iface); }
static HRESULT WINAPI clock_QueryInterface(IMFPresentationClock *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFPresentationClock) || guid_equal(riid, &IID_IMFClock) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFPresentationClock_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI clock_AddRef(IMFPresentationClock *iface) { return (ULONG)InterlockedIncrement(&clock_of(iface)->ref); }
static void clock_set_source(WriterClock *me, IMFPresentationTimeSource *source) {
  if (me->source_sink) IMFClockStateSink_Release(me->source_sink);
  if (me->source) IMFPresentationTimeSource_Release(me->source);
  me->source_sink = NULL;
  if ((me->source = source)) {
    IMFPresentationTimeSource_AddRef(source);
    if (FAILED(IMFPresentationTimeSource_QueryInterface(source, &IID_IMFClockStateSink, (void **)&me->source_sink))) me->source_sink = NULL;
  }
}
static ULONG WINAPI clock_Release(IMFPresentationClock *iface) {
  WriterClock *me = clock_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    clock_set_source(me, NULL);
    for (UINT32 i = 0; i < me->sink_count; ++i) IMFClockStateSink_Release(me->sinks[i]);
    mf_free(me->sinks);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The time source with a reference, or NULL. */
static IMFPresentationTimeSource *clock_source(WriterClock *me) {
  EnterCriticalSection(&me->cs);
  IMFPresentationTimeSource *source = me->source;
  if (source) IMFPresentationTimeSource_AddRef(source);
  LeaveCriticalSection(&me->cs);
  return source;
}
/* The clock's characteristics, times and properties are its time source's. */
static HRESULT WINAPI clock_GetClockCharacteristics(IMFPresentationClock *iface, DWORD *characteristics) {
  IMFPresentationTimeSource *source = clock_source(clock_of(iface));
  if (!source) return MF_E_CLOCK_NO_TIME_SOURCE;
  const HRESULT hr = IMFPresentationTimeSource_GetClockCharacteristics(source, characteristics);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
static HRESULT WINAPI clock_GetCorrelatedTime(IMFPresentationClock *iface, DWORD reserved, LONGLONG *clock_time, MFTIME *system_time) {
  IMFPresentationTimeSource *source = clock_source(clock_of(iface));
  if (!source) return MF_E_CLOCK_NO_TIME_SOURCE;
  const HRESULT hr = IMFPresentationTimeSource_GetCorrelatedTime(source, reserved, clock_time, system_time);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
static HRESULT WINAPI clock_GetContinuityKey(IMFPresentationClock *iface, DWORD *key) {
  if (!key) return E_POINTER;
  *key = 0;
  return S_OK;
}
static HRESULT WINAPI clock_GetState(IMFPresentationClock *iface, DWORD reserved, MFCLOCK_STATE *state) {
  WriterClock *me = clock_of(iface);
  if (!state) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *state = me->state;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI clock_GetProperties(IMFPresentationClock *iface, MFCLOCK_PROPERTIES *properties) {
  IMFPresentationTimeSource *source = clock_source(clock_of(iface));
  if (!source) return MF_E_CLOCK_NO_TIME_SOURCE;
  const HRESULT hr = IMFPresentationTimeSource_GetProperties(source, properties);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
static HRESULT WINAPI clock_SetTimeSource(IMFPresentationClock *iface, IMFPresentationTimeSource *source) {
  WriterClock *me = clock_of(iface);
  if (!source) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  clock_set_source(me, source);
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI clock_GetTimeSource(IMFPresentationClock *iface, IMFPresentationTimeSource **source) {
  if (!source) return E_INVALIDARG;
  *source = clock_source(clock_of(iface));
  return *source ? S_OK : MF_E_CLOCK_NO_TIME_SOURCE;
}
static HRESULT WINAPI clock_GetTime(IMFPresentationClock *iface, MFTIME *time) {
  MFTIME system = 0;
  if (!time) return E_POINTER;
  return clock_GetCorrelatedTime(iface, 0, time, &system);
}
static HRESULT WINAPI clock_AddClockStateSink(IMFPresentationClock *iface, IMFClockStateSink *sink) {
  WriterClock *me = clock_of(iface);
  HRESULT hr = S_OK;
  if (!sink) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  for (UINT32 i = 0; i < me->sink_count; ++i)
    if (me->sinks[i] == sink) hr = E_INVALIDARG;      /* (subscribed already) */
  if (SUCCEEDED(hr)) {
    IMFClockStateSink **grown = mf_realloc_array(me->sinks, (SIZE_T)me->sink_count + 1, sizeof *grown);
    if (!grown) hr = E_OUTOFMEMORY;
    else {
      me->sinks = grown;
      me->sinks[me->sink_count++] = sink;
      IMFClockStateSink_AddRef(sink);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI clock_RemoveClockStateSink(IMFPresentationClock *iface, IMFClockStateSink *sink) {
  WriterClock *me = clock_of(iface);
  IMFClockStateSink *found = NULL;
  if (!sink) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  for (UINT32 i = 0; i < me->sink_count && !found; ++i) {
    if (me->sinks[i] != sink) continue;
    found = me->sinks[i];
    memmove(&me->sinks[i], &me->sinks[i + 1], (me->sink_count - i - 1) * sizeof *me->sinks);
    --me->sink_count;
  }
  LeaveCriticalSection(&me->cs);
  if (found) IMFClockStateSink_Release(found);
  return S_OK;
}
/* A change of state: the time source first, then every subscriber (a copy of the list: a subscriber may unsubscribe while it is told). */
enum { CLOCK_START, CLOCK_STOP, CLOCK_PAUSE };
static HRESULT clock_change(WriterClock *me, int change, LONGLONG offset) {
  IMFClockStateSink **sinks = NULL, *source_sink = NULL;
  UINT32 count = 0;
  HRESULT hr = S_OK;
  const MFTIME now = MFGetSystemTime();
  EnterCriticalSection(&me->cs);
  const MFCLOCK_STATE before = me->state;
  if (!me->source) hr = MF_E_CLOCK_NO_TIME_SOURCE;
  else if (change == CLOCK_PAUSE && before != MFCLOCK_STATE_RUNNING) hr = MF_E_INVALIDREQUEST;
  else if (change == CLOCK_STOP && before == MFCLOCK_STATE_STOPPED) hr = MF_E_CLOCK_STATE_ALREADY_SET;
  else if (me->sink_count && !(sinks = mf_calloc((SIZE_T)me->sink_count * sizeof *sinks))) hr = E_OUTOFMEMORY;
  else {
    for (count = 0; count < me->sink_count; ++count) {
      sinks[count] = me->sinks[count];
      IMFClockStateSink_AddRef(sinks[count]);
    }
    if ((source_sink = me->source_sink)) IMFClockStateSink_AddRef(source_sink);
    me->state = change == CLOCK_START ? MFCLOCK_STATE_RUNNING : change == CLOCK_STOP ? MFCLOCK_STATE_STOPPED : MFCLOCK_STATE_PAUSED;
  }
  LeaveCriticalSection(&me->cs);
  if (FAILED(hr)) return hr;
  /* (a paused clock started "from where it is" is restarted, not started) */
  const BOOL restart = change == CLOCK_START && before == MFCLOCK_STATE_PAUSED && offset == PRESENTATION_CURRENT_POSITION;
  for (UINT32 i = 0; i <= count; ++i) {
    IMFClockStateSink *sink = i ? sinks[i - 1] : source_sink;
    if (!sink) continue;
    if (restart) IMFClockStateSink_OnClockRestart(sink, now);
    else if (change == CLOCK_START) IMFClockStateSink_OnClockStart(sink, now, offset);
    else if (change == CLOCK_STOP) IMFClockStateSink_OnClockStop(sink, now);
    else IMFClockStateSink_OnClockPause(sink, now);
    IMFClockStateSink_Release(sink);
  }
  mf_free(sinks);
  return S_OK;
}
static HRESULT WINAPI clock_Start(IMFPresentationClock *iface, LONGLONG offset) { return clock_change(clock_of(iface), CLOCK_START, offset); }
static HRESULT WINAPI clock_Stop(IMFPresentationClock *iface) { return clock_change(clock_of(iface), CLOCK_STOP, 0); }
static HRESULT WINAPI clock_Pause(IMFPresentationClock *iface) { return clock_change(clock_of(iface), CLOCK_PAUSE, 0); }
static const IMFPresentationClockVtbl clock_vtbl = {
  clock_QueryInterface, clock_AddRef, clock_Release, clock_GetClockCharacteristics, clock_GetCorrelatedTime, clock_GetContinuityKey, clock_GetState,
  clock_GetProperties, clock_SetTimeSource, clock_GetTimeSource, clock_GetTime, clock_AddClockStateSink, clock_RemoveClockStateSink, clock_Start,
  clock_Stop, clock_Pause,
};

/* A stopped clock over the platform's system time source. */
static HRESULT writer_clock_create(IMFPresentationClock **clock) {
  IMFPresentationTimeSource *source = NULL;
  HRESULT hr;
  *clock = NULL;
  WriterClock *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFPresentationClock_iface.lpVtbl = (IMFPresentationClockVtbl *)&clock_vtbl;
  me->ref = 1;
  me->state = MFCLOCK_STATE_INVALID;
  InitializeCriticalSection(&me->cs);
  if (SUCCEEDED(hr = MFCreateSystemTimeSource(&source))) {
    clock_set_source(me, source);
    IMFPresentationTimeSource_Release(source);
    *clock = &me->IMFPresentationClock_iface;
    return S_OK;
  }
  clock_Release(&me->IMFPresentationClock_iface);
  return hr;
}
