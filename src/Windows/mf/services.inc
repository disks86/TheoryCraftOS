/* mf.dll: the small helpers - services, shutdown, protection, the simple type handler, the standard quality manager, segment offsets. Included by mf.c. */

/* Asks an object for one of its services: IMFGetService::GetService, for an object that has that interface. */
EXPORT HRESULT WINAPI MFGetService(IUnknown *object, REFGUID service, REFIID riid, void **out) {
  IMFGetService *provider;
  HRESULT hr;
  CLEAR_OUT(out);
  if (!object) return E_POINTER;
  if (FAILED(hr = IUnknown_QueryInterface(object, &IID_IMFGetService, (void **)&provider))) return hr;
  hr = IMFGetService_GetService(provider, service, riid, out);
  IMFGetService_Release(provider);
  return hr;
}
/* Shuts an object down if it is one that can be (IMFShutdown); any other object, or none, is left alone, and that is not an error. */
EXPORT HRESULT WINAPI MFShutdownObject(IUnknown *object) {
  IMFShutdown *shutdown;
  if (object && SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFShutdown, (void **)&shutdown))) {
    IMFShutdown_Shutdown(shutdown);
    IMFShutdown_Release(shutdown);
  }
  return S_OK;
}
/* Whether a presentation needs the protected media path: S_OK if one of its streams is protected (MF_SD_PROTECTED), S_FALSE if none is. */
EXPORT HRESULT WINAPI MFRequireProtectedEnvironment(IMFPresentationDescriptor *descriptor) {
  DWORD count = 0;
  HRESULT hr;
  if (!descriptor) return E_INVALIDARG;
  if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorCount(descriptor, &count))) return hr;
  for (DWORD i = 0; i < count; ++i) {
    IMFStreamDescriptor *stream = NULL;
    BOOL selected;
    UINT32 protected = 0;
    if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorByIndex(descriptor, i, &selected, &stream))) return hr;
    if (!stream) continue;
    if (FAILED(IMFStreamDescriptor_GetUINT32(stream, &MF_SD_PROTECTED, &protected))) protected = 0;
    IMFStreamDescriptor_Release(stream);
    if (protected) return S_OK;
  }
  return S_FALSE;
}

/* ---- MFCreateSimpleTypeHandler: a media type handler that holds one type ----
 * Whatever type is set is the current type, the only one it lists, and the only one it supports: a type is supported when its major type and its
 * subtype are the current type's. Until a type is set there is none (the list's one place is empty). */
typedef struct TypeHandler {
  IMFMediaTypeHandler iface;
  LONG ref;
  CRITICAL_SECTION cs;
  IMFMediaType *type;
} TypeHandler;
static IMFMediaType *type_handler_type(TypeHandler *me) {
  EnterCriticalSection(&me->cs);
  IMFMediaType *type = me->type;
  if (type) IMFMediaType_AddRef(type);
  LeaveCriticalSection(&me->cs);
  return type;
}
static HRESULT WINAPI type_handler_QueryInterface(IMFMediaTypeHandler *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFMediaTypeHandler) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFMediaTypeHandler_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI type_handler_AddRef(IMFMediaTypeHandler *iface) { return (ULONG)InterlockedIncrement(&((TypeHandler *)iface)->ref); }
static ULONG WINAPI type_handler_Release(IMFMediaTypeHandler *iface) {
  TypeHandler *me = (TypeHandler *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->type) IMFMediaType_Release(me->type);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI type_handler_IsMediaTypeSupported(IMFMediaTypeHandler *iface, IMFMediaType *type, IMFMediaType **closest) {
  const DWORD wanted = MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES;
  DWORD flags = 0;
  HRESULT hr;
  CLEAR_OUT(closest);
  if (!type) return E_POINTER;
  IMFMediaType *mine = type_handler_type((TypeHandler *)iface);
  if (!mine) return MF_E_UNEXPECTED;
  if (SUCCEEDED(hr = IMFMediaType_IsEqual(mine, type, &flags))) hr = (flags & wanted) == wanted ? S_OK : E_FAIL;
  IMFMediaType_Release(mine);
  return hr;
}
static HRESULT WINAPI type_handler_GetMediaTypeCount(IMFMediaTypeHandler *iface, DWORD *count) {
  if (!count) return E_POINTER;
  *count = 1;
  return S_OK;
}
static HRESULT WINAPI type_handler_GetMediaTypeByIndex(IMFMediaTypeHandler *iface, DWORD index, IMFMediaType **type) {
  if (!type) return E_POINTER;
  *type = NULL;
  if (index) return MF_E_NO_MORE_TYPES;
  *type = type_handler_type((TypeHandler *)iface);
  return S_OK;
}
static HRESULT WINAPI type_handler_SetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType *type) {
  TypeHandler *me = (TypeHandler *)iface;
  if (type) IMFMediaType_AddRef(type);
  EnterCriticalSection(&me->cs);
  IMFMediaType *old = me->type;
  me->type = type;
  LeaveCriticalSection(&me->cs);
  if (old) IMFMediaType_Release(old);
  return S_OK;
}
static HRESULT WINAPI type_handler_GetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType **type) {
  if (!type) return E_POINTER;
  *type = type_handler_type((TypeHandler *)iface);
  return S_OK;
}
static HRESULT WINAPI type_handler_GetMajorType(IMFMediaTypeHandler *iface, GUID *major) {
  if (!major) return E_POINTER;
  IMFMediaType *mine = type_handler_type((TypeHandler *)iface);
  if (!mine) return MF_E_NOT_INITIALIZED;
  const HRESULT hr = IMFMediaType_GetGUID(mine, &MF_MT_MAJOR_TYPE, major);
  IMFMediaType_Release(mine);
  return hr;
}
static const IMFMediaTypeHandlerVtbl type_handler_vtbl = {
  type_handler_QueryInterface, type_handler_AddRef, type_handler_Release, type_handler_IsMediaTypeSupported, type_handler_GetMediaTypeCount,
  type_handler_GetMediaTypeByIndex, type_handler_SetCurrentMediaType, type_handler_GetCurrentMediaType, type_handler_GetMajorType,
};
EXPORT HRESULT WINAPI MFCreateSimpleTypeHandler(IMFMediaTypeHandler **handler) {
  if (!handler) return E_POINTER;
  *handler = NULL;
  TypeHandler *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->iface.lpVtbl = (IMFMediaTypeHandlerVtbl *)&type_handler_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  *handler = &me->iface;
  return S_OK;
}

