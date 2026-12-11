/* mfplat.dll: media samples, tracked samples and the video sample allocator. Included by mfplat.c. */

/* ---- IMFSample: an attribute store with a list of buffers, a time, a duration and flags ---- */

typedef struct Sample {
  Face face;      /* IMFSample */
  IMFTrackedSample IMFTrackedSample_iface;
  LONG ref;
  AttrStore store;      /* (its lock guards everything below as well) */
  IMFMediaBuffer **buffers;
  DWORD buffer_count, buffer_capacity;
  DWORD flags;
  LONGLONG time, duration;
  BOOL has_time, has_duration;
  /* A tracked sample: the result whose callback is invoked when the last reference but the result's own is released, and how many references that is. */
  BOOL tracked;
  IMFAsyncResult *tracked_result;
  LONG tracked_refs;
} Sample;

static Sample *sample_of(IMFSample *iface) { return ((Face *)iface)->owner; }

static HRESULT WINAPI sample_QueryInterface(IMFSample *iface, REFIID riid, void **out) {
  Sample *me = sample_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFSample) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) *out = &me->face;
  else if (me->tracked && guid_equal(riid, &IID_IMFTrackedSample)) *out = &me->IMFTrackedSample_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI sample_AddRef(IMFSample *iface) { return (ULONG)InterlockedIncrement(&sample_of(iface)->ref); }
