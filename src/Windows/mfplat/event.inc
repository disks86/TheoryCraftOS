/* mfplat.dll: collections, asynchronous results, media events and event queues. Included by mfplat.c. */

/* ---- IMFCollection: a list of objects; an element may be a null pointer ---- */

typedef struct Collection {
  IMFCollection IMFCollection_iface;
  LONG ref;
  CRITICAL_SECTION cs;
  IUnknown **elements;
  DWORD count, capacity;
} Collection;

static Collection *collection_of(IMFCollection *iface) { return CONTAINING_RECORD(iface, Collection, IMFCollection_iface); }
static HRESULT WINAPI collection_QueryInterface(IMFCollection *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFCollection) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFCollection_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI collection_AddRef(IMFCollection *iface) { return (ULONG)InterlockedIncrement(&collection_of(iface)->ref); }
/* Takes every element out under the lock and releases them outside it: an element's last release may come back to this collection. */
static void collection_clear(Collection *me) {
  EnterCriticalSection(&me->cs);
  IUnknown **elements = me->elements;
  const DWORD count = me->count;
  me->elements = NULL;
  me->count = me->capacity = 0;
  LeaveCriticalSection(&me->cs);
  for (DWORD i = 0; i < count; ++i)
    if (elements[i]) IUnknown_Release(elements[i]);
  mf_free(elements);
}
static ULONG WINAPI collection_Release(IMFCollection *iface) {
  Collection *me = collection_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    collection_clear(me);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI collection_GetElementCount(IMFCollection *iface, DWORD *count) {
  Collection *me = collection_of(iface);
  if (!count) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *count = me->count;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI collection_GetElement(IMFCollection *iface, DWORD index, IUnknown **element) {
  Collection *me = collection_of(iface);
  HRESULT hr = S_OK;
  if (!element) return E_POINTER;
  *element = NULL;
  EnterCriticalSection(&me->cs);
  if (index >= me->count) hr = E_INVALIDARG;
  else if ((*element = me->elements[index])) IUnknown_AddRef(*element);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Room for `count` elements. The lock is held. */
static BOOL collection_reserve(Collection *me, DWORD count) {
  if (count <= me->capacity) return TRUE;
  DWORD capacity = me->capacity ? me->capacity : 8;
  while (capacity < count) {
    if (capacity > 0x7fffffffu / 2) return FALSE;
    capacity *= 2;
  }
  IUnknown **elements = mf_realloc_array(me->elements, capacity, sizeof *elements);
  if (!elements) return FALSE;
  me->elements = elements;
  me->capacity = capacity;
  return TRUE;
}
static HRESULT WINAPI collection_AddElement(IMFCollection *iface, IUnknown *element) {
  Collection *me = collection_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  if (me->count == 0xffffffffu || !collection_reserve(me, me->count + 1)) hr = E_OUTOFMEMORY;
  else {
    me->elements[me->count++] = element;
    if (element) IUnknown_AddRef(element);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The element goes to the caller with the collection's reference. */
static HRESULT WINAPI collection_RemoveElement(IMFCollection *iface, DWORD index, IUnknown **element) {
  Collection *me = collection_of(iface);
  HRESULT hr = S_OK;
  if (!element) return E_POINTER;
  *element = NULL;
  EnterCriticalSection(&me->cs);
  if (index >= me->count) hr = E_INVALIDARG;
  else {
    *element = me->elements[index];
    memmove(&me->elements[index], &me->elements[index + 1], (SIZE_T)(me->count - index - 1) * sizeof *me->elements);
    --me->count;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* An index past the end is allowed: the places between are filled with null elements. */
static HRESULT WINAPI collection_InsertElementAt(IMFCollection *iface, DWORD index, IUnknown *element) {
  Collection *me = collection_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  const DWORD count = index < me->count ? me->count : index;
  if (count == 0xffffffffu || count > 0x1000000u || !collection_reserve(me, count + 1)) hr = E_OUTOFMEMORY;      /* (16 million elements: no list is that long) */
  else {
    if (index < me->count) memmove(&me->elements[index + 1], &me->elements[index], (SIZE_T)(me->count - index) * sizeof *me->elements);
    else memset(&me->elements[me->count], 0, (SIZE_T)(index - me->count) * sizeof *me->elements);
    me->elements[index] = element;
    if (element) IUnknown_AddRef(element);
    me->count = count + 1;
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI collection_RemoveAllElements(IMFCollection *iface) {
  collection_clear(collection_of(iface));
  return S_OK;
}
static const IMFCollectionVtbl collection_vtbl = {
  collection_QueryInterface, collection_AddRef, collection_Release, collection_GetElementCount, collection_GetElement, collection_AddElement, collection_RemoveElement,
  collection_InsertElementAt, collection_RemoveAllElements,
};
EXPORT HRESULT WINAPI MFCreateCollection(IMFCollection **collection) {
  if (!collection) return E_POINTER;
  *collection = NULL;
  Collection *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFCollection_iface.lpVtbl = (void *)&collection_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  *collection = &me->IMFCollection_iface;
  return S_OK;
}

/* ---- IMFAsyncResult ----
 * The object begins with the MFASYNCRESULT structure, as Windows' does: MFInvokeCallback and the work queues find the callback in it, and so may a program.
 * A result made while the platform runs keeps it running until the result is released (it holds a platform lock). */

typedef struct AsyncResult {
  MFASYNCRESULT result;
  LONG ref;
  IUnknown *object, *state;
  BOOL holds_platform;
} AsyncResult;

static HRESULT WINAPI result_QueryInterface(IMFAsyncResult *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncResult) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncResult_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI result_AddRef(IMFAsyncResult *iface) { return (ULONG)InterlockedIncrement(&((AsyncResult *)iface)->ref); }
static ULONG WINAPI result_Release(IMFAsyncResult *iface) {
  AsyncResult *me = (AsyncResult *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->result.pCallback) IMFAsyncCallback_Release(me->result.pCallback);
    if (me->object) IUnknown_Release(me->object);
    if (me->state) IUnknown_Release(me->state);
    if (me->result.hEvent) CloseHandle(me->result.hEvent);
    const BOOL holds_platform = me->holds_platform;
    mf_free(me);
    if (holds_platform) platform_unlock();
  }
  return (ULONG)ref;
}
static HRESULT WINAPI result_GetState(IMFAsyncResult *iface, IUnknown **state) {
  AsyncResult *me = (AsyncResult *)iface;
  if (!state) return E_POINTER;
  *state = me->state;
  if (!me->state) return E_POINTER;
  IUnknown_AddRef(me->state);
  return S_OK;
}
static HRESULT WINAPI result_GetStatus(IMFAsyncResult *iface) { return ((AsyncResult *)iface)->result.hrStatusResult; }
static HRESULT WINAPI result_SetStatus(IMFAsyncResult *iface, HRESULT status) {
  ((AsyncResult *)iface)->result.hrStatusResult = status;
  return S_OK;
}
static HRESULT WINAPI result_GetObject(IMFAsyncResult *iface, IUnknown **object) {
  AsyncResult *me = (AsyncResult *)iface;
  if (!object) return E_POINTER;
  *object = me->object;
  if (!me->object) return E_POINTER;
  IUnknown_AddRef(me->object);
  return S_OK;
}
static IUnknown *WINAPI result_GetStateNoAddRef(IMFAsyncResult *iface) { return ((AsyncResult *)iface)->state; }
static const IMFAsyncResultVtbl result_vtbl = {
  result_QueryInterface, result_AddRef, result_Release, result_GetState, result_GetStatus, result_SetStatus, result_GetObject, result_GetStateNoAddRef,
};

EXPORT HRESULT WINAPI MFCreateAsyncResult(IUnknown *object, IMFAsyncCallback *callback, IUnknown *state, IMFAsyncResult **result) {
  if (!result) return E_INVALIDARG;
  *result = NULL;
  AsyncResult *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->result.AsyncResult.lpVtbl = (void *)&result_vtbl;
  me->ref = 1;
  me->holds_platform = SUCCEEDED(platform_lock());      /* (as MFLockPlatform: a result made before MFStartup starts the platform's queues too) */
  if ((me->object = object)) IUnknown_AddRef(object);
  if ((me->state = state)) IUnknown_AddRef(state);
  if ((me->result.pCallback = callback)) IMFAsyncCallback_AddRef(callback);
  *result = &me->result.AsyncResult;
  return S_OK;
}

/* Has the result's callback invoked on the work queue the callback asks for (IMFAsyncCallback::GetParameters; the standard queue when it does not say, or
 * names a queue that is not there). */
static HRESULT invoke_callback(IMFAsyncResult *result) {
  MFASYNCRESULT *data = (MFASYNCRESULT *)result;
  DWORD flags = 0, queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
  if (!result || !data->pCallback) return E_INVALIDARG;
  if (FAILED(IMFAsyncCallback_GetParameters(data->pCallback, &flags, &queue))) queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
  HRESULT hr = queue_put(queue, 0, result);
  if (hr == MF_E_INVALID_WORKQUEUE && queue != MFASYNC_CALLBACK_QUEUE_STANDARD) hr = queue_put(MFASYNC_CALLBACK_QUEUE_STANDARD, 0, result);
  return hr;
}
EXPORT HRESULT WINAPI MFInvokeCallback(IMFAsyncResult *result) { return invoke_callback(result); }

/* ---- IMFMediaEvent: an attribute store with a type, an extended type, a status and a value ---- */

typedef struct MediaEvent {
  Face face;
  LONG ref;
  AttrStore store;
  MediaEventType type;
  GUID extended_type;
  HRESULT status;
  PROPVARIANT value;
} MediaEvent;

static HRESULT WINAPI event_QueryInterface(IMFMediaEvent *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFMediaEvent) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaEvent_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI event_AddRef(IMFMediaEvent *iface) { return (ULONG)InterlockedIncrement(&((MediaEvent *)iface)->ref); }
static ULONG WINAPI event_Release(IMFMediaEvent *iface) {
  MediaEvent *me = (MediaEvent *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    PropVariantClear(&me->value);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI event_GetType(IMFMediaEvent *iface, MediaEventType *type) {
  if (!type) return E_POINTER;
  *type = ((MediaEvent *)iface)->type;
  return S_OK;
}
static HRESULT WINAPI event_GetExtendedType(IMFMediaEvent *iface, GUID *extended_type) {
  if (!extended_type) return E_POINTER;
  *extended_type = ((MediaEvent *)iface)->extended_type;
  return S_OK;
}
static HRESULT WINAPI event_GetStatus(IMFMediaEvent *iface, HRESULT *status) {
  if (!status) return E_POINTER;
  *status = ((MediaEvent *)iface)->status;
  return S_OK;
}
static HRESULT WINAPI event_GetValue(IMFMediaEvent *iface, PROPVARIANT *value) {
  if (!value) return E_POINTER;
  PropVariantInit(value);
  return PropVariantCopy(value, &((MediaEvent *)iface)->value);
}
static const IMFMediaEventVtbl event_vtbl = {
  event_QueryInterface, event_AddRef, event_Release, ATTR_METHODS(IMFMediaEvent), event_GetType, event_GetExtendedType, event_GetStatus, event_GetValue,
};
/* The value may be missing (the event's value is then VT_EMPTY); the extended type may be too (GUID_NULL). */
EXPORT HRESULT WINAPI MFCreateMediaEvent(MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value, IMFMediaEvent **event) {
  HRESULT hr;
  if (!event) return E_POINTER;
  *event = NULL;
  MediaEvent *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->face.vtbl = &event_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->ref = 1;
  me->type = type;
  me->extended_type = extended_type ? *extended_type : GUID_NULL;
  me->status = status;
  PropVariantInit(&me->value);
  store_init(&me->store);
  if (value && FAILED(hr = PropVariantCopy(&me->value, value))) {
    PropVariantInit(&me->value);
    event_Release((IMFMediaEvent *)&me->face);
    return hr;
  }
  *event = (IMFMediaEvent *)&me->face;
  return S_OK;
}

/* ---- IMFMediaEventQueue ----
 * Events leave in the order they came. A program takes them either by waiting (GetEvent) or through a callback (BeginGetEvent, then EndGetEvent from the
 * callback): the callback is invoked on the standard work queue when an event is there, once for each BeginGetEvent. */

typedef struct QueuedEvent {
  struct QueuedEvent *next;
  IMFMediaEvent *event;
} QueuedEvent;
typedef struct EventQueue {
  IMFMediaEventQueue IMFMediaEventQueue_iface;
  LONG ref;
  CRITICAL_SECTION cs;
  CONDITION_VARIABLE arrived;
  QueuedEvent *first, *last;
  BOOL shut_down;
  IMFAsyncResult *subscriber;      /* BeginGetEvent's result, until EndGetEvent */
  BOOL notified;      /* the subscriber's callback has been put on the work queue */
} EventQueue;

static EventQueue *eventqueue_of(IMFMediaEventQueue *iface) { return CONTAINING_RECORD(iface, EventQueue, IMFMediaEventQueue_iface); }
static HRESULT WINAPI eventqueue_QueryInterface(IMFMediaEventQueue *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFMediaEventQueue) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaEventQueue_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI eventqueue_AddRef(IMFMediaEventQueue *iface) { return (ULONG)InterlockedIncrement(&eventqueue_of(iface)->ref); }
/* The first event, or NULL. The lock is held. */
static IMFMediaEvent *eventqueue_pop(EventQueue *me) {
  QueuedEvent *entry = me->first;
  if (!entry) return NULL;
  if (!(me->first = entry->next)) me->last = NULL;
  IMFMediaEvent *event = entry->event;
  mf_free(entry);
  return event;
}
/* Shuts the queue: takes what it holds out under the lock and releases it outside (an event's or a callback's last release may come back here). */
static void eventqueue_shut(EventQueue *me) {
  EnterCriticalSection(&me->cs);
  QueuedEvent *events = me->first;
  IMFAsyncResult *subscriber = me->subscriber;
  me->first = me->last = NULL;
  me->subscriber = NULL;
  me->shut_down = TRUE;
  LeaveCriticalSection(&me->cs);
  WakeAllConditionVariable(&me->arrived);
  while (events) {
    QueuedEvent *next = events->next;
    IMFMediaEvent_Release(events->event);
    mf_free(events);
    events = next;
  }
  if (subscriber) IMFAsyncResult_Release(subscriber);
}
static ULONG WINAPI eventqueue_Release(IMFMediaEventQueue *iface) {
  EventQueue *me = eventqueue_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    eventqueue_shut(me);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* Has the subscriber's callback invoked if an event is waiting and it has not been told yet. The lock is held (putting a work item takes the work queues'
 * lock after this one, and nothing takes them the other way round: a callback runs with neither held). */
static void eventqueue_notify(EventQueue *me) {
  if (!me->first || !me->subscriber || me->notified) return;
  me->notified = SUCCEEDED(queue_put(MFASYNC_CALLBACK_QUEUE_STANDARD, 0, me->subscriber));
}
static HRESULT WINAPI eventqueue_GetEvent(IMFMediaEventQueue *iface, DWORD flags, IMFMediaEvent **event) {
  EventQueue *me = eventqueue_of(iface);
  HRESULT hr = S_OK;
  if (!event) return E_POINTER;
  *event = NULL;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->subscriber) hr = MF_E_MULTIPLE_SUBSCRIBERS;
  else if (flags & MF_EVENT_FLAG_NO_WAIT) {
    if (!me->first) hr = MF_E_NO_EVENTS_AVAILABLE;
  } else {
    while (!me->first && !me->shut_down) SleepConditionVariableCS(&me->arrived, &me->cs, INFINITE);
    if (me->shut_down) hr = MF_E_SHUTDOWN;
  }
  if (SUCCEEDED(hr)) *event = eventqueue_pop(me);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* A second BeginGetEvent before EndGetEvent: MF_S_MULTIPLE_BEGIN for the same callback and state, MF_E_MULTIPLE_BEGIN for the same callback with another
 * state, MF_E_MULTIPLE_SUBSCRIBERS for another callback. */
static HRESULT WINAPI eventqueue_BeginGetEvent(IMFMediaEventQueue *iface, IMFAsyncCallback *callback, IUnknown *state) {
  EventQueue *me = eventqueue_of(iface);
  HRESULT hr;
  if (!callback) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (me->subscriber) {
    if (((MFASYNCRESULT *)me->subscriber)->pCallback != callback) hr = MF_E_MULTIPLE_SUBSCRIBERS;
    else hr = IMFAsyncResult_GetStateNoAddRef(me->subscriber) == state ? MF_S_MULTIPLE_BEGIN : MF_E_MULTIPLE_BEGIN;
  } else if (SUCCEEDED(hr = MFCreateAsyncResult(NULL, callback, state, &me->subscriber))) {
    me->notified = FALSE;
    eventqueue_notify(me);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI eventqueue_EndGetEvent(IMFMediaEventQueue *iface, IMFAsyncResult *result, IMFMediaEvent **event) {
  EventQueue *me = eventqueue_of(iface);
  IMFAsyncResult *subscriber = NULL;
  HRESULT hr;
  if (!event) return E_POINTER;
  *event = NULL;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else if (!result || me->subscriber != result) hr = E_FAIL;
  else {
    *event = eventqueue_pop(me);
    subscriber = me->subscriber;
    me->subscriber = NULL;
    me->notified = FALSE;
    hr = *event ? S_OK : E_FAIL;
  }
  LeaveCriticalSection(&me->cs);
  if (subscriber) IMFAsyncResult_Release(subscriber);
  return hr;
}
static HRESULT WINAPI eventqueue_QueueEvent(IMFMediaEventQueue *iface, IMFMediaEvent *event) {
  EventQueue *me = eventqueue_of(iface);
  HRESULT hr = S_OK;
  if (!event) return E_POINTER;
  QueuedEvent *entry = mf_calloc(sizeof *entry);
  if (!entry) return E_OUTOFMEMORY;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) hr = MF_E_SHUTDOWN;
  else {
    entry->event = event;
    IMFMediaEvent_AddRef(event);
    if (me->last) me->last->next = entry;
    else me->first = entry;
    me->last = entry;
    eventqueue_notify(me);
  }
  LeaveCriticalSection(&me->cs);
  if (FAILED(hr)) mf_free(entry);
  else WakeAllConditionVariable(&me->arrived);
  return hr;
}
static HRESULT WINAPI eventqueue_QueueEventParamVar(IMFMediaEventQueue *iface, MediaEventType type, REFGUID extended_type, HRESULT status, const PROPVARIANT *value) {
  IMFMediaEvent *event;
  HRESULT hr;
  if (FAILED(hr = MFCreateMediaEvent(type, extended_type, status, value, &event))) return hr;
  hr = eventqueue_QueueEvent(iface, event);
  IMFMediaEvent_Release(event);
  return hr;
}
static HRESULT WINAPI eventqueue_QueueEventParamUnk(IMFMediaEventQueue *iface, MediaEventType type, REFGUID extended_type, HRESULT status, IUnknown *unknown) {
  PROPVARIANT value;
  PropVariantInit(&value);
  value.vt = VT_UNKNOWN;
  value.punkVal = unknown;      /* (borrowed: the event takes its own reference when it copies the value) */
  return eventqueue_QueueEventParamVar(iface, type, extended_type, status, &value);
}
static HRESULT WINAPI eventqueue_Shutdown(IMFMediaEventQueue *iface) {
  eventqueue_shut(eventqueue_of(iface));
  return S_OK;
}
static const IMFMediaEventQueueVtbl eventqueue_vtbl = {
  eventqueue_QueryInterface, eventqueue_AddRef, eventqueue_Release, eventqueue_GetEvent, eventqueue_BeginGetEvent, eventqueue_EndGetEvent, eventqueue_QueueEvent,
  eventqueue_QueueEventParamVar, eventqueue_QueueEventParamUnk, eventqueue_Shutdown,
};
EXPORT HRESULT WINAPI MFCreateEventQueue(IMFMediaEventQueue **queue) {
  if (!queue) return E_POINTER;
  *queue = NULL;
  EventQueue *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFMediaEventQueue_iface.lpVtbl = (void *)&eventqueue_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  InitializeConditionVariable(&me->arrived);
  *queue = &me->IMFMediaEventQueue_iface;
  return S_OK;
}
