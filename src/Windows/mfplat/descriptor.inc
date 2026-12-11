/* mfplat.dll: stream descriptors and presentation descriptors, and the serialized form of a presentation. Included by mfplat.c.
 *
 * A stream descriptor (IMFStreamDescriptor, an attribute store) has an identifier and a media type handler (IMFMediaTypeHandler) over the media types it
 * was made with; a presentation descriptor (IMFPresentationDescriptor, an attribute store) has a list of stream descriptors, each selected or not. */

/* ---- IMFStreamDescriptor and its IMFMediaTypeHandler ---- */

typedef struct StreamDescriptor {
  Face face;      /* IMFStreamDescriptor */
  IMFMediaTypeHandler IMFMediaTypeHandler_iface;
  LONG ref;
  AttrStore store;      /* (its lock guards `current` as well) */
  DWORD id;
  IMFMediaType **types;      /* (fixed when the descriptor is made) */
  DWORD type_count;
  IMFMediaType *current;
} StreamDescriptor;

static StreamDescriptor *sd_of(IMFStreamDescriptor *iface) { return ((Face *)iface)->owner; }
static StreamDescriptor *sd_of_handler(IMFMediaTypeHandler *iface) { return CONTAINING_RECORD(iface, StreamDescriptor, IMFMediaTypeHandler_iface); }