/* ---- MFCreateStandardQualityManager: IMFQualityManager and IMFClockStateSink ----
 * The quality manager is told the topology that plays and the clock it plays on, and then hears from the sinks how late or early their samples are
 * (MEQualityNotify with MF_QUALITY_NOTIFY_SAMPLE_LAG: a time, positive when a sample came late). It answers by asking the transforms of the topology
 * that can trade quality for speed (IMFQualityAdvise: decoders) to do less or more.
 *
 * How it decides is its own (Windows does not say how its manager does): there is one level for the topology, from 0 (everything) to 10. A sample
 * more than a tenth of a second late takes the level one step down the scale, a sample that is early brings it one step back. The first five steps are
 * the drop modes (MF_DROP_MODE_1 to 5: frames are left out), the next five the quality levels (MF_QUALITY_NORMAL_MINUS_1 to 5: less work a frame). A stop
 * of the clock, a new topology and the shutdown put every transform back to everything. The notices of samples going in and out of the pipeline's
 * components carry nothing this way of deciding uses. */
enum { kQualitySteps = 10, kQualityLate = 1000000 };
typedef struct QualityManager {
  IMFQualityManager iface;
  IMFClockStateSink clock_iface;
  LONG ref;
  CRITICAL_SECTION cs;
  BOOL shut_down;
  IMFTopology *topology;
  IMFPresentationClock *clock;
  int level;
} QualityManager;
static HRESULT quality_query(QualityManager *me, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFQualityManager) || guid_equal(riid, &IID_IUnknown)) *out = &me->iface;
  else if (guid_equal(riid, &IID_IMFClockStateSink)) *out = &me->clock_iface;
  else {
    *out = NULL;
    return E_NOINTERFACE;
  }
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG quality_release(QualityManager *me) {
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->topology) IMFTopology_Release(me->topology);
    if (me->clock) IMFPresentationClock_Release(me->clock);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* Tells every transform of a topology that takes such advice what the level is. */
