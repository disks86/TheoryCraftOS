/* mf.dll: the presentation clock. Included by mf.c. */

/* ---- MFCreatePresentationClock: IMFPresentationClock, IMFRateControl, IMFTimer, IMFShutdown, IMFGetService ----
 * The clock of a presentation has no time of its own: a time source (the audio renderer, the system time source of mfplat.dll, a program's own) counts,
 * and the clock starts, stops and pauses it, and tells everyone else (the media sinks, the session) that it did.
 *
 * A change of state goes to the time source first, at once and on the caller's thread: if the time source refuses, nothing has changed and the caller
 * gets its error. Then the other sinks are told, on the platform's work queue and one after another: all of one change before any of the next, the sinks
 * of one change in the order they were added.
 *
 * A timer waits for a presentation time. It counts only while the clock runs: a timer of a stopped or paused clock is kept and waits again from the
 * next start; a start at another position or a change of rate makes every timer wait anew. The wait is worked out from the clock's time and rate, and
 * checked against the clock when it is over (a time source may run faster or slower than the system's clock). */

typedef struct Clock Clock;
typedef struct ClockTimer {
  IUnknown iface;      /* (the cancellation key) */
  LONG ref;
  struct ClockTimer *next;      /* in the clock's list, which holds a reference */
  BOOL listed;
  IMFAsyncResult *result;      /* the caller's callback and state */
  LONGLONG time;      /* the presentation time to wait for */
  IMFAsyncResult *scheduled;      /* the work item that is on its way, or NULL */
  MFWORKITEM_KEY key;
  BOOL has_key;
} ClockTimer;
enum { kClockStart, kClockStop, kClockPause, kClockRestart, kClockRate };
typedef struct ClockNote {
  struct ClockNote *next;
  IMFClockStateSink *sink;
  int what;
  MFTIME system_time;
  LONGLONG offset;
  float rate;
} ClockNote;
struct Clock {
  IMFPresentationClock clock_iface;
  IMFRateControl rate_iface;
  IMFTimer timer_iface;
  IMFShutdown shutdown_iface;
  IMFGetService service_iface;
  IMFAsyncCallback notify_callback, timer_callback;
  LONG ref;
  CRITICAL_SECTION cs;
  IMFPresentationTimeSource *source;
  IMFClockStateSink *source_sink;
  MFCLOCK_STATE state;
  float rate;
  BOOL shut_down;
  IMFClockStateSink **sinks;
  DWORD sink_count, sink_capacity;
  ClockNote *notes_head, *notes_tail;
  BOOL draining;      /* a work item is delivering the notes */
  ClockTimer *timers;
};

static HRESULT WINAPI clock_timer_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI clock_timer_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&((ClockTimer *)iface)->ref); }
static ULONG WINAPI clock_timer_Release(IUnknown *iface) {
  ClockTimer *me = (ClockTimer *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->result) IMFAsyncResult_Release(me->result);
    if (me->scheduled) IMFAsyncResult_Release(me->scheduled);
    mf_free(me);
  }
  return (ULONG)ref;
}
static const IUnknownVtbl clock_timer_vtbl = {clock_timer_QueryInterface, clock_timer_AddRef, clock_timer_Release};

static HRESULT clock_query(Clock *me, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFPresentationClock) || guid_equal(riid, &IID_IMFClock) || guid_equal(riid, &IID_IUnknown)) *out = &me->clock_iface;
  else if (guid_equal(riid, &IID_IMFRateControl)) *out = &me->rate_iface;
  else if (guid_equal(riid, &IID_IMFTimer)) *out = &me->timer_iface;
  else if (guid_equal(riid, &IID_IMFShutdown)) *out = &me->shutdown_iface;
  else if (guid_equal(riid, &IID_IMFGetService)) *out = &me->service_iface;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static void clock_timer_unschedule(ClockTimer *timer);