static HRESULT WINAPI sd_QueryInterface(IMFStreamDescriptor *iface, REFIID riid, void **out) {
  StreamDescriptor *me = sd_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (guid_equal(riid, &IID_IMFStreamDescriptor) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) *out = &me->face;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI sd_AddRef(IMFStreamDescriptor *iface) { return (ULONG)InterlockedIncrement(&sd_of(iface)->ref); }
static ULONG WINAPI sd_Release(IMFStreamDescriptor *iface) {
  StreamDescriptor *me = sd_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->current) IMFMediaType_Release(me->current);
    for (DWORD i = 0; i < me->type_count; ++i) IMFMediaType_Release(me->types[i]);
    mf_free(me->types);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI sd_GetStreamIdentifier(IMFStreamDescriptor *iface, DWORD *id) {
  if (!id) return E_POINTER;
  *id = sd_of(iface)->id;
  return S_OK;
}
static HRESULT WINAPI sd_GetMediaTypeHandler(IMFStreamDescriptor *iface, IMFMediaTypeHandler **handler) {
  StreamDescriptor *me = sd_of(iface);
  if (!handler) return E_POINTER;
  *handler = &me->IMFMediaTypeHandler_iface;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static const IMFStreamDescriptorVtbl sd_vtbl = {
  sd_QueryInterface, sd_AddRef, sd_Release, ATTR_METHODS(IMFStreamDescriptor), sd_GetStreamIdentifier, sd_GetMediaTypeHandler,
};

/* (the handler is a part of the descriptor: one reference count, and its IUnknown is its own interface) */
static HRESULT WINAPI sdhandler_QueryInterface(IMFMediaTypeHandler *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (!guid_equal(riid, &IID_IMFMediaTypeHandler) && !guid_equal(riid, &IID_IUnknown)) return E_NOINTERFACE;
  *out = iface;
  InterlockedIncrement(&sd_of_handler(iface)->ref);
  return S_OK;
}
static ULONG WINAPI sdhandler_AddRef(IMFMediaTypeHandler *iface) { return (ULONG)InterlockedIncrement(&sd_of_handler(iface)->ref); }
static ULONG WINAPI sdhandler_Release(IMFMediaTypeHandler *iface) { return sd_Release((IMFStreamDescriptor *)&sd_of_handler(iface)->face); }
/* A type is supported when one of the descriptor's types has its major type, its subtype and its format data (IMFMediaType::IsEqual). There is no closest
 * match to offer: *closest is NULL. */
static HRESULT WINAPI sdhandler_IsMediaTypeSupported(IMFMediaTypeHandler *iface, IMFMediaType *type, IMFMediaType **closest) {
  StreamDescriptor *me = sd_of_handler(iface);
  const DWORD wanted = MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_DATA;
  GUID major;
  if (closest) *closest = NULL;
  if (!type) return E_POINTER;
  if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major))) return MF_E_INVALIDMEDIATYPE;
  for (DWORD i = 0; i < me->type_count; ++i) {
    DWORD flags = 0;
    if (SUCCEEDED(IMFMediaType_IsEqual(me->types[i], type, &flags)) && (flags & wanted) == wanted) return S_OK;
  }
  return MF_E_INVALIDMEDIATYPE;
}
static HRESULT WINAPI sdhandler_GetMediaTypeCount(IMFMediaTypeHandler *iface, DWORD *count) {
  if (!count) return E_POINTER;
  *count = sd_of_handler(iface)->type_count;
  return S_OK;
}
static HRESULT WINAPI sdhandler_GetMediaTypeByIndex(IMFMediaTypeHandler *iface, DWORD index, IMFMediaType **type) {
  StreamDescriptor *me = sd_of_handler(iface);
  if (!type) return E_POINTER;
  *type = NULL;
  if (index >= me->type_count) return MF_E_NO_MORE_TYPES;
  *type = me->types[index];
  IMFMediaType_AddRef(*type);
  return S_OK;
}
static HRESULT WINAPI sdhandler_SetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType *type) {
  StreamDescriptor *me = sd_of_handler(iface);
  if (!type) return E_POINTER;
  IMFMediaType_AddRef(type);
  EnterCriticalSection(&me->store.cs);
  IMFMediaType *old = me->current;
  me->current = type;
  LeaveCriticalSection(&me->store.cs);
  if (old) IMFMediaType_Release(old);
  return S_OK;
}
static HRESULT WINAPI sdhandler_GetCurrentMediaType(IMFMediaTypeHandler *iface, IMFMediaType **type) {
  StreamDescriptor *me = sd_of_handler(iface);
  HRESULT hr = S_OK;
  if (!type) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  if ((*type = me->current)) IMFMediaType_AddRef(*type);
  else hr = MF_E_NOT_INITIALIZED;
  LeaveCriticalSection(&me->store.cs);
  return hr;
}
/* The major type of the current media type, or, while none is set, of the descriptor's first type. */
static HRESULT WINAPI sdhandler_GetMajorType(IMFMediaTypeHandler *iface, GUID *major) {
  StreamDescriptor *me = sd_of_handler(iface);
  if (!major) return E_POINTER;
  EnterCriticalSection(&me->store.cs);
  IMFMediaType *type = me->current ? me->current : me->types[0];
  IMFMediaType_AddRef(type);
  LeaveCriticalSection(&me->store.cs);
  const HRESULT hr = IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, major);
  IMFMediaType_Release(type);
  return hr;
}
static const IMFMediaTypeHandlerVtbl sdhandler_vtbl = {
  sdhandler_QueryInterface, sdhandler_AddRef, sdhandler_Release, sdhandler_IsMediaTypeSupported, sdhandler_GetMediaTypeCount, sdhandler_GetMediaTypeByIndex,
  sdhandler_SetCurrentMediaType, sdhandler_GetCurrentMediaType, sdhandler_GetMajorType,
};