static ULONG WINAPI sample_Release(IMFSample *iface) {
  Sample *me = sample_of(iface);
  IMFAsyncResult *result = NULL;
  LONG ref;
  if (me->tracked) {
    /* When this release leaves only the references the result itself holds (one for the sample as its object, one more if the sample is its state too), the
     * sample is back with its allocator: the callback is invoked, and the result - with those references - lives until the callback has run. The count is
     * taken down under the lock so that of two releases at once exactly one sees it reach that number. */
    EnterCriticalSection(&me->store.cs);
    ref = InterlockedDecrement(&me->ref);
    if (ref > 0 && me->tracked_result && ref == me->tracked_refs) {
      result = me->tracked_result;
      me->tracked_result = NULL;
      me->tracked_refs = 0;
    }
    LeaveCriticalSection(&me->store.cs);
  } else ref = InterlockedDecrement(&me->ref);
  if (result) {
    /* (the invocation fails when the platform is not running: the result's release just below is then the last, and its release of the sample ends the
     * sample - nothing of the sample is touched after it) */
    invoke_callback(result);
    IMFAsyncResult_Release(result);
    return (ULONG)ref;
  }
  if (!ref) {
    if (me->tracked_result) IMFAsyncResult_Release(me->tracked_result);      /* (first: it releases the sample, which must still be whole) */
    for (DWORD i = 0; i < me->buffer_count; ++i) IMFMediaBuffer_Release(me->buffers[i]);
    mf_free(me->buffers);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI sample_GetSampleFlags(IMFSample *iface, DWORD *flags) {
  Sample *me = sample_of(iface);
  if (!flags) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  *flags = me->flags;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI sample_SetSampleFlags(IMFSample *iface, DWORD flags) {
  Sample *me = sample_of(iface);
  EnterCriticalSection(&me->store.cs);
  me->flags = flags;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI sample_GetSampleTime(IMFSample *iface, LONGLONG *time) {
  Sample *me = sample_of(iface);
  HRESULT hr = S_OK;
  if (!time) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  if (me->has_time) *time = me->time;
  else hr = MF_E_NO_SAMPLE_TIMESTAMP;
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static HRESULT WINAPI sample_SetSampleTime(IMFSample *iface, LONGLONG time) {
  Sample *me = sample_of(iface);
  EnterCriticalSection(&me->store.cs);
  me->time = time;
  me->has_time = TRUE;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI sample_GetSampleDuration(IMFSample *iface, LONGLONG *duration) {
  Sample *me = sample_of(iface);
  HRESULT hr = S_OK;
  if (!duration) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  if (me->has_duration) *duration = me->duration;
  else hr = MF_E_NO_SAMPLE_DURATION;
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static HRESULT WINAPI sample_SetSampleDuration(IMFSample *iface, LONGLONG duration) {
  Sample *me = sample_of(iface);
  EnterCriticalSection(&me->store.cs);
  me->duration = duration;
  me->has_duration = TRUE;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI sample_GetBufferCount(IMFSample *iface, DWORD *count) {
  Sample *me = sample_of(iface);
  if (!count) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  *count = me->buffer_count;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI sample_GetBufferByIndex(IMFSample *iface, DWORD index, IMFMediaBuffer **buffer) {
  Sample *me = sample_of(iface);
  HRESULT hr = S_OK;
  if (!buffer) return E_INVALIDARG;
  *buffer = NULL;
  EnterCriticalSection(&me->store.cs);
  if (index >= me->buffer_count) hr = E_INVALIDARG;
  else {
    *buffer = me->buffers[index];
    IMFMediaBuffer_AddRef(*buffer);
  }
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
/* The sum of the buffers' current lengths, or 0 when it does not fit 32 bits (with *overflow set). The lock is held. */
static DWORD sample_total_length(Sample *me, BOOL *overflow) {
  UINT64 total = 0;
  for (DWORD i = 0; i < me->buffer_count; ++i) {
    DWORD length = 0;
    if (SUCCEEDED(IMFMediaBuffer_GetCurrentLength(me->buffers[i], &length))) total += length;
  }
  *overflow = total > 0xffffffffu;
  return *overflow ? 0 : (DWORD)total;
}
/* Copies the data of every buffer, in order, to `dest` (room for `room` bytes); the bytes copied. The lock is held. */
static HRESULT sample_copy_out(Sample *me, BYTE *dest, DWORD room, DWORD *copied) {
  HRESULT hr = S_OK;
  *copied = 0;
  for (DWORD i = 0; i < me->buffer_count && SUCCEEDED(hr); ++i) {
    BYTE *source = NULL;
    DWORD length = 0;
    if (FAILED(hr = IMFMediaBuffer_Lock(me->buffers[i], &source, NULL, &length))) break;
    if (length > room - *copied) hr = MF_E_BUFFERTOOSMALL;
    else {
      memcpy(dest + *copied, source, length);
      *copied += length;
    }
    IMFMediaBuffer_Unlock(me->buffers[i]);
  }
  return hr;
}
/* A sample of several buffers becomes a sample of one that holds all their data; a sample of one buffer keeps it. Either way that buffer is returned. */
static HRESULT WINAPI sample_ConvertToContiguousBuffer(IMFSample *iface, IMFMediaBuffer **buffer) {
  Sample *me = sample_of(iface);
  HRESULT hr = S_OK;
  if (buffer) *buffer = NULL;
  EnterCriticalSection(&me->store.cs);
  if (!me->buffer_count) hr = E_UNEXPECTED;
  else if (me->buffer_count > 1) {
    IMFMediaBuffer *joined = NULL;
    BOOL overflow = FALSE;
    const DWORD total = sample_total_length(me, &overflow);
    if (overflow) hr = E_OUTOFMEMORY;
    else if (SUCCEEDED(hr = MFCreateMemoryBuffer(total, &joined))) {
      BYTE *dest = NULL;
      DWORD copied = 0;
      if (SUCCEEDED(hr = IMFMediaBuffer_Lock(joined, &dest, NULL, NULL))) {
        hr = sample_copy_out(me, dest, total, &copied);
        IMFMediaBuffer_Unlock(joined);
      }
      if (SUCCEEDED(hr)) hr = IMFMediaBuffer_SetCurrentLength(joined, copied);
      if (SUCCEEDED(hr)) {
        for (DWORD i = 0; i < me->buffer_count; ++i) IMFMediaBuffer_Release(me->buffers[i]);
        me->buffers[0] = joined;
        me->buffer_count = 1;
      } else IMFMediaBuffer_Release(joined);
    }
  }
  if (SUCCEEDED(hr) && buffer) {
    *buffer = me->buffers[0];
    IMFMediaBuffer_AddRef(*buffer);
  }
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static HRESULT WINAPI sample_AddBuffer(IMFSample *iface, IMFMediaBuffer *buffer) {
  Sample *me = sample_of(iface);
  HRESULT hr = S_OK;
  if (!buffer) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  if (me->buffer_count == me->buffer_capacity) {
    const DWORD capacity = me->buffer_capacity ? me->buffer_capacity * 2 : 4;
    IMFMediaBuffer **buffers = capacity > me->buffer_capacity ? mf_realloc_array(me->buffers, capacity, sizeof *buffers) : NULL;
    if (!buffers) hr = E_OUTOFMEMORY;
    else {
      me->buffers = buffers;
      me->buffer_capacity = capacity;
    }
  }
  if (SUCCEEDED(hr)) {
    me->buffers[me->buffer_count++] = buffer;
    IMFMediaBuffer_AddRef(buffer);
  }
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static HRESULT WINAPI sample_RemoveBufferByIndex(IMFSample *iface, DWORD index) {
  Sample *me = sample_of(iface);
  IMFMediaBuffer *removed = NULL;
  EnterCriticalSection(&me->store.cs);
  if (index < me->buffer_count) {
    removed = me->buffers[index];
    memmove(&me->buffers[index], &me->buffers[index + 1], (SIZE_T)(me->buffer_count - index - 1) * sizeof *me->buffers);
    --me->buffer_count;
  }
  LeaveCriticalSection(&me->store.cs);
  if (!removed) return E_INVALIDARG;
  IMFMediaBuffer_Release(removed);
  return S_OK;
}
static HRESULT WINAPI sample_RemoveAllBuffers(IMFSample *iface) {
  Sample *me = sample_of(iface);
  EnterCriticalSection(&me->store.cs);
  IMFMediaBuffer **buffers = me->buffers;
  const DWORD count = me->buffer_count;
  me->buffers = NULL;
  me->buffer_count = me->buffer_capacity = 0;
  LeaveCriticalSection(&me->store.cs);
  for (DWORD i = 0; i < count; ++i) IMFMediaBuffer_Release(buffers[i]);
  mf_free(buffers);
  return S_OK;
}
static HRESULT WINAPI sample_GetTotalLength(IMFSample *iface, DWORD *total) {
  Sample *me = sample_of(iface);
  BOOL overflow = FALSE;
  if (!total) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  *total = sample_total_length(me, &overflow);
  LeaveCriticalSection(&me->store.cs);
  return overflow ? HRESULT_FROM_WIN32(ERROR_ARITHMETIC_OVERFLOW) : S_OK;
}
/* The sample's data into one buffer of the caller's, whose current length becomes the bytes copied. A buffer with too little room is MF_E_BUFFERTOOSMALL.
 * A picture goes into a 2D buffer row by row (its contiguous form is what the sample holds). */
static HRESULT WINAPI sample_CopyToBuffer(IMFSample *iface, IMFMediaBuffer *buffer) {
  Sample *me = sample_of(iface);
  IMF2DBuffer *picture = NULL;
  DWORD room = 0, copied = 0, contiguous = 0;
  BOOL overflow = FALSE;
  BYTE *dest = NULL;
  HRESULT hr;
  if (!buffer) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  const DWORD total = sample_total_length(me, &overflow);
  if (overflow) hr = MF_E_BUFFERTOOSMALL;
  else if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture)) && picture &&
           SUCCEEDED(IMF2DBuffer_GetContiguousLength(picture, &contiguous)) && contiguous == total && total) {
    BYTE *block = mf_alloc(total);
    if (!block) hr = E_OUTOFMEMORY;
    else {
      if (SUCCEEDED(hr = sample_copy_out(me, block, total, &copied))) hr = IMF2DBuffer_ContiguousCopyFrom(picture, block, total);
      mf_free(block);
    }
    if (SUCCEEDED(hr)) {
      DWORD max_length = 0;
      IMFMediaBuffer_GetMaxLength(buffer, &max_length);
      IMFMediaBuffer_SetCurrentLength(buffer, total < max_length ? total : max_length);
    }
  } else if (FAILED(hr = IMFMediaBuffer_GetMaxLength(buffer, &room))) {
  } else if (room < total) hr = MF_E_BUFFERTOOSMALL;
  else if (SUCCEEDED(hr = IMFMediaBuffer_Lock(buffer, &dest, &room, NULL))) {
    hr = room < total ? MF_E_BUFFERTOOSMALL : sample_copy_out(me, dest, room, &copied);
    IMFMediaBuffer_Unlock(buffer);
    if (SUCCEEDED(hr)) hr = IMFMediaBuffer_SetCurrentLength(buffer, copied);
  }
  if (picture) IMF2DBuffer_Release(picture);
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static const IMFSampleVtbl sample_vtbl = {
  sample_QueryInterface, sample_AddRef, sample_Release, ATTR_METHODS(IMFSample),
  sample_GetSampleFlags, sample_SetSampleFlags, sample_GetSampleTime, sample_SetSampleTime, sample_GetSampleDuration, sample_SetSampleDuration, sample_GetBufferCount,
  sample_GetBufferByIndex, sample_ConvertToContiguousBuffer, sample_AddBuffer, sample_RemoveBufferByIndex, sample_RemoveAllBuffers, sample_GetTotalLength,
  sample_CopyToBuffer,
};

/* IMFTrackedSample */
static Sample *sample_of_tracked(IMFTrackedSample *iface) { return CONTAINING_RECORD(iface, Sample, IMFTrackedSample_iface); }
static HRESULT WINAPI tracked_QueryInterface(IMFTrackedSample *iface, REFIID riid, void **out) { return sample_QueryInterface((IMFSample *)&sample_of_tracked(iface)->face, riid, out); }
static ULONG WINAPI tracked_AddRef(IMFTrackedSample *iface) { return sample_AddRef((IMFSample *)&sample_of_tracked(iface)->face); }
static ULONG WINAPI tracked_Release(IMFTrackedSample *iface) { return sample_Release((IMFSample *)&sample_of_tracked(iface)->face); }
/* The callback to invoke when the sample's last outside reference is released. Its result's object is the sample. One callback at a time:
 * MF_E_NOTACCEPTING while one is set and has not been invoked. */
static HRESULT WINAPI tracked_SetAllocator(IMFTrackedSample *iface, IMFAsyncCallback *allocator, IUnknown *state) {
  Sample *me = sample_of_tracked(iface);
  IMFAsyncResult *result = NULL;
  HRESULT hr;
  if (!allocator) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  if (me->tracked_result) hr = MF_E_NOTACCEPTING;
  else if (SUCCEEDED(hr = MFCreateAsyncResult((IUnknown *)&me->face, allocator, state, &result))) {
    me->tracked_result = result;
    /* (the result holds the sample as its object, and once more when the sample is also the state) */
    me->tracked_refs = 1 + (state == (IUnknown *)&me->face || state == (IUnknown *)&me->IMFTrackedSample_iface);
  }
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
static const IMFTrackedSampleVtbl tracked_vtbl = {tracked_QueryInterface, tracked_AddRef, tracked_Release, tracked_SetAllocator};

static Sample *sample_new(BOOL tracked) {
  Sample *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  me->face.vtbl = &sample_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->IMFTrackedSample_iface.lpVtbl = (void *)&tracked_vtbl;
  me->ref = 1;
  me->tracked = tracked;
  store_init(&me->store);
  return me;
}
EXPORT HRESULT WINAPI MFCreateSample(IMFSample **sample) {
  if (!sample) return E_INVALIDARG;
  *sample = NULL;
  Sample *me = sample_new(FALSE);
  if (!me) return E_OUTOFMEMORY;
  *sample = (IMFSample *)&me->face;
  return S_OK;
}
EXPORT HRESULT WINAPI MFCreateTrackedSample(IMFTrackedSample **sample) {
  if (!sample) return E_INVALIDARG;
  *sample = NULL;
  Sample *me = sample_new(TRUE);
  if (!me) return E_OUTOFMEMORY;
  *sample = &me->IMFTrackedSample_iface;
  return S_OK;
}

/* ---- The video sample allocator ----
 * A pool of tracked samples, each with the buffers of one picture of the media type it was initialized for: textures of the device manager's Direct3D 11
 * device when it has one (SetDirectXManager), else pictures in memory. A sample that is allocated is on the used list; when the program releases it, its
 * callback (this object, on a work queue) puts it back on the free list and tells the program's IMFVideoSampleAllocatorNotify. Samples up to the maximum
 * are made as they are asked for; the initial number is made at once. */

typedef struct PooledSample {
  struct PooledSample *next;
  IMFSample *sample;
} PooledSample;
typedef struct SampleAllocator {
  IMFVideoSampleAllocatorEx IMFVideoSampleAllocatorEx_iface;
  IMFVideoSampleAllocatorCallback IMFVideoSampleAllocatorCallback_iface;
  IMFAsyncCallback tracking_callback;
  LONG ref;
  CRITICAL_SECTION cs;
  IUnknown *manager_unknown;      /* what SetDirectXManager was given */
  IMFDXGIDeviceManager *manager;      /* ... when it is a DXGI device manager */
  HANDLE device_handle;
  IMFVideoSampleAllocatorNotify *notify;
  PooledSample *free_samples, *used_samples;
  BOOL initialized;
  DWORD free_count;      /* what GetFreeSampleCount says: the free samples and the ones not made yet */
  DWORD unmade;      /* samples that may still be made */
  /* the picture every sample holds */
  DWORD width, height, format, buffers_per_sample;
  BOOL bottom_up;
  D3D11_USAGE usage;
  UINT bind_flags, misc_flags;
} SampleAllocator;

static SampleAllocator *allocator_of(IMFVideoSampleAllocatorEx *iface) { return CONTAINING_RECORD(iface, SampleAllocator, IMFVideoSampleAllocatorEx_iface); }

static HRESULT WINAPI allocator_QueryInterface(IMFVideoSampleAllocatorEx *iface, REFIID riid, void **out) {
  SampleAllocator *me = allocator_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (guid_equal(riid, &IID_IMFVideoSampleAllocatorEx) || guid_equal(riid, &IID_IMFVideoSampleAllocator) || guid_equal(riid, &IID_IUnknown)) *out = &me->IMFVideoSampleAllocatorEx_iface;
  else if (guid_equal(riid, &IID_IMFVideoSampleAllocatorCallback)) *out = &me->IMFVideoSampleAllocatorCallback_iface;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI allocator_AddRef(IMFVideoSampleAllocatorEx *iface) { return (ULONG)InterlockedIncrement(&allocator_of(iface)->ref); }
/* Takes the free samples out of the allocator (the lock is held) for the caller to release outside the lock, and forgets the used ones: those are the
 * program's (the list holds no reference to a sample that is out), and end when it releases them. */
static PooledSample *allocator_take_samples(SampleAllocator *me) {
  PooledSample *free_samples = me->free_samples;
  while (me->used_samples) {
    PooledSample *next = me->used_samples->next;
    mf_free(me->used_samples);
    me->used_samples = next;
  }
  me->free_samples = NULL;
  me->free_count = me->unmade = 0;
  me->initialized = FALSE;
  return free_samples;
}
static void pooled_release_all(PooledSample *list) {
  while (list) {
    PooledSample *next = list->next;
    IMFSample_Release(list->sample);
    mf_free(list);
    list = next;
  }
}
static void allocator_close_device(SampleAllocator *me) {
  if (me->manager && me->device_handle) IMFDXGIDeviceManager_CloseDeviceHandle(me->manager, me->device_handle);
  me->device_handle = NULL;
}
static ULONG WINAPI allocator_Release(IMFVideoSampleAllocatorEx *iface) {
  SampleAllocator *me = allocator_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    pooled_release_all(allocator_take_samples(me));
    allocator_close_device(me);
    if (me->manager) IMFDXGIDeviceManager_Release(me->manager);
    if (me->manager_unknown) IUnknown_Release(me->manager_unknown);
    if (me->notify) IMFVideoSampleAllocatorNotify_Release(me->notify);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The manager must be a DXGI device manager or a Direct3D 9 one (E_NOINTERFACE for anything else); NULL goes back to memory. Samples made after the next
 * initialization use it. */
static HRESULT WINAPI allocator_SetDirectXManager(IMFVideoSampleAllocatorEx *iface, IUnknown *manager) {
  SampleAllocator *me = allocator_of(iface);
  IMFDXGIDeviceManager *dxgi = NULL;
  IUnknown *d3d9 = NULL;
  if (manager && FAILED(IUnknown_QueryInterface(manager, &IID_IMFDXGIDeviceManager, (void **)&dxgi))) {
    dxgi = NULL;
    if (FAILED(IUnknown_QueryInterface(manager, &IID_IDirect3DDeviceManager9, (void **)&d3d9))) return E_NOINTERFACE;
    IUnknown_Release(d3d9);
  }
  EnterCriticalSection(&me->cs);
  allocator_close_device(me);
  IUnknown *old_unknown = me->manager_unknown;
  IMFDXGIDeviceManager *old_manager = me->manager;
  if ((me->manager_unknown = manager)) IUnknown_AddRef(manager);
  me->manager = dxgi;
  LeaveCriticalSection(&me->cs);
  if (old_manager) IMFDXGIDeviceManager_Release(old_manager);
  if (old_unknown) IUnknown_Release(old_unknown);
  return S_OK;
}
static HRESULT WINAPI allocator_UninitializeSampleAllocator(IMFVideoSampleAllocatorEx *iface) {
  SampleAllocator *me = allocator_of(iface);
  EnterCriticalSection(&me->cs);
  PooledSample *samples = allocator_take_samples(me);
  allocator_close_device(me);
  LeaveCriticalSection(&me->cs);
  pooled_release_all(samples);
  return S_OK;
}
/* One sample with its buffers. The lock is held. */
static HRESULT allocator_make_sample(SampleAllocator *me, IMFSample **out) {
  IMFTrackedSample *tracked = NULL;
  IMFSample *sample = NULL;
  ID3D11Device *device = NULL;
  HRESULT hr;
  *out = NULL;
  if (FAILED(hr = MFCreateTrackedSample(&tracked))) return hr;
  hr = IMFTrackedSample_QueryInterface(tracked, &IID_IMFSample, (void **)&sample);
  IMFTrackedSample_Release(tracked);
  if (FAILED(hr)) return hr;
  if (me->manager) {
    /* (a device that was reset since the handle was opened: a new handle for the new device) */
    if (me->device_handle && IMFDXGIDeviceManager_TestDevice(me->manager, me->device_handle) == MF_E_DXGI_NEW_VIDEO_DEVICE) allocator_close_device(me);
    if (!me->device_handle) hr = IMFDXGIDeviceManager_OpenDeviceHandle(me->manager, &me->device_handle);
    if (SUCCEEDED(hr)) hr = IMFDXGIDeviceManager_GetVideoService(me->manager, me->device_handle, &IID_ID3D11Device, (void **)&device);
  }
  for (DWORD i = 0; i < me->buffers_per_sample && SUCCEEDED(hr); ++i) {
    IMFMediaBuffer *buffer = NULL;
    if (device) {
      D3D11_TEXTURE2D_DESC desc;
      ID3D11Texture2D *texture = NULL;
      memset(&desc, 0, sizeof desc);
      desc.Width = me->width;
      desc.Height = me->height;
      desc.MipLevels = desc.ArraySize = 1;
      desc.Format = MFMapDX9FormatToDXGIFormat(me->format);
      desc.SampleDesc.Count = 1;
      desc.Usage = me->usage;
      desc.BindFlags = me->bind_flags;
      desc.MiscFlags = me->misc_flags;
      if (me->usage == D3D11_USAGE_DYNAMIC) desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      else if (me->usage == D3D11_USAGE_STAGING) desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      if (desc.Format == DXGI_FORMAT_UNKNOWN) hr = MF_E_INVALIDMEDIATYPE;
      else if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture))) {
        hr = MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)texture, 0, me->bottom_up, &buffer);
        ID3D11Texture2D_Release(texture);
      }
    } else hr = MFCreate2DMediaBuffer(me->width, me->height, me->format, me->bottom_up, &buffer);
    if (SUCCEEDED(hr)) {
      hr = IMFSample_AddBuffer(sample, buffer);
      IMFMediaBuffer_Release(buffer);
    }
  }
  if (device) ID3D11Device_Release(device);
  if (FAILED(hr)) IMFSample_Release(sample);
  else *out = sample;
  return hr;
}
static HRESULT allocator_initialize(SampleAllocator *me, DWORD initial, DWORD maximum, IMFAttributes *attributes, IMFMediaType *type) {
  GUID major, subtype;
  UINT64 frame = 0;
  HRESULT hr;
  if (!type) return E_INVALIDARG;
  if (FAILED(IMFMediaType_GetMajorType(type, &major)) || !guid_equal(&major, &MFMediaType_Video)) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &frame)) || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return MF_E_INVALIDMEDIATYPE;
  const VideoFormat *f = video_format_of_subtype(&subtype);
  if (!f || !(frame >> 32) || !(DWORD)frame) return MF_E_INVALIDMEDIATYPE;
  if (!initial) initial = 1;
  if (initial > maximum) return E_INVALIDARG;
  UINT32 buffers = 1, usage = D3D11_USAGE_DEFAULT, bind = 0, shared = 0, shared_no_mutex = 0;
  const BOOL has_bind = attributes && SUCCEEDED(IMFAttributes_GetUINT32(attributes, &MF_SA_D3D11_BINDFLAGS, &bind));
  if (attributes) {
    IMFAttributes_GetUINT32(attributes, &MF_SA_BUFFERS_PER_SAMPLE, &buffers);
    IMFAttributes_GetUINT32(attributes, &MF_SA_D3D11_USAGE, &usage);
    IMFAttributes_GetUINT32(attributes, &MF_SA_D3D11_SHARED, &shared);
    IMFAttributes_GetUINT32(attributes, &MF_SA_D3D11_SHARED_WITHOUT_MUTEX, &shared_no_mutex);
  }
  if (!buffers || buffers > 16 || usage > D3D11_USAGE_STAGING) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  PooledSample *old = allocator_take_samples(me);
  allocator_close_device(me);
  me->width = (DWORD)(frame >> 32);
  me->height = (DWORD)frame;
  me->format = f->format;
  me->bottom_up = !f->yuv && (LONG)type_u32(type, &MF_MT_DEFAULT_STRIDE, 0) < 0;
  me->buffers_per_sample = buffers;
  me->usage = (D3D11_USAGE)usage;
  /* (a texture a decoder or processor writes and a shader reads, unless the caller says what it is for; a staging texture is bound to nothing) */
  me->bind_flags = usage == D3D11_USAGE_STAGING ? 0 : has_bind ? bind : D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  me->misc_flags = shared ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : shared_no_mutex ? D3D11_RESOURCE_MISC_SHARED : 0;
  hr = S_OK;
  for (DWORD i = 0; i < initial && SUCCEEDED(hr); ++i) {
    PooledSample *entry = mf_calloc(sizeof *entry);
    if (!entry) hr = E_OUTOFMEMORY;
    else if (FAILED(hr = allocator_make_sample(me, &entry->sample))) mf_free(entry);
    else {
      entry->next = me->free_samples;
      me->free_samples = entry;
    }
  }
  PooledSample *failed = NULL;
  if (SUCCEEDED(hr)) {
    me->initialized = TRUE;
    me->free_count = maximum;
    me->unmade = maximum - initial;
  } else failed = allocator_take_samples(me);
  LeaveCriticalSection(&me->cs);
  pooled_release_all(old);
  pooled_release_all(failed);
  return hr;
}
static HRESULT WINAPI allocator_InitializeSampleAllocator(IMFVideoSampleAllocatorEx *iface, DWORD count, IMFMediaType *type) {
  return allocator_initialize(allocator_of(iface), count, count ? count : 1, NULL, type);
}
/* A free sample, or a new one while fewer than the maximum exist. MF_E_NOT_INITIALIZED before the allocator was initialized,
 * MF_E_SAMPLEALLOCATOR_EMPTY when every sample is with the program. */
static HRESULT WINAPI allocator_AllocateSample(IMFVideoSampleAllocatorEx *iface, IMFSample **sample) {
  SampleAllocator *me = allocator_of(iface);
  IMFTrackedSample *tracked = NULL;
  PooledSample *entry = NULL;
  HRESULT hr = S_OK;
  if (!sample) return E_POINTER;
  *sample = NULL;
  EnterCriticalSection(&me->cs);
  if (!me->initialized) hr = MF_E_NOT_INITIALIZED;
  else if (me->free_samples) {
    entry = me->free_samples;
    me->free_samples = entry->next;
  } else if (!me->unmade) hr = MF_E_SAMPLEALLOCATOR_EMPTY;
  else if (!(entry = mf_calloc(sizeof *entry))) hr = E_OUTOFMEMORY;
  else if (FAILED(hr = allocator_make_sample(me, &entry->sample))) {
    mf_free(entry);
    entry = NULL;
  } else --me->unmade;
  if (entry) {
    /* The sample comes back through this object's callback when the program releases it. The list's own reference is what keeps it alive then. */
    if (SUCCEEDED(hr = IMFSample_QueryInterface(entry->sample, &IID_IMFTrackedSample, (void **)&tracked))) {
      hr = IMFTrackedSample_SetAllocator(tracked, &me->tracking_callback, NULL);
      IMFTrackedSample_Release(tracked);
    }
    if (SUCCEEDED(hr)) {
      entry->next = me->used_samples;
      me->used_samples = entry;
      --me->free_count;
      /* (the program's reference is the list's: the list holds the sample by pointer alone while it is out, and gets a reference back with the callback's
       * result, which holds one for as long as it runs) */
      *sample = entry->sample;
    } else {
      entry->next = me->free_samples;
      me->free_samples = entry;
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI allocator_InitializeSampleAllocatorEx(IMFVideoSampleAllocatorEx *iface, DWORD initial, DWORD maximum, IMFAttributes *attributes, IMFMediaType *type) {
  return allocator_initialize(allocator_of(iface), initial, maximum, attributes, type);
}
static const IMFVideoSampleAllocatorExVtbl allocator_vtbl = {
  allocator_QueryInterface, allocator_AddRef, allocator_Release, allocator_SetDirectXManager, allocator_UninitializeSampleAllocator, allocator_InitializeSampleAllocator,
  allocator_AllocateSample, allocator_InitializeSampleAllocatorEx,
};

/* IMFVideoSampleAllocatorCallback */
static SampleAllocator *allocator_of_callback(IMFVideoSampleAllocatorCallback *iface) { return CONTAINING_RECORD(iface, SampleAllocator, IMFVideoSampleAllocatorCallback_iface); }
static HRESULT WINAPI allocator_callback_QueryInterface(IMFVideoSampleAllocatorCallback *iface, REFIID riid, void **out) {
  return allocator_QueryInterface(&allocator_of_callback(iface)->IMFVideoSampleAllocatorEx_iface, riid, out);
}
static ULONG WINAPI allocator_callback_AddRef(IMFVideoSampleAllocatorCallback *iface) { return allocator_AddRef(&allocator_of_callback(iface)->IMFVideoSampleAllocatorEx_iface); }
static ULONG WINAPI allocator_callback_Release(IMFVideoSampleAllocatorCallback *iface) { return allocator_Release(&allocator_of_callback(iface)->IMFVideoSampleAllocatorEx_iface); }
static HRESULT WINAPI allocator_callback_SetCallback(IMFVideoSampleAllocatorCallback *iface, IMFVideoSampleAllocatorNotify *notify) {
  SampleAllocator *me = allocator_of_callback(iface);
  EnterCriticalSection(&me->cs);
  IMFVideoSampleAllocatorNotify *old = me->notify;
  if ((me->notify = notify)) IMFVideoSampleAllocatorNotify_AddRef(notify);
  LeaveCriticalSection(&me->cs);
  if (old) IMFVideoSampleAllocatorNotify_Release(old);
  return S_OK;
}
static HRESULT WINAPI allocator_callback_GetFreeSampleCount(IMFVideoSampleAllocatorCallback *iface, LONG *count) {
  SampleAllocator *me = allocator_of_callback(iface);
  if (!count) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *count = (LONG)me->free_count;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static const IMFVideoSampleAllocatorCallbackVtbl allocator_callback_vtbl = {
  allocator_callback_QueryInterface, allocator_callback_AddRef, allocator_callback_Release, allocator_callback_SetCallback, allocator_callback_GetFreeSampleCount,
};

/* The callback of the allocator's tracked samples: the program released one. */
static SampleAllocator *allocator_of_tracking(IMFAsyncCallback *iface) { return CONTAINING_RECORD(iface, SampleAllocator, tracking_callback); }
static HRESULT WINAPI tracking_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAsyncCallback) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI tracking_AddRef(IMFAsyncCallback *iface) { return allocator_AddRef(&allocator_of_tracking(iface)->IMFVideoSampleAllocatorEx_iface); }
static ULONG WINAPI tracking_Release(IMFAsyncCallback *iface) { return allocator_Release(&allocator_of_tracking(iface)->IMFVideoSampleAllocatorEx_iface); }
static HRESULT WINAPI tracking_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) { return E_NOTIMPL; }
static HRESULT WINAPI tracking_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  SampleAllocator *me = allocator_of_tracking(iface);
  IMFVideoSampleAllocatorNotify *notify = NULL;
  IUnknown *object = NULL;
  IMFSample *sample = NULL;
  BOOL returned = FALSE;
  if (FAILED(IMFAsyncResult_GetObject(result, &object))) return E_UNEXPECTED;
  if (SUCCEEDED(IUnknown_QueryInterface(object, &IID_IMFSample, (void **)&sample))) {
    EnterCriticalSection(&me->cs);
    for (PooledSample **link = &me->used_samples; *link; link = &(*link)->next) {
      if ((*link)->sample != sample) continue;
      PooledSample *entry = *link;
      *link = entry->next;
      entry->next = me->free_samples;
      me->free_samples = entry;
      ++me->free_count;
      returned = TRUE;      /* (the reference from the QueryInterface above is the free list's now) */
      break;
    }
    if (returned && (notify = me->notify)) IMFVideoSampleAllocatorNotify_AddRef(notify);
    LeaveCriticalSection(&me->cs);
    if (!returned) IMFSample_Release(sample);      /* (a sample of a pool that was uninitialized meanwhile: it ends with the result) */
  }
  IUnknown_Release(object);
  if (notify) {
    IMFVideoSampleAllocatorNotify_NotifyRelease(notify);
    IMFVideoSampleAllocatorNotify_Release(notify);
  }
  return S_OK;
}
static const IMFAsyncCallbackVtbl tracking_vtbl = {tracking_QueryInterface, tracking_AddRef, tracking_Release, tracking_GetParameters, tracking_Invoke};

EXPORT HRESULT WINAPI MFCreateVideoSampleAllocatorEx(REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  SampleAllocator *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFVideoSampleAllocatorEx_iface.lpVtbl = (void *)&allocator_vtbl;
  me->IMFVideoSampleAllocatorCallback_iface.lpVtbl = (void *)&allocator_callback_vtbl;
  me->tracking_callback.lpVtbl = (void *)&tracking_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  const HRESULT hr = allocator_QueryInterface(&me->IMFVideoSampleAllocatorEx_iface, riid, out);
  allocator_Release(&me->IMFVideoSampleAllocatorEx_iface);
  return hr;
}