/* Everything the clock holds, taken from it under the lock and let go of outside it. */
static void clock_let_go(Clock *me) {
  EnterCriticalSection(&me->cs);
  IMFPresentationTimeSource *source = me->source;
  IMFClockStateSink *source_sink = me->source_sink, **sinks = me->sinks;
  const DWORD sink_count = me->sink_count;
  ClockNote *notes = me->notes_head;
  ClockTimer *timers = me->timers;
  me->source = NULL;
  me->source_sink = NULL;
  me->sinks = NULL;
  me->sink_count = me->sink_capacity = 0;
  me->notes_head = me->notes_tail = NULL;
  me->timers = NULL;
  for (ClockTimer *timer = timers; timer; timer = timer->next) {
    timer->listed = FALSE;
    clock_timer_unschedule(timer);
  }
  LeaveCriticalSection(&me->cs);
  if (source) IMFPresentationTimeSource_Release(source);
  if (source_sink) IMFClockStateSink_Release(source_sink);
  for (DWORD i = 0; i < sink_count; ++i) IMFClockStateSink_Release(sinks[i]);
  mf_free(sinks);
  while (notes) {
    ClockNote *next = notes->next;
    IMFClockStateSink_Release(notes->sink);
    mf_free(notes);
    notes = next;
  }
  while (timers) {
    ClockTimer *next = timers->next;
    IUnknown_Release(&timers->iface);
    timers = next;
  }
}
static ULONG clock_release(Clock *me) {
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    clock_let_go(me);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The time source, with a reference, or the reason there is none to ask. */
static HRESULT clock_source(Clock *me, IMFPresentationTimeSource **source) {
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!me->source) hr = MF_E_CLOCK_NO_TIME_SOURCE;
  else { *source = me->source; IMFPresentationTimeSource_AddRef(*source); }
  LeaveCriticalSection(&me->cs);
  return hr;
}