/* A descriptor has at least one media type. */
EXPORT HRESULT WINAPI MFCreateStreamDescriptor(DWORD id, DWORD count, IMFMediaType **types, IMFStreamDescriptor **descriptor) {
  if (!descriptor) return E_POINTER;
  *descriptor = NULL;
  if (!count || !types) return E_INVALIDARG;
  for (DWORD i = 0; i < count; ++i)
    if (!types[i]) return E_INVALIDARG;
  StreamDescriptor *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  if (!(me->types = mf_realloc_array(NULL, count, sizeof *me->types))) {
    mf_free(me);
    return E_OUTOFMEMORY;
  }
  me->face.vtbl = &sd_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->IMFMediaTypeHandler_iface.lpVtbl = (IMFMediaTypeHandlerVtbl *)&sdhandler_vtbl;
  me->ref = 1;
  me->id = id;
  store_init(&me->store);
  for (DWORD i = 0; i < count; ++i) {
    me->types[i] = types[i];
    IMFMediaType_AddRef(types[i]);
  }
  me->type_count = count;
  *descriptor = (IMFStreamDescriptor *)&me->face;
  return S_OK;
}

/* ---- IMFPresentationDescriptor ---- */

typedef struct PresentedStream {
  IMFStreamDescriptor *descriptor;
  BOOL selected;
} PresentedStream;
typedef struct PresentationDescriptor {
  Face face;      /* IMFPresentationDescriptor */
  LONG ref;
  AttrStore store;      /* (its lock guards the selection as well) */
  PresentedStream *streams;
  DWORD count;
} PresentationDescriptor;

static PresentationDescriptor *pd_of(IMFPresentationDescriptor *iface) { return ((Face *)iface)->owner; }
static HRESULT pd_new(DWORD count, IMFStreamDescriptor **descriptors, PresentationDescriptor **out);

