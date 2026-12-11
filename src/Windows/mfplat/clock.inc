/* mfplat.dll: the system time source (MFCreateSystemTimeSource). Included by mfplat.c.
 *
 * A presentation time source over the system clock (MFGetSystemTime): IMFPresentationTimeSource (and IMFClock), and IMFClockStateSink, through which the
 * presentation clock it is given to starts, stops, pauses and restarts it and changes its rate.
 *  - Its time, while it runs, is `offset + rate * system time`; stopped or paused it stands at `offset`. The transitions move `offset` so that the time is
 *    continuous: a start at a position makes the time that position at the start's system time, a pause keeps the time it had, a restart goes on from there,
 *    a stop puts it back to zero, a change of rate keeps the time and changes its speed.
 *  - The transitions that are allowed are those of Windows' time source: a start from any state; a stop from any state; a pause while it runs (or before
 *    anything was done); a restart from a pause (or before anything was done). Any other answers MF_E_INVALIDREQUEST and changes nothing.
 *  - The clock under it (GetUnderlyingClock) is the system clock itself: always running, its time the system time. */

typedef struct SystemClock {
  IMFClock IMFClock_iface;
  LONG ref;
} SystemClock;
typedef struct TimeSource {
  IMFPresentationTimeSource IMFPresentationTimeSource_iface;
  IMFClockStateSink IMFClockStateSink_iface;
  LONG ref;
  CRITICAL_SECTION cs;
  MFCLOCK_STATE state;
  LONGLONG offset;
  float rate;
  IMFClock *clock;      /* the system clock */
} TimeSource;

#ifndef MFCLOCK_FREQUENCY_HNS
#define MFCLOCK_FREQUENCY_HNS 10000000
#endif
#ifndef MFCLOCK_TOLERANCE_UNKNOWN
#define MFCLOCK_TOLERANCE_UNKNOWN 50000
#endif
#ifndef PRESENTATION_CURRENT_POSITION
#define PRESENTATION_CURRENT_POSITION 0x7fffffffffffffffll
#endif

/* What both clocks say of themselves: 100 ns units, a tolerance nobody measured, a jitter of one unit. */
static HRESULT clock_properties(MFCLOCK_PROPERTIES *properties) {
  if (!properties) return E_POINTER;
  memset(properties, 0, sizeof *properties);
  properties->qwClockFrequency = MFCLOCK_FREQUENCY_HNS;
  properties->dwClockTolerance = MFCLOCK_TOLERANCE_UNKNOWN;
  properties->dwClockJitter = 1;
  return S_OK;
}

/* ---- The system clock ---- */

static HRESULT WINAPI sysclock_QueryInterface(IMFClock *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (riid && (guid_equal(riid, &IID_IMFClock) || guid_equal(riid, &IID_IUnknown))) {
    *out = iface;
    IMFClock_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI sysclock_AddRef(IMFClock *iface) { return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, SystemClock, IMFClock_iface)->ref); }
static ULONG WINAPI sysclock_Release(IMFClock *iface) {
  SystemClock *me = CONTAINING_RECORD(iface, SystemClock, IMFClock_iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) mf_free(me);
  return (ULONG)ref;
}
static HRESULT WINAPI sysclock_GetClockCharacteristics(IMFClock *iface, DWORD *flags) {
  if (!flags) return E_POINTER;
  *flags = MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ | MFCLOCK_CHARACTERISTICS_FLAG_ALWAYS_RUNNING | MFCLOCK_CHARACTERISTICS_FLAG_IS_SYSTEM_CLOCK;
  return S_OK;
}
static HRESULT WINAPI sysclock_GetCorrelatedTime(IMFClock *iface, DWORD reserved, LONGLONG *clock_time, MFTIME *system_time) {
  if (!clock_time || !system_time) return E_POINTER;
  *clock_time = *system_time = MFGetSystemTime();
  return S_OK;
}
static HRESULT WINAPI sysclock_GetContinuityKey(IMFClock *iface, DWORD *key) {
  if (!key) return E_POINTER;
  *key = 0;
  return S_OK;
}
static HRESULT WINAPI sysclock_GetState(IMFClock *iface, DWORD reserved, MFCLOCK_STATE *state) {
  if (!state) return E_POINTER;
  *state = MFCLOCK_STATE_RUNNING;
  return S_OK;
}
static HRESULT WINAPI sysclock_GetProperties(IMFClock *iface, MFCLOCK_PROPERTIES *properties) { return clock_properties(properties); }
static const IMFClockVtbl sysclock_vtbl = {
  sysclock_QueryInterface, sysclock_AddRef, sysclock_Release, sysclock_GetClockCharacteristics, sysclock_GetCorrelatedTime, sysclock_GetContinuityKey,
  sysclock_GetState, sysclock_GetProperties,
};