/* ---- IMFPresentationClock (and the IMFClock in it) ---- */
#define CLOCK(iface) OBJECT_OF(Clock, clock_iface, iface)
static HRESULT WINAPI clock_QueryInterface(IMFPresentationClock *iface, REFIID riid, void **out) { return clock_query(CLOCK(iface), riid, out); }
static ULONG WINAPI clock_AddRef(IMFPresentationClock *iface) { return (ULONG)InterlockedIncrement(&CLOCK(iface)->ref); }
static ULONG WINAPI clock_Release(IMFPresentationClock *iface) { return clock_release(CLOCK(iface)); }
static HRESULT WINAPI clock_GetClockCharacteristics(IMFPresentationClock *iface, DWORD *characteristics) {
  IMFPresentationTimeSource *source;
  HRESULT hr;
  if (!characteristics) return E_POINTER;
  if (FAILED(hr = clock_source(CLOCK(iface), &source))) return hr;
  hr = IMFPresentationTimeSource_GetClockCharacteristics(source, characteristics);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
static HRESULT WINAPI clock_GetCorrelatedTime(IMFPresentationClock *iface, DWORD reserved, LONGLONG *clock_time, MFTIME *system_time) {
  IMFPresentationTimeSource *source;
  HRESULT hr;
  if (!clock_time || !system_time) return E_POINTER;
  if (FAILED(hr = clock_source(CLOCK(iface), &source))) return hr;
  hr = IMFPresentationTimeSource_GetCorrelatedTime(source, reserved, clock_time, system_time);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
/* The presentation clock's time has no breaks of its own to count. */
static HRESULT WINAPI clock_GetContinuityKey(IMFPresentationClock *iface, DWORD *key) {
  if (!key) return E_POINTER;
  *key = 0;
  return CLOCK(iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static HRESULT WINAPI clock_GetState(IMFPresentationClock *iface, DWORD reserved, MFCLOCK_STATE *state) {
  Clock *me = CLOCK(iface);
  HRESULT hr = S_OK;
  if (!state) return E_POINTER;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else *state = me->state;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI clock_GetProperties(IMFPresentationClock *iface, MFCLOCK_PROPERTIES *properties) {
  IMFPresentationTimeSource *source;
  HRESULT hr;
  if (!properties) return E_POINTER;
  if (FAILED(hr = clock_source(CLOCK(iface), &source))) return hr;
  hr = IMFPresentationTimeSource_GetProperties(source, properties);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
/* A time source counts in 100 ns units (anything else the clock could not pass on as presentation time), and listens to the clock's state. */
static HRESULT WINAPI clock_SetTimeSource(IMFPresentationClock *iface, IMFPresentationTimeSource *source) {
  Clock *me = CLOCK(iface);
  IMFClockStateSink *sink = NULL;
  DWORD characteristics = 0;
  HRESULT hr;
  if (!source) return E_INVALIDARG;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (FAILED(hr = IMFPresentationTimeSource_GetClockCharacteristics(source, &characteristics))) return hr;
  if (!(characteristics & MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ)) return MF_E_CLOCK_NOT_SIMPLE;
  if (FAILED(hr = IMFPresentationTimeSource_QueryInterface(source, &IID_IMFClockStateSink, (void **)&sink))) return hr;
  IMFPresentationTimeSource_AddRef(source);
  EnterCriticalSection(&me->cs);
  IMFPresentationTimeSource *old_source = source;
  IMFClockStateSink *old_sink = sink;
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    old_source = me->source;
    old_sink = me->source_sink;
    me->source = source;
    me->source_sink = sink;
  }
  LeaveCriticalSection(&me->cs);
  if (old_source) IMFPresentationTimeSource_Release(old_source);
  if (old_sink) IMFClockStateSink_Release(old_sink);
  return hr;
}
static HRESULT WINAPI clock_GetTimeSource(IMFPresentationClock *iface, IMFPresentationTimeSource **source) {
  if (!source) return E_INVALIDARG;
  *source = NULL;
  return clock_source(CLOCK(iface), source);
}
static HRESULT WINAPI clock_GetTime(IMFPresentationClock *iface, MFTIME *time) {
  IMFPresentationTimeSource *source;
  MFTIME system_time;
  HRESULT hr;
  if (!time) return E_POINTER;
  if (FAILED(hr = clock_source(CLOCK(iface), &source))) return hr;
  hr = IMFPresentationTimeSource_GetCorrelatedTime(source, 0, time, &system_time);
  IMFPresentationTimeSource_Release(source);
  return hr;
}
static HRESULT WINAPI clock_AddClockStateSink(IMFPresentationClock *iface, IMFClockStateSink *sink) {
  Clock *me = CLOCK(iface);
  HRESULT hr = S_OK;
  if (!sink) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  for (DWORD i = 0; i < me->sink_count && SUCCEEDED(hr); ++i)
    if (me->sinks[i] == sink) hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && me->sink_count == me->sink_capacity) {
    const DWORD capacity = me->sink_capacity ? me->sink_capacity * 2 : 4;
    IMFClockStateSink **sinks = mf_realloc_array(me->sinks, capacity, sizeof *sinks);
    if (!sinks) hr = E_OUTOFMEMORY;
    else {
      me->sinks = sinks;
      me->sink_capacity = capacity;
    }
  }
  if (SUCCEEDED(hr)) {
    me->sinks[me->sink_count++] = sink;
    IMFClockStateSink_AddRef(sink);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* (a sink that is not there is not an error; what is already on its way to a removed sink still arrives) */
static HRESULT WINAPI clock_RemoveClockStateSink(IMFPresentationClock *iface, IMFClockStateSink *sink) {
  Clock *me = CLOCK(iface);
  IMFClockStateSink *found = NULL;
  HRESULT hr = S_OK;
  if (!sink) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  for (DWORD i = 0; i < me->sink_count && SUCCEEDED(hr); ++i) {
    if (me->sinks[i] != sink) continue;
    found = sink;
    memmove(&me->sinks[i], &me->sinks[i + 1], (SIZE_T)(me->sink_count - i - 1) * sizeof *me->sinks);
    --me->sink_count;
    break;
  }
  LeaveCriticalSection(&me->cs);
  if (found) IMFClockStateSink_Release(found);
  return hr;
}

static HRESULT clock_tell(IMFClockStateSink *sink, int what, MFTIME system_time, LONGLONG offset, float rate) {
  switch (what) {
    case kClockStart: return IMFClockStateSink_OnClockStart(sink, system_time, offset);
    case kClockStop: return IMFClockStateSink_OnClockStop(sink, system_time);
    case kClockPause: return IMFClockStateSink_OnClockPause(sink, system_time);
    case kClockRestart: return IMFClockStateSink_OnClockRestart(sink, system_time);
    default: return IMFClockStateSink_OnClockSetRate(sink, system_time, rate);
  }
}
/* The clock's time now, or FALSE when there is none to read. The lock is held. */
static BOOL clock_now(Clock *me, LONGLONG *now) {
  MFTIME system_time;
  *now = 0;
  return me->source && SUCCEEDED(IMFPresentationTimeSource_GetCorrelatedTime(me->source, 0, now, &system_time));
}
/* Takes a timer's work item back, if one is on its way. The clock's lock is held. */
static void clock_timer_unschedule(ClockTimer *timer) {
  if (!timer->scheduled) return;
  if (timer->has_key) MFCancelWorkItem(timer->key);
  timer->has_key = FALSE;
  IMFAsyncResult_Release(timer->scheduled);
  timer->scheduled = NULL;
}
/* Makes a timer wait for its time (again): nothing while the clock does not run; a work item at once if the time has come; a scheduled one otherwise.
 * The lock is held. */
static void clock_timer_schedule(Clock *me, ClockTimer *timer) {
  LONGLONG now, wait_ms = 0;
  clock_timer_unschedule(timer);
  if (me->state != MFCLOCK_STATE_RUNNING || me->rate == 0.0f) return;
  if (clock_now(me, &now)) {
    const LONGLONG remaining = me->rate > 0.0f ? timer->time - now : now - timer->time;
    if (remaining > 0) {
      const double speed = me->rate > 0.0f ? me->rate : -me->rate, wait = (double)remaining / (10000.0 * speed);
      wait_ms = wait >= 2147483647.0 ? 2147483647 : (LONGLONG)wait;
      if ((double)wait_ms < wait) ++wait_ms;
    }
  }
  if (FAILED(MFCreateAsyncResult(&timer->iface, &me->timer_callback, NULL, &timer->scheduled))) {
    timer->scheduled = NULL;
    return;
  }
  HRESULT hr;
  if (wait_ms > 0) {
    hr = MFScheduleWorkItemEx(timer->scheduled, -wait_ms, &timer->key);
    timer->has_key = SUCCEEDED(hr);
  } else {
    hr = MFPutWorkItemEx(MFASYNC_CALLBACK_QUEUE_STANDARD, timer->scheduled);
  }
  if (FAILED(hr)) {      /* (the platform is not running: the timer stays, and waits again at the next start) */
    IMFAsyncResult_Release(timer->scheduled);
    timer->scheduled = NULL;
  }
}
/* A change of state or rate: the time source first, then the clock itself, its timers, and a note for every sink. */
static HRESULT clock_change(Clock *me, int command, LONGLONG offset, float rate) {
  static const MFCLOCK_STATE targets[] = {MFCLOCK_STATE_RUNNING, MFCLOCK_STATE_STOPPED, MFCLOCK_STATE_PAUSED};
  HRESULT hr = S_OK;
  BOOL start_draining = FALSE;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!me->source) hr = MF_E_CLOCK_NO_TIME_SOURCE;
  else if (command != kClockRate && me->state == targets[command] && me->state != MFCLOCK_STATE_RUNNING) hr = MF_E_CLOCK_STATE_ALREADY_SET;
  else if (command == kClockPause && me->state == MFCLOCK_STATE_STOPPED) hr = MF_E_INVALIDREQUEST;
  if (SUCCEEDED(hr)) {
    const MFTIME system_time = MFGetSystemTime();
    const int what = command == kClockStart && me->state == MFCLOCK_STATE_PAUSED && offset == PRESENTATION_CURRENT_POSITION ? kClockRestart : command;
    /* (with the lock held: no other change may come between the time source's and the clock's) */
    if (SUCCEEDED(hr = clock_tell(me->source_sink, what, system_time, offset, rate))) {
      const BOOL was_running = me->state == MFCLOCK_STATE_RUNNING;
      if (command == kClockRate) me->rate = rate;
      else me->state = targets[command];
      if (me->state == MFCLOCK_STATE_RUNNING) {
        for (ClockTimer *timer = me->timers; timer; timer = timer->next) clock_timer_schedule(me, timer);
      } else if (was_running) {
        for (ClockTimer *timer = me->timers; timer; timer = timer->next) clock_timer_unschedule(timer);
      }
      for (DWORD i = 0; i < me->sink_count; ++i) {
        ClockNote *note = mf_calloc(sizeof *note);
        if (!note) break;
        { note->sink = me->sinks[i]; IMFClockStateSink_AddRef(note->sink); }
        note->what = what;
        note->system_time = system_time;
        note->offset = offset;
        note->rate = rate;
        if (me->notes_tail) me->notes_tail->next = note;
        else me->notes_head = note;
        me->notes_tail = note;
      }
      if (me->notes_head && !me->draining) me->draining = start_draining = TRUE;
    }
  }
  LeaveCriticalSection(&me->cs);
  if (start_draining && FAILED(MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &me->notify_callback, NULL))) {
    /* (the platform is not running, so nobody can be told: the notes are dropped) */
    EnterCriticalSection(&me->cs);
    ClockNote *notes = me->notes_head;
    me->notes_head = me->notes_tail = NULL;
    me->draining = FALSE;
    LeaveCriticalSection(&me->cs);
    while (notes) {
      ClockNote *next = notes->next;
      IMFClockStateSink_Release(notes->sink);
      mf_free(notes);
      notes = next;
    }
  }
  return hr;
}
static HRESULT WINAPI clock_Start(IMFPresentationClock *iface, LONGLONG offset) { return clock_change(CLOCK(iface), kClockStart, offset, 0.0f); }
static HRESULT WINAPI clock_Stop(IMFPresentationClock *iface) { return clock_change(CLOCK(iface), kClockStop, 0, 0.0f); }
static HRESULT WINAPI clock_Pause(IMFPresentationClock *iface) { return clock_change(CLOCK(iface), kClockPause, 0, 0.0f); }
static const IMFPresentationClockVtbl clock_vtbl = {
  clock_QueryInterface, clock_AddRef, clock_Release, clock_GetClockCharacteristics, clock_GetCorrelatedTime, clock_GetContinuityKey, clock_GetState,
  clock_GetProperties, clock_SetTimeSource, clock_GetTimeSource, clock_GetTime, clock_AddClockStateSink, clock_RemoveClockStateSink, clock_Start, clock_Stop,
  clock_Pause,
};

/* ---- The work items: the sinks' notes, and a timer whose wait is over ---- */
static HRESULT callback_query(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static HRESULT WINAPI callback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }

#define NOTIFY(iface) OBJECT_OF(Clock, notify_callback, iface)
static HRESULT WINAPI clock_notify_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) { return callback_query(iface, riid, out); }
static ULONG WINAPI clock_notify_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&NOTIFY(iface)->ref); }
static ULONG WINAPI clock_notify_Release(IMFAsyncCallback *iface) { return clock_release(NOTIFY(iface)); }
/* Delivers the notes in the order they were made, until there are none; whoever makes the next one starts another work item. */
static HRESULT WINAPI clock_notify_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Clock *me = NOTIFY(iface);
  for (;;) {
    EnterCriticalSection(&me->cs);
    ClockNote *note = me->notes_head;
    if (note) {
      if (!(me->notes_head = note->next)) me->notes_tail = NULL;
    } else {
      me->draining = FALSE;
    }
    LeaveCriticalSection(&me->cs);
    if (!note) break;
    clock_tell(note->sink, note->what, note->system_time, note->offset, note->rate);
    IMFClockStateSink_Release(note->sink);
    mf_free(note);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl clock_notify_vtbl = {clock_notify_QueryInterface, clock_notify_AddRef, clock_notify_Release, callback_GetParameters, clock_notify_Invoke};

#define TIMERS(iface) OBJECT_OF(Clock, timer_callback, iface)
static HRESULT WINAPI clock_fire_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) { return callback_query(iface, riid, out); }
static ULONG WINAPI clock_fire_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&TIMERS(iface)->ref); }
static ULONG WINAPI clock_fire_Release(IMFAsyncCallback *iface) { return clock_release(TIMERS(iface)); }
/* Takes a timer out of the clock's list. The lock is held; the list's reference is the caller's now. */
static void clock_timer_unlist(Clock *me, ClockTimer *timer) {
  for (ClockTimer **link = &me->timers; *link; link = &(*link)->next) {
    if (*link != timer) continue;
    *link = timer->next;
    break;
  }
  timer->next = NULL;
  timer->listed = FALSE;
}
/* A timer's wait is over. If it is still this timer's current wait and the clock has reached the time, the caller's callback runs; if the clock is
 * not there yet, the timer waits for the rest. */