static HRESULT WINAPI pd_QueryInterface(IMFPresentationDescriptor *iface, REFIID riid, void **out) {
  PresentationDescriptor *me = pd_of(iface);
  if (!out) return E_POINTER;
  *out = NULL;
  if (!riid) return E_INVALIDARG;
  if (guid_equal(riid, &IID_IMFPresentationDescriptor) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) *out = &me->face;
  if (!*out) return E_NOINTERFACE;
  InterlockedIncrement(&me->ref);
  return S_OK;
}
static ULONG WINAPI pd_AddRef(IMFPresentationDescriptor *iface) { return (ULONG)InterlockedIncrement(&pd_of(iface)->ref); }
static ULONG WINAPI pd_Release(IMFPresentationDescriptor *iface) {
  PresentationDescriptor *me = pd_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    for (DWORD i = 0; i < me->count; ++i) IMFStreamDescriptor_Release(me->streams[i].descriptor);
    mf_free(me->streams);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI pd_GetStreamDescriptorCount(IMFPresentationDescriptor *iface, DWORD *count) {
  if (!count) return E_POINTER;
  *count = pd_of(iface)->count;
  return S_OK;
}
static HRESULT WINAPI pd_GetStreamDescriptorByIndex(IMFPresentationDescriptor *iface, DWORD index, BOOL *selected, IMFStreamDescriptor **descriptor) {
  PresentationDescriptor *me = pd_of(iface);
  if (descriptor) *descriptor = NULL;
  if (!selected || !descriptor) return E_POINTER;
  if (index >= me->count) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  *selected = me->streams[index].selected;
  LeaveCriticalSection(&me->store.cs);
  *descriptor = me->streams[index].descriptor;
  IMFStreamDescriptor_AddRef(*descriptor);
  return S_OK;
}
static HRESULT pd_select(PresentationDescriptor *me, DWORD index, BOOL selected) {
  if (index >= me->count) return E_INVALIDARG;
  EnterCriticalSection(&me->store.cs);
  me->streams[index].selected = selected;
  LeaveCriticalSection(&me->store.cs);
  return S_OK;
}
static HRESULT WINAPI pd_SelectStream(IMFPresentationDescriptor *iface, DWORD index) { return pd_select(pd_of(iface), index, TRUE); }
static HRESULT WINAPI pd_DeselectStream(IMFPresentationDescriptor *iface, DWORD index) { return pd_select(pd_of(iface), index, FALSE); }
/* A copy with its own attributes and its own selection, over the same stream descriptors (they are shared, as Windows documents: a change of a stream
 * descriptor's attributes or current type shows in the original and in every clone). */
static HRESULT WINAPI pd_Clone(IMFPresentationDescriptor *iface, IMFPresentationDescriptor **clone) {
  PresentationDescriptor *me = pd_of(iface), *copy = NULL;
  HRESULT hr;
  if (!clone) return E_POINTER;
  *clone = NULL;
  IMFStreamDescriptor **descriptors = mf_realloc_array(NULL, me->count, sizeof *descriptors);
  if (!descriptors) return E_OUTOFMEMORY;
  for (DWORD i = 0; i < me->count; ++i) descriptors[i] = me->streams[i].descriptor;
  hr = pd_new(me->count, descriptors, &copy);
  mf_free(descriptors);
  if (FAILED(hr)) return hr;
  EnterCriticalSection(&me->store.cs);
  for (DWORD i = 0; i < me->count; ++i) copy->streams[i].selected = me->streams[i].selected;
  LeaveCriticalSection(&me->store.cs);
  if (FAILED(hr = IMFAttributes_CopyAllItems((IMFAttributes *)&me->face, (IMFAttributes *)&copy->face))) {
    pd_Release((IMFPresentationDescriptor *)&copy->face);
    return hr;
  }
  *clone = (IMFPresentationDescriptor *)&copy->face;
  return S_OK;
}
static const IMFPresentationDescriptorVtbl pd_vtbl = {
  pd_QueryInterface, pd_AddRef, pd_Release, ATTR_METHODS(IMFPresentationDescriptor), pd_GetStreamDescriptorCount, pd_GetStreamDescriptorByIndex,
  pd_SelectStream, pd_DeselectStream, pd_Clone,
};

static HRESULT pd_new(DWORD count, IMFStreamDescriptor **descriptors, PresentationDescriptor **out) {
  *out = NULL;
  PresentationDescriptor *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  if (!(me->streams = mf_realloc_array(NULL, count, sizeof *me->streams))) {
    mf_free(me);
    return E_OUTOFMEMORY;
  }
  me->face.vtbl = &pd_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->ref = 1;
  store_init(&me->store);
  for (DWORD i = 0; i < count; ++i) {
    me->streams[i].descriptor = descriptors[i];
    me->streams[i].selected = FALSE;
    IMFStreamDescriptor_AddRef(descriptors[i]);
  }
  me->count = count;
  *out = me;
  return S_OK;
}
/* No stream is selected at first. A presentation of no streams is allowed. */
EXPORT HRESULT WINAPI MFCreatePresentationDescriptor(DWORD count, IMFStreamDescriptor **descriptors, IMFPresentationDescriptor **descriptor) {
  PresentationDescriptor *me;
  if (!descriptor) return E_POINTER;
  *descriptor = NULL;
  if (count && !descriptors) return E_INVALIDARG;
  for (DWORD i = 0; i < count; ++i)
    if (!descriptors[i]) return E_INVALIDARG;
  const HRESULT hr = pd_new(count, descriptors, &me);
  if (SUCCEEDED(hr)) *descriptor = (IMFPresentationDescriptor *)&me->face;
  return hr;
}

/* ---- The serialized form of a presentation descriptor ----
 * Windows does not document its bytes: what MFSerializePresentationDescriptor writes is read by MFDeserializePresentationDescriptor of the same system, in
 * this process or another. The form here, all numbers 32 bits little-endian:
 *   "MFPD", the version (1), the number of streams, the presentation's attributes (a size and an attribute blob);
 *   for each stream: its identifier, whether it is selected, its attributes, the number of its media types, which of them is current (its index;
 *   PD_NO_CURRENT for none; PD_OTHER_CURRENT for a type that is not one of them, which then follows the others), and each type's attributes.
 * IUnknown attributes are left out, as an attribute blob leaves them out. */
#define PD_MAGIC 0x4450464du      /* "MFPD" */
#define PD_VERSION 1u
#define PD_NO_CURRENT 0xffffffffu
#define PD_OTHER_CURRENT 0xfffffffeu

typedef struct ByteBuilder {
  BYTE *data;
  SIZE_T size, capacity;
  HRESULT status;      /* the first failure: nothing is appended after it */
} ByteBuilder;
static void builder_append(ByteBuilder *b, const void *data, SIZE_T bytes) {
  if (FAILED(b->status)) return;
  if (bytes > b->capacity - b->size) {
    SIZE_T capacity = b->capacity ? b->capacity : 256;
    while (capacity - b->size < bytes) {
      if (capacity > ((SIZE_T)-1) / 2) { b->status = E_OUTOFMEMORY; return; }
      capacity *= 2;
    }
    BYTE *grown = mf_realloc_array(b->data, capacity, 1);
    if (!grown) { b->status = E_OUTOFMEMORY; return; }
    b->data = grown;
    b->capacity = capacity;
  }
  memcpy(b->data + b->size, data, bytes);
  b->size += bytes;
}
static void builder_u32(ByteBuilder *b, UINT32 value) { builder_append(b, &value, sizeof value); }
/* An attribute store as a size and a blob. */
static void builder_attributes(ByteBuilder *b, IMFAttributes *attributes) {
  UINT32 size = 0;
  if (FAILED(b->status)) return;
  if (FAILED(b->status = IMFAttributes_LockStore(attributes))) return;
  if (SUCCEEDED(b->status = MFGetAttributesAsBlobSize(attributes, &size))) {
    UINT8 *blob = mf_alloc(size);
    if (!blob) b->status = E_OUTOFMEMORY;
    else if (SUCCEEDED(b->status = MFGetAttributesAsBlob(attributes, blob, size))) {
      builder_u32(b, size);
      builder_append(b, blob, size);
    }
    mf_free(blob);
  }
  IMFAttributes_UnlockStore(attributes);
}

EXPORT HRESULT WINAPI MFSerializePresentationDescriptor(IMFPresentationDescriptor *descriptor, DWORD *size, BYTE **data) {
  ByteBuilder b = {NULL, 0, 0, S_OK};
  DWORD count = 0;
  if (size) *size = 0;
  if (data) *data = NULL;
  if (!descriptor) return E_INVALIDARG;
  if (!size || !data) return E_POINTER;
  b.status = IMFPresentationDescriptor_GetStreamDescriptorCount(descriptor, &count);
  builder_u32(&b, PD_MAGIC);
  builder_u32(&b, PD_VERSION);
  builder_u32(&b, count);
  builder_attributes(&b, (IMFAttributes *)descriptor);
  for (DWORD i = 0; i < count && SUCCEEDED(b.status); ++i) {
    IMFStreamDescriptor *stream = NULL;
    IMFMediaTypeHandler *handler = NULL;
    IMFMediaType *current = NULL;
    BOOL selected = FALSE;
    DWORD id = 0, type_count = 0;
    UINT32 current_index = PD_NO_CURRENT;
    if (FAILED(b.status = IMFPresentationDescriptor_GetStreamDescriptorByIndex(descriptor, i, &selected, &stream))) break;
    if (SUCCEEDED(b.status = IMFStreamDescriptor_GetStreamIdentifier(stream, &id)) && SUCCEEDED(b.status = IMFStreamDescriptor_GetMediaTypeHandler(stream, &handler)))
      b.status = IMFMediaTypeHandler_GetMediaTypeCount(handler, &type_count);
    if (SUCCEEDED(b.status)) {
      if (FAILED(IMFMediaTypeHandler_GetCurrentMediaType(handler, &current))) current = NULL;
      /* (which of the types the current one is: found by identity) */
      for (DWORD t = 0; current && t < type_count && current_index == PD_NO_CURRENT; ++t) {
        IMFMediaType *type = NULL;
        if (SUCCEEDED(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, t, &type)) && type) {
          if (type == current) current_index = t;
          IMFMediaType_Release(type);
        }
      }
      if (current && current_index == PD_NO_CURRENT) current_index = PD_OTHER_CURRENT;
      builder_u32(&b, id);
      builder_u32(&b, selected ? 1 : 0);
      builder_attributes(&b, (IMFAttributes *)stream);
      builder_u32(&b, type_count);
      builder_u32(&b, current_index);
      for (DWORD t = 0; t < type_count && SUCCEEDED(b.status); ++t) {
        IMFMediaType *type = NULL;
        if (FAILED(b.status = IMFMediaTypeHandler_GetMediaTypeByIndex(handler, t, &type))) break;
        builder_attributes(&b, (IMFAttributes *)type);
        IMFMediaType_Release(type);
      }
      if (current_index == PD_OTHER_CURRENT) builder_attributes(&b, (IMFAttributes *)current);
    }
    if (current) IMFMediaType_Release(current);
    if (handler) IMFMediaTypeHandler_Release(handler);
    IMFStreamDescriptor_Release(stream);
  }
  if (SUCCEEDED(b.status) && b.size > 0xffffffffu) b.status = HRESULT_FROM_WIN32(ERROR_ARITHMETIC_OVERFLOW);
  if (SUCCEEDED(b.status)) {
    /* (the task allocator's: the caller frees it with CoTaskMemFree) */
    BYTE *copy = CoTaskMemAlloc(b.size);
    if (!copy) b.status = E_OUTOFMEMORY;
    else {
      memcpy(copy, b.data, b.size);
      *data = copy;
      *size = (DWORD)b.size;
    }
  }
  mf_free(b.data);
  return b.status;
}