/* ---- The time source ---- */

static TimeSource *timesource_of(IMFPresentationTimeSource *iface) { return CONTAINING_RECORD(iface, TimeSource, IMFPresentationTimeSource_iface); }
static TimeSource *timesource_of_sink(IMFClockStateSink *iface) { return CONTAINING_RECORD(iface, TimeSource, IMFClockStateSink_iface); }

/* A system time at the source's rate. (The rate is a float as IMFClockStateSink gives it; at the usual rate of one nothing is rounded.) */
static LONGLONG timesource_scale(const TimeSource *me, LONGLONG system_time) {
  if (me->rate == 1.0f) return system_time;
  return (LONGLONG)((double)system_time * (double)me->rate);
}

static HRESULT WINAPI timesource_QueryInterface(IMFPresentationTimeSource *iface, REFIID riid, void **out) {
  TimeSource *me = timesource_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (guid_equal(riid, &IID_IMFPresentationTimeSource) || guid_equal(riid, &IID_IMFClock) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFPresentationTimeSource_iface;
  else if (guid_equal(riid, &IID_IMFClockStateSink)) *out = &me->IMFClockStateSink_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI timesource_AddRef(IMFPresentationTimeSource *iface) { return (ULONG)InterlockedIncrement(&timesource_of(iface)->ref); }
static ULONG WINAPI timesource_Release(IMFPresentationTimeSource *iface) {
  TimeSource *me = timesource_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    IMFClock_Release(me->clock);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI timesource_GetClockCharacteristics(IMFPresentationTimeSource *iface, DWORD *flags) {
  if (!flags) return E_POINTER;
  *flags = MFCLOCK_CHARACTERISTICS_FLAG_FREQUENCY_10MHZ | MFCLOCK_CHARACTERISTICS_FLAG_IS_SYSTEM_CLOCK;
  return S_OK;
}
static HRESULT WINAPI timesource_GetCorrelatedTime(IMFPresentationTimeSource *iface, DWORD reserved, LONGLONG *clock_time, MFTIME *system_time) {
  TimeSource *me = timesource_of(iface);
  if (!clock_time || !system_time) return E_POINTER;
  EnterCriticalSection(&me->cs);
  const LONGLONG now = MFGetSystemTime();
  *system_time = now;
  *clock_time = me->state == MFCLOCK_STATE_RUNNING ? me->offset + timesource_scale(me, now) : me->offset;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
/* (the system clock's time never jumps: one continuity key for ever) */
static HRESULT WINAPI timesource_GetContinuityKey(IMFPresentationTimeSource *iface, DWORD *key) {
  if (!key) return E_POINTER;
  *key = 0;
  return S_OK;
}
static HRESULT WINAPI timesource_GetState(IMFPresentationTimeSource *iface, DWORD reserved, MFCLOCK_STATE *state) {
  TimeSource *me = timesource_of(iface);
  if (!state) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *state = me->state;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI timesource_GetProperties(IMFPresentationTimeSource *iface, MFCLOCK_PROPERTIES *properties) { return clock_properties(properties); }
static HRESULT WINAPI timesource_GetUnderlyingClock(IMFPresentationTimeSource *iface, IMFClock **clock) {
  TimeSource *me = timesource_of(iface);
  if (!clock) return E_POINTER;
  *clock = me->clock;
  IMFClock_AddRef(*clock);
  return S_OK;
}
static const IMFPresentationTimeSourceVtbl timesource_vtbl = {
  timesource_QueryInterface, timesource_AddRef, timesource_Release, timesource_GetClockCharacteristics, timesource_GetCorrelatedTime,
  timesource_GetContinuityKey, timesource_GetState, timesource_GetProperties, timesource_GetUnderlyingClock,
};

static HRESULT WINAPI tssink_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) {
  return timesource_QueryInterface(&timesource_of_sink(iface)->IMFPresentationTimeSource_iface, riid, out);
}
static ULONG WINAPI tssink_AddRef(IMFClockStateSink *iface) { return timesource_AddRef(&timesource_of_sink(iface)->IMFPresentationTimeSource_iface); }
static ULONG WINAPI tssink_Release(IMFClockStateSink *iface) { return timesource_Release(&timesource_of_sink(iface)->IMFPresentationTimeSource_iface); }

enum { CLOCK_START, CLOCK_STOP, CLOCK_PAUSE, CLOCK_RESTART, CLOCK_COMMANDS };
/* Makes a transition if the state allows it: the new state, or MF_E_INVALIDREQUEST. The lock is held. */
static HRESULT timesource_change(TimeSource *me, int command) {
  static const BYTE allowed[4][CLOCK_COMMANDS] = {
    /*                         start stop pause restart */
    /* MFCLOCK_STATE_INVALID */ {1, 1, 1, 1},
    /* MFCLOCK_STATE_RUNNING */ {1, 1, 1, 0},
    /* MFCLOCK_STATE_STOPPED */ {1, 1, 0, 0},
    /* MFCLOCK_STATE_PAUSED  */ {1, 1, 0, 1},
  };
  static const MFCLOCK_STATE states[CLOCK_COMMANDS] = {MFCLOCK_STATE_RUNNING, MFCLOCK_STATE_STOPPED, MFCLOCK_STATE_PAUSED, MFCLOCK_STATE_RUNNING};
  if (!allowed[me->state][command]) return MF_E_INVALIDREQUEST;
  me->state = states[command];
  return S_OK;
}
/* A start at a position: the time is that position at `system_time`. A start at the current position (PRESENTATION_CURRENT_POSITION) goes on from where a
 * pause left the time, changes nothing while running, and begins at zero otherwise. */
static HRESULT WINAPI tssink_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG start_offset) {
  TimeSource *me = timesource_of_sink(iface);
  EnterCriticalSection(&me->cs);
  const MFCLOCK_STATE before = me->state;
  const HRESULT hr = timesource_change(me, CLOCK_START);
  if (SUCCEEDED(hr)) {
    const LONGLONG scaled = timesource_scale(me, system_time);
    if (start_offset != PRESENTATION_CURRENT_POSITION) me->offset = start_offset - scaled;
    else if (before == MFCLOCK_STATE_PAUSED) me->offset -= scaled;
    else if (before != MFCLOCK_STATE_RUNNING) me->offset = -scaled;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI tssink_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) {
  TimeSource *me = timesource_of_sink(iface);
  EnterCriticalSection(&me->cs);
  const HRESULT hr = timesource_change(me, CLOCK_STOP);
  if (SUCCEEDED(hr)) me->offset = 0;
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* (paused, `offset` is the time itself: what it was at `system_time`) */
static HRESULT WINAPI tssink_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) {
  TimeSource *me = timesource_of_sink(iface);
  EnterCriticalSection(&me->cs);
  const HRESULT hr = timesource_change(me, CLOCK_PAUSE);
  if (SUCCEEDED(hr)) me->offset += timesource_scale(me, system_time);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI tssink_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) {
  TimeSource *me = timesource_of_sink(iface);
  EnterCriticalSection(&me->cs);
  const HRESULT hr = timesource_change(me, CLOCK_RESTART);
  if (SUCCEEDED(hr)) me->offset -= timesource_scale(me, system_time);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A new rate from `system_time` on: while running, the time at that moment is the same before and after. Any rate is taken - negative ones run the time
 * backwards, zero holds it. */
static HRESULT WINAPI tssink_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) {
  TimeSource *me = timesource_of_sink(iface);
  EnterCriticalSection(&me->cs);
  if (me->state == MFCLOCK_STATE_RUNNING) me->offset += timesource_scale(me, system_time);
  me->rate = rate;
  if (me->state == MFCLOCK_STATE_RUNNING) me->offset -= timesource_scale(me, system_time);
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static const IMFClockStateSinkVtbl tssink_vtbl = {
  tssink_QueryInterface, tssink_AddRef, tssink_Release, tssink_OnClockStart, tssink_OnClockStop, tssink_OnClockPause, tssink_OnClockRestart, tssink_OnClockSetRate,
};

EXPORT HRESULT WINAPI MFCreateSystemTimeSource(IMFPresentationTimeSource **source) {
  if (!source) return E_POINTER;
  *source = NULL;
  TimeSource *me = mf_calloc(sizeof *me);
  SystemClock *clock = mf_calloc(sizeof *clock);
  if (!me || !clock) {
    mf_free(me);
    mf_free(clock);
    return E_OUTOFMEMORY;
  }
  clock->IMFClock_iface.lpVtbl = (IMFClockVtbl *)&sysclock_vtbl;
  clock->ref = 1;
  me->IMFPresentationTimeSource_iface.lpVtbl = (IMFPresentationTimeSourceVtbl *)&timesource_vtbl;
  me->IMFClockStateSink_iface.lpVtbl = (IMFClockStateSinkVtbl *)&tssink_vtbl;
  me->ref = 1;
  me->state = MFCLOCK_STATE_INVALID;
  me->rate = 1.0f;
  me->clock = &clock->IMFClock_iface;
  InitializeCriticalSection(&me->cs);
  *source = &me->IMFPresentationTimeSource_iface;
  return S_OK;
}