static HRESULT WINAPI clock_fire_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Clock *me = TIMERS(iface);
  IUnknown *object = NULL;
  BOOL fire = FALSE;
  LONGLONG now;
  if (FAILED(IMFAsyncResult_GetObject(result, &object)) || !object) return S_OK;
  ClockTimer *timer = (ClockTimer *)object;
  EnterCriticalSection(&me->cs);
  if (timer->listed && timer->scheduled == result) {
    IMFAsyncResult_Release(timer->scheduled);
    timer->scheduled = NULL;
    timer->has_key = FALSE;
    if (me->state == MFCLOCK_STATE_RUNNING && me->rate != 0.0f) {
      if (!clock_now(me, &now) || (me->rate > 0.0f ? now >= timer->time : now <= timer->time)) {
        clock_timer_unlist(me, timer);
        fire = TRUE;
      } else {
        clock_timer_schedule(me, timer);
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  if (fire) {
    MFInvokeCallback(timer->result);
    IUnknown_Release(&timer->iface);      /* (the list's reference) */
  }
  IUnknown_Release(object);
  return S_OK;
}
static const IMFAsyncCallbackVtbl clock_fire_vtbl = {clock_fire_QueryInterface, clock_fire_AddRef, clock_fire_Release, callback_GetParameters, clock_fire_Invoke};

/* ---- IMFRateControl ---- */
#define RATE(iface) OBJECT_OF(Clock, rate_iface, iface)
static HRESULT WINAPI clock_rate_QueryInterface(IMFRateControl *iface, REFIID riid, void **out) { return clock_query(RATE(iface), riid, out); }
static ULONG WINAPI clock_rate_AddRef(IMFRateControl *iface) { return (ULONG)InterlockedIncrement(&RATE(iface)->ref); }
static ULONG WINAPI clock_rate_Release(IMFRateControl *iface) { return clock_release(RATE(iface)); }
/* The clock does not thin (that is the source's and the decoder's to do). Whether a rate can be had is the time source's to say. */
static HRESULT WINAPI clock_rate_SetRate(IMFRateControl *iface, BOOL thin, float rate) {
  if (thin) return MF_E_THINNING_UNSUPPORTED;
  return clock_change(RATE(iface), kClockRate, 0, rate);
}
static HRESULT WINAPI clock_rate_GetRate(IMFRateControl *iface, BOOL *thin, float *rate) {
  Clock *me = RATE(iface);
  HRESULT hr = S_OK;
  if (!rate) return E_INVALIDARG;
  if (thin) *thin = FALSE;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else *rate = me->rate;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFRateControlVtbl clock_rate_vtbl = {clock_rate_QueryInterface, clock_rate_AddRef, clock_rate_Release, clock_rate_SetRate, clock_rate_GetRate};

/* ---- IMFTimer ---- */
#define TIMER(iface) OBJECT_OF(Clock, timer_iface, iface)
static HRESULT WINAPI clock_timer_iface_QueryInterface(IMFTimer *iface, REFIID riid, void **out) { return clock_query(TIMER(iface), riid, out); }
static ULONG WINAPI clock_timer_iface_AddRef(IMFTimer *iface) { return (ULONG)InterlockedIncrement(&TIMER(iface)->ref); }
static ULONG WINAPI clock_timer_iface_Release(IMFTimer *iface) { return clock_release(TIMER(iface)); }
/* The callback runs once, when the clock reaches `time` (a presentation time, or with MFTIMER_RELATIVE a time from now). */
static HRESULT WINAPI clock_SetTimer(IMFTimer *iface, DWORD flags, LONGLONG time, IMFAsyncCallback *callback, IUnknown *state, IUnknown **key) {
  Clock *me = TIMER(iface);
  LONGLONG now;
  HRESULT hr;
  CLEAR_OUT(key);
  if (!callback) return E_POINTER;
  if (flags & ~(DWORD)MFTIMER_RELATIVE) return E_INVALIDARG;
  ClockTimer *timer = mf_calloc(sizeof *timer);
  if (!timer) return E_OUTOFMEMORY;
  timer->iface.lpVtbl = (IUnknownVtbl *)&clock_timer_vtbl;
  timer->ref = 1;
  if (FAILED(hr = MFCreateAsyncResult(NULL, callback, state, &timer->result))) {
    timer->result = NULL;
    IUnknown_Release(&timer->iface);
    return hr;
  }
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    if (flags & MFTIMER_RELATIVE) {
      clock_now(me, &now);
      time += now;
    }
    timer->time = time;
    timer->listed = TRUE;
    ClockTimer **link = &me->timers;      /* (at the end: timers of one time fire in the order they were set) */
    while (*link) link = &(*link)->next;
    *link = timer;
    if (key) {
      *key = &timer->iface;
      IUnknown_AddRef(&timer->iface);
    }
    clock_timer_schedule(me, timer);
    hr = me->state == MFCLOCK_STATE_STOPPED ? MF_S_CLOCK_STOPPED : S_OK;
  }
  LeaveCriticalSection(&me->cs);
  if (FAILED(hr)) IUnknown_Release(&timer->iface);
  return hr;
}
/* (a key whose timer has fired or was cancelled already is not an error) */
static HRESULT WINAPI clock_CancelTimer(IMFTimer *iface, IUnknown *key) {
  Clock *me = TIMER(iface);
  ClockTimer *found = NULL;
  if (!key) return E_POINTER;
  EnterCriticalSection(&me->cs);
  for (ClockTimer *timer = me->timers; timer && !found; timer = timer->next)
    if (&timer->iface == key) found = timer;
  if (found) {
    clock_timer_unschedule(found);
    clock_timer_unlist(me, found);
  }
  LeaveCriticalSection(&me->cs);
  if (found) IUnknown_Release(&found->iface);
  return S_OK;
}
static const IMFTimerVtbl clock_timer_iface_vtbl = {clock_timer_iface_QueryInterface, clock_timer_iface_AddRef, clock_timer_iface_Release, clock_SetTimer, clock_CancelTimer};

/* ---- IMFShutdown ---- */
#define SHUTDOWN(iface) OBJECT_OF(Clock, shutdown_iface, iface)
static HRESULT WINAPI clock_shutdown_QueryInterface(IMFShutdown *iface, REFIID riid, void **out) { return clock_query(SHUTDOWN(iface), riid, out); }
static ULONG WINAPI clock_shutdown_AddRef(IMFShutdown *iface) { return (ULONG)InterlockedIncrement(&SHUTDOWN(iface)->ref); }
static ULONG WINAPI clock_shutdown_Release(IMFShutdown *iface) { return clock_release(SHUTDOWN(iface)); }
/* The clock lets go of its time source, its sinks and its timers (which never fire), and answers MF_E_SHUTDOWN from then on. */
static HRESULT WINAPI clock_Shutdown(IMFShutdown *iface) {
  Clock *me = SHUTDOWN(iface);
  EnterCriticalSection(&me->cs);
  me->shut_down = TRUE;
  LeaveCriticalSection(&me->cs);
  clock_let_go(me);
  return S_OK;
}
static HRESULT WINAPI clock_GetShutdownStatus(IMFShutdown *iface, MFSHUTDOWN_STATUS *status) {
  if (!status) return E_INVALIDARG;
  if (!SHUTDOWN(iface)->shut_down) return MF_E_INVALIDREQUEST;
  *status = MFSHUTDOWN_COMPLETED;
  return S_OK;
}
static const IMFShutdownVtbl clock_shutdown_vtbl = {clock_shutdown_QueryInterface, clock_shutdown_AddRef, clock_shutdown_Release, clock_Shutdown, clock_GetShutdownStatus};

/* ---- IMFGetService: the rate control is the one service ---- */
#define SERVICE(iface) OBJECT_OF(Clock, service_iface, iface)
static HRESULT WINAPI clock_service_QueryInterface(IMFGetService *iface, REFIID riid, void **out) { return clock_query(SERVICE(iface), riid, out); }
static ULONG WINAPI clock_service_AddRef(IMFGetService *iface) { return (ULONG)InterlockedIncrement(&SERVICE(iface)->ref); }
static ULONG WINAPI clock_service_Release(IMFGetService *iface) { return clock_release(SERVICE(iface)); }
static HRESULT WINAPI clock_GetService(IMFGetService *iface, REFGUID service, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!service || !guid_equal(service, &MF_RATE_CONTROL_SERVICE)) return MF_E_UNSUPPORTED_SERVICE;
  return clock_query(SERVICE(iface), riid, out);
}
static const IMFGetServiceVtbl clock_service_vtbl = {clock_service_QueryInterface, clock_service_AddRef, clock_service_Release, clock_GetService};

EXPORT HRESULT WINAPI MFCreatePresentationClock(IMFPresentationClock **clock) {
  if (!clock) return E_POINTER;
  *clock = NULL;
  Clock *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->clock_iface.lpVtbl = (IMFPresentationClockVtbl *)&clock_vtbl;
  me->rate_iface.lpVtbl = (IMFRateControlVtbl *)&clock_rate_vtbl;
  me->timer_iface.lpVtbl = (IMFTimerVtbl *)&clock_timer_iface_vtbl;
  me->shutdown_iface.lpVtbl = (IMFShutdownVtbl *)&clock_shutdown_vtbl;
  me->service_iface.lpVtbl = (IMFGetServiceVtbl *)&clock_service_vtbl;
  me->notify_callback.lpVtbl = (IMFAsyncCallbackVtbl *)&clock_notify_vtbl;
  me->timer_callback.lpVtbl = (IMFAsyncCallbackVtbl *)&clock_fire_vtbl;
  me->ref = 1;
  me->state = MFCLOCK_STATE_INVALID;
  me->rate = 1.0f;
  InitializeCriticalSection(&me->cs);
  *clock = &me->clock_iface;
  return S_OK;
}