/* Reads a size and an attribute blob into a store. */
static HRESULT cursor_attributes(ByteCursor *cursor, IMFAttributes *attributes) {
  const UINT8 *blob;
  UINT32 size;
  if (!cursor_read_u32(cursor, &size) || !cursor_take(cursor, size, &blob)) return E_INVALIDARG;
  return MFInitAttributesFromBlob(attributes, blob, size);
}
static HRESULT cursor_media_type(ByteCursor *cursor, IMFMediaType **type) {
  HRESULT hr;
  *type = NULL;
  if (FAILED(hr = MFCreateMediaType(type))) return hr;
  if (FAILED(hr = cursor_attributes(cursor, (IMFAttributes *)*type))) {
    IMFMediaType_Release(*type);
    *type = NULL;
  }
  return hr;
}
/* One stream of the serialized form, as a new stream descriptor. */
static HRESULT cursor_stream(ByteCursor *cursor, IMFStreamDescriptor **out, BOOL *selected) {
  IMFAttributes *attributes = NULL;
  IMFMediaType **types = NULL, *other = NULL;
  UINT32 id, is_selected, type_count = 0, current, made = 0;
  HRESULT hr;
  *out = NULL;
  if (!cursor_read_u32(cursor, &id) || !cursor_read_u32(cursor, &is_selected) || is_selected > 1) return E_INVALIDARG;
  if (FAILED(hr = MFCreateAttributes(&attributes, 0))) return hr;
  if (SUCCEEDED(hr = cursor_attributes(cursor, attributes)) && (!cursor_read_u32(cursor, &type_count) || !cursor_read_u32(cursor, &current))) hr = E_INVALIDARG;
  /* (every type takes at least its size and a blob's header: a count the rest of the input cannot hold is refused before anything is allocated for it) */
  if (SUCCEEDED(hr) && (!type_count || type_count > (cursor->size - cursor->at) / (sizeof(UINT32) + sizeof(BlobHeader)))) hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && current >= type_count && current != PD_NO_CURRENT && current != PD_OTHER_CURRENT) hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && !(types = mf_realloc_array(NULL, type_count, sizeof *types))) hr = E_OUTOFMEMORY;
  for (; SUCCEEDED(hr) && made < type_count; ++made)
    if (FAILED(hr = cursor_media_type(cursor, &types[made]))) break;
  if (SUCCEEDED(hr) && current == PD_OTHER_CURRENT) hr = cursor_media_type(cursor, &other);
  if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateStreamDescriptor(id, type_count, types, out))) {
    hr = IMFAttributes_CopyAllItems(attributes, (IMFAttributes *)*out);
    if (SUCCEEDED(hr) && current != PD_NO_CURRENT) {
      IMFMediaTypeHandler *handler = NULL;
      if (SUCCEEDED(hr = IMFStreamDescriptor_GetMediaTypeHandler(*out, &handler))) {
        hr = IMFMediaTypeHandler_SetCurrentMediaType(handler, other ? other : types[current]);
        IMFMediaTypeHandler_Release(handler);
      }
    }
    if (FAILED(hr)) {
      IMFStreamDescriptor_Release(*out);
      *out = NULL;
    }
  }
  for (UINT32 i = 0; i < made; ++i) IMFMediaType_Release(types[i]);
  mf_free(types);
  if (other) IMFMediaType_Release(other);
  IMFAttributes_Release(attributes);
  *selected = is_selected != 0;
  return hr;
}