static void quality_apply(IMFTopology *topology, int level) {
  IMFTopologyNode **nodes;
  DWORD count;
  if (!topology || FAILED(topology_snapshot(topology, &nodes, &count))) return;
  for (DWORD i = 0; i < count; ++i) {
    MF_TOPOLOGY_TYPE type;
    IMFQualityAdvise *advise;
    if (FAILED(IMFTopologyNode_GetNodeType(nodes[i], &type)) || type != MF_TOPOLOGY_TRANSFORM_NODE) continue;
    if (FAILED(node_object(nodes[i], &IID_IMFQualityAdvise, (void **)&advise))) continue;
    advise->lpVtbl->SetDropMode(advise, (MF_QUALITY_DROP_MODE)(level < 5 ? level : 5));
    advise->lpVtbl->SetQualityLevel(advise, (MF_QUALITY_LEVEL)(level > 5 ? level - 5 : 0));
    advise->lpVtbl->Release(advise);
  }
  snapshot_free(nodes, count);
}
/* Sets the level (when `delta` is zero: to nothing left out) and applies it to the topology. */
static HRESULT quality_step(QualityManager *me, int delta) {
  IMFTopology *topology = NULL;
  int level = 0;
  BOOL changed = FALSE;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  level = delta ? me->level + delta : 0;
  if (level < 0) level = 0;
  if (level > kQualitySteps) level = kQualitySteps;
  if (level != me->level) {
    me->level = level;
    changed = TRUE;
    if ((topology = me->topology)) IMFTopology_AddRef(topology);
  }
  LeaveCriticalSection(&me->cs);
  if (changed) quality_apply(topology, level);
  if (topology) IMFTopology_Release(topology);
  return S_OK;
}
static HRESULT WINAPI quality_QueryInterface(IMFQualityManager *iface, REFIID riid, void **out) { return quality_query((QualityManager *)iface, riid, out); }
static ULONG WINAPI quality_AddRef(IMFQualityManager *iface) { return (ULONG)InterlockedIncrement(&((QualityManager *)iface)->ref); }
static ULONG WINAPI quality_Release(IMFQualityManager *iface) { return quality_release((QualityManager *)iface); }
/* The topology that plays from now on (or none). The one before is put back to everything first; the new one starts there. */
static HRESULT WINAPI quality_NotifyTopology(IMFQualityManager *iface, IMFTopology *topology) {
  QualityManager *me = (QualityManager *)iface;
  IMFTopology *old;
  int level;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  old = me->topology;
  level = me->level;
  if ((me->topology = topology)) IMFTopology_AddRef(topology);
  me->level = 0;
  LeaveCriticalSection(&me->cs);
  if (old) {
    if (level) quality_apply(old, 0);
    IMFTopology_Release(old);
  }
  return S_OK;
}
/* The clock the presentation plays on (or none): the manager listens to it instead of the one before. */
static HRESULT WINAPI quality_NotifyPresentationClock(IMFQualityManager *iface, IMFPresentationClock *clock) {
  QualityManager *me = (QualityManager *)iface;
  IMFPresentationClock *old;
  EnterCriticalSection(&me->cs);
  if (me->shut_down) {
    LeaveCriticalSection(&me->cs);
    return MF_E_SHUTDOWN;
  }
  old = me->clock;
  if ((me->clock = clock)) IMFPresentationClock_AddRef(clock);
  LeaveCriticalSection(&me->cs);
  if (old) {
    IMFPresentationClock_RemoveClockStateSink(old, &me->clock_iface);
    IMFPresentationClock_Release(old);
  }
  if (clock) IMFPresentationClock_AddClockStateSink(clock, &me->clock_iface);
  return S_OK;
}
static HRESULT WINAPI quality_NotifyProcessInput(IMFQualityManager *iface, IMFTopologyNode *node, LONG input, IMFSample *sample) {
  return ((QualityManager *)iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static HRESULT WINAPI quality_NotifyProcessOutput(IMFQualityManager *iface, IMFTopologyNode *node, LONG output, IMFSample *sample) {
  return ((QualityManager *)iface)->shut_down ? MF_E_SHUTDOWN : S_OK;
}
static HRESULT WINAPI quality_NotifyQualityEvent(IMFQualityManager *iface, IUnknown *object, IMFMediaEvent *event) {
  QualityManager *me = (QualityManager *)iface;
  MediaEventType type = MEUnknown;
  GUID kind;
  PROPVARIANT value;
  int delta = 0;
  if (me->shut_down) return MF_E_SHUTDOWN;
  if (!event) return E_POINTER;
  if (FAILED(IMFMediaEvent_GetType(event, &type)) || type != MEQualityNotify) return S_OK;
  if (FAILED(IMFMediaEvent_GetExtendedType(event, &kind)) || !guid_equal(&kind, &MF_QUALITY_NOTIFY_SAMPLE_LAG)) return S_OK;
  PropVariantInit(&value);
  if (SUCCEEDED(IMFMediaEvent_GetValue(event, &value)) && value.vt == VT_I8) delta = value.hVal.QuadPart > kQualityLate ? 1 : value.hVal.QuadPart < 0 ? -1 : 0;
  PropVariantClear(&value);
  return delta ? quality_step(me, delta) : S_OK;
}
static HRESULT WINAPI quality_Shutdown(IMFQualityManager *iface) {
  QualityManager *me = (QualityManager *)iface;
  IMFTopology *topology;
  IMFPresentationClock *clock;
  int level;
  EnterCriticalSection(&me->cs);
  me->shut_down = TRUE;
  topology = me->topology;
  clock = me->clock;
  level = me->level;
  me->topology = NULL;
  me->clock = NULL;
  me->level = 0;
  LeaveCriticalSection(&me->cs);
  if (topology) {
    if (level) quality_apply(topology, 0);
    IMFTopology_Release(topology);
  }
  if (clock) {
    IMFPresentationClock_RemoveClockStateSink(clock, &me->clock_iface);
    IMFPresentationClock_Release(clock);
  }
  return S_OK;
}
static const IMFQualityManagerVtbl quality_vtbl = {
  quality_QueryInterface, quality_AddRef, quality_Release, quality_NotifyTopology, quality_NotifyPresentationClock, quality_NotifyProcessInput,
  quality_NotifyProcessOutput, quality_NotifyQualityEvent, quality_Shutdown,
};
#define QUALITYCLOCK(iface) OBJECT_OF(QualityManager, clock_iface, iface)
static HRESULT WINAPI quality_clock_QueryInterface(IMFClockStateSink *iface, REFIID riid, void **out) { return quality_query(QUALITYCLOCK(iface), riid, out); }
static ULONG WINAPI quality_clock_AddRef(IMFClockStateSink *iface) { return (ULONG)InterlockedIncrement(&QUALITYCLOCK(iface)->ref); }
static ULONG WINAPI quality_clock_Release(IMFClockStateSink *iface) { return quality_release(QUALITYCLOCK(iface)); }
static HRESULT WINAPI quality_OnClockStart(IMFClockStateSink *iface, MFTIME system_time, LONGLONG offset) { return S_OK; }
/* (what was late before a stop says nothing about what comes after it) */
static HRESULT WINAPI quality_OnClockStop(IMFClockStateSink *iface, MFTIME system_time) {
  quality_step(QUALITYCLOCK(iface), 0);
  return S_OK;
}
static HRESULT WINAPI quality_OnClockPause(IMFClockStateSink *iface, MFTIME system_time) { return S_OK; }
static HRESULT WINAPI quality_OnClockRestart(IMFClockStateSink *iface, MFTIME system_time) { return S_OK; }
static HRESULT WINAPI quality_OnClockSetRate(IMFClockStateSink *iface, MFTIME system_time, float rate) { return S_OK; }
static const IMFClockStateSinkVtbl quality_clock_vtbl = {
  quality_clock_QueryInterface, quality_clock_AddRef, quality_clock_Release, quality_OnClockStart, quality_OnClockStop, quality_OnClockPause, quality_OnClockRestart,
  quality_OnClockSetRate,
};
EXPORT HRESULT WINAPI MFCreateStandardQualityManager(IMFQualityManager **manager) {
  if (!manager) return E_POINTER;
  *manager = NULL;
  QualityManager *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->iface.lpVtbl = (IMFQualityManagerVtbl *)&quality_vtbl;
  me->clock_iface.lpVtbl = (IMFClockStateSinkVtbl *)&quality_clock_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  *manager = &me->iface;
  return S_OK;
}

/* ---- MFCreateSequencerSegmentOffset: a position in one segment of a sequence, as a PROPVARIANT ----
 * The value is an object (VT_UNKNOWN) that holds the segment's identifier and the offset in it: what a program hands to IMFMediaSession::Start with the
 * time format MF_TIME_FORMAT_SEGMENT_OFFSET. Only the sequencer source reads it, and it is made by the same library. */
typedef struct SegmentOffset {
  IUnknown iface;
  LONG ref;
  MFSequencerElementId id;
  MFTIME offset;
} SegmentOffset;
static HRESULT WINAPI segment_offset_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI segment_offset_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&((SegmentOffset *)iface)->ref); }
static ULONG WINAPI segment_offset_Release(IUnknown *iface) {
  const LONG ref = InterlockedDecrement(&((SegmentOffset *)iface)->ref);
  if (!ref) mf_free(iface);
  return (ULONG)ref;
}
static const IUnknownVtbl segment_offset_vtbl = {segment_offset_QueryInterface, segment_offset_AddRef, segment_offset_Release};
EXPORT HRESULT WINAPI MFCreateSequencerSegmentOffset(MFSequencerElementId id, MFTIME offset, PROPVARIANT *value) {
  if (!value) return E_POINTER;
  SegmentOffset *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->iface.lpVtbl = (IUnknownVtbl *)&segment_offset_vtbl;
  me->ref = 1;
  me->id = id;
  me->offset = offset;
  value->vt = VT_UNKNOWN;
  value->punkVal = &me->iface;
  return S_OK;
}