/* E_UNEXPECTED for bytes that are not a serialized presentation descriptor, E_INVALIDARG for one that is cut short or does not hold together. */
EXPORT HRESULT WINAPI MFDeserializePresentationDescriptor(DWORD size, BYTE *data, IMFPresentationDescriptor **descriptor) {
  ByteCursor cursor = {data, size, 0};
  IMFAttributes *attributes = NULL;
  IMFStreamDescriptor **streams = NULL;
  BOOL *selected = NULL;
  UINT32 magic, version, count = 0, made = 0;
  HRESULT hr;
  if (!descriptor) return E_POINTER;
  *descriptor = NULL;
  if (!data) return E_INVALIDARG;
  if (!cursor_read_u32(&cursor, &magic) || !cursor_read_u32(&cursor, &version) || !cursor_read_u32(&cursor, &count)) return E_INVALIDARG;
  if (magic != PD_MAGIC || version != PD_VERSION) return E_UNEXPECTED;
  /* (a stream takes at least its five numbers and its attributes' header) */
  if (count > (cursor.size - cursor.at) / (5 * sizeof(UINT32) + sizeof(BlobHeader))) return E_INVALIDARG;
  if (FAILED(hr = MFCreateAttributes(&attributes, 0))) return hr;
  hr = cursor_attributes(&cursor, attributes);
  if (SUCCEEDED(hr) && (!(streams = mf_realloc_array(NULL, count, sizeof *streams)) || !(selected = mf_realloc_array(NULL, count, sizeof *selected)))) hr = E_OUTOFMEMORY;
  for (; SUCCEEDED(hr) && made < count; ++made)
    if (FAILED(hr = cursor_stream(&cursor, &streams[made], &selected[made]))) break;
  if (SUCCEEDED(hr) && cursor.at != cursor.size) hr = E_INVALIDARG;      /* (bytes after the last stream: not what was written) */
  if (SUCCEEDED(hr)) {
    PresentationDescriptor *me;
    if (SUCCEEDED(hr = pd_new(count, streams, &me))) {
      for (UINT32 i = 0; i < count; ++i) me->streams[i].selected = selected[i];
      if (SUCCEEDED(hr = IMFAttributes_CopyAllItems(attributes, (IMFAttributes *)&me->face))) *descriptor = (IMFPresentationDescriptor *)&me->face;
      else pd_Release((IMFPresentationDescriptor *)&me->face);
    }
  }
  for (UINT32 i = 0; i < made; ++i) IMFStreamDescriptor_Release(streams[i]);
  mf_free(streams);
  mf_free(selected);
  IMFAttributes_Release(attributes);
  return hr;
}
