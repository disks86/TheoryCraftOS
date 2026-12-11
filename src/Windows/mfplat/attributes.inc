/* mfplat.dll: attribute stores (IMFAttributes) and their serialized form. Included by mfplat.c.
 *
 * A store is a list of (GUID, value) pairs under a critical section; a value is one of the seven kinds Media Foundation allows (MF_ATTRIBUTE_TYPE: UINT32,
 * UINT64, double, GUID, string, blob, IUnknown), held as a PROPVARIANT whose memory is the task allocator's, so that a copy handed to a program is freed by
 * PropVariantClear. Media types, samples, events and activation objects are attribute stores too: their interfaces share the methods below. */

typedef struct AttrItem {
  GUID key;
  PROPVARIANT value;
} AttrItem;
typedef struct AttrStore {
  CRITICAL_SECTION cs;
  AttrItem *items;
  UINT32 count, capacity;
  DWORD lock_owner;      /* LockStore: the thread that holds the store and how many times (both written with the section held) */
  LONG lock_depth;
} AttrStore;
/* What every interface pointer that derives from IMFAttributes points at: its virtual table, the store its attribute methods work on, and the object it is
 * a face of (for that interface's own methods and its reference count). */
typedef struct Face {
  const void *vtbl;
  AttrStore *store;
  void *owner;
} Face;

#define VT_BLOB_ (VT_VECTOR | VT_UI1)
#define E_NOT_SUFFICIENT_BUFFER_ HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)
#define MAX_STRING_CHARS 0x3fffffffu      /* (a string's bytes with its terminator fit a UINT32) */

static void attributes_module_init(void) {}

static void value_clear(PROPVARIANT *value) {
  switch (value->vt) {
    case VT_LPWSTR: CoTaskMemFree(value->pwszVal); break;
    case VT_CLSID: CoTaskMemFree(value->puuid); break;
    case VT_BLOB_: CoTaskMemFree(value->caub.pElems); break;
    case VT_UNKNOWN: if (value->punkVal) IUnknown_Release(value->punkVal); break;
    default: break;
  }
  memset(value, 0, sizeof *value);
}
/* A copy of one of the seven kinds: MF_E_INVALIDTYPE for any other, E_INVALIDARG for one whose pointer is missing. */
static HRESULT value_copy(PROPVARIANT *to, const PROPVARIANT *from) {
  memset(to, 0, sizeof *to);
  switch (from->vt) {
    case VT_UI4: to->ulVal = from->ulVal; break;
    case VT_UI8: to->uhVal = from->uhVal; break;
    case VT_R8: to->dblVal = from->dblVal; break;
    case VT_CLSID:
      if (!from->puuid) return E_INVALIDARG;
      if (!(to->puuid = CoTaskMemAlloc(sizeof(GUID)))) return E_OUTOFMEMORY;
      *to->puuid = *from->puuid;
      break;
    case VT_LPWSTR: {
      if (!from->pwszVal) return E_INVALIDARG;
      const SIZE_T length = wide_length(from->pwszVal);
      if (length > MAX_STRING_CHARS) return E_OUTOFMEMORY;
      if (!(to->pwszVal = CoTaskMemAlloc((length + 1) * sizeof(WCHAR)))) return E_OUTOFMEMORY;
      memcpy(to->pwszVal, from->pwszVal, (length + 1) * sizeof(WCHAR));
      break;
    }
    case VT_BLOB_:
      if (from->caub.cElems && !from->caub.pElems) return E_INVALIDARG;
      if (!(to->caub.pElems = CoTaskMemAlloc(from->caub.cElems ? from->caub.cElems : 1))) return E_OUTOFMEMORY;
      memcpy(to->caub.pElems, from->caub.pElems, from->caub.cElems);
      to->caub.cElems = from->caub.cElems;
      break;
    case VT_UNKNOWN:
      to->punkVal = from->punkVal;
      if (to->punkVal) IUnknown_AddRef(to->punkVal);
      break;
    default: return MF_E_INVALIDTYPE;
  }
  to->vt = from->vt;
  return S_OK;
}
static BOOL value_equal(const PROPVARIANT *a, const PROPVARIANT *b) {
  if (a->vt != b->vt) return FALSE;
  switch (a->vt) {
    case VT_UI4: return a->ulVal == b->ulVal;
    case VT_UI8: return a->uhVal.QuadPart == b->uhVal.QuadPart;
    case VT_R8: return a->dblVal == b->dblVal;
    case VT_CLSID: return a->puuid && b->puuid && guid_equal(a->puuid, b->puuid);
    case VT_LPWSTR: {
      if (!a->pwszVal || !b->pwszVal) return FALSE;
      const WCHAR *p = a->pwszVal, *q = b->pwszVal;
      while (*p && *p == *q) ++p, ++q;
      return *p == *q;
    }
    case VT_BLOB_:
      if (a->caub.cElems != b->caub.cElems) return FALSE;
      if (a->caub.cElems && (!a->caub.pElems || !b->caub.pElems)) return FALSE;
      return memcmp(a->caub.pElems, b->caub.pElems, a->caub.cElems) == 0;
    case VT_UNKNOWN: return a->punkVal == b->punkVal;
    default: return FALSE;
  }
}

static void store_init(AttrStore *store) {
  memset(store, 0, sizeof *store);
  InitializeCriticalSection(&store->cs);
}
static void store_clear_locked(AttrStore *store) {
  for (UINT32 i = 0; i < store->count; ++i) value_clear(&store->items[i].value);
  store->count = 0;
}
static void store_destroy(AttrStore *store) {
  store_clear_locked(store);
  mf_free(store->items);
  store->items = NULL;
  DeleteCriticalSection(&store->cs);
}
/* The item of a key, or NULL. The store's lock is held. */
static AttrItem *store_find(AttrStore *store, REFGUID key) {
  for (UINT32 i = 0; i < store->count; ++i)
    if (guid_equal(&store->items[i].key, key)) return &store->items[i];
  return NULL;
}
/* Puts a value the caller made with value_copy (or by hand, from the task allocator) into the store, which owns it from here: on failure it is freed. */
static HRESULT store_put(AttrStore *store, REFGUID key, PROPVARIANT *value) {
  EnterCriticalSection(&store->cs);
  AttrItem *item = store_find(store, key);
  if (item) {
    value_clear(&item->value);
  } else {
    if (store->count == store->capacity) {
      const UINT32 capacity = store->capacity ? store->capacity * 2 : 8;
      AttrItem *items = capacity > store->capacity ? mf_realloc_array(store->items, capacity, sizeof(AttrItem)) : NULL;
      if (!items) {
        LeaveCriticalSection(&store->cs);
        value_clear(value);
        return E_OUTOFMEMORY;
      }
      store->items = items;
      store->capacity = capacity;
    }
    item = &store->items[store->count++];
    item->key = *key;
  }
  item->value = *value;
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
/* A copy of the value of a key when it is of the kind asked for. */
static HRESULT store_get(AttrStore *store, REFGUID key, VARTYPE type, PROPVARIANT *value) {
  HRESULT hr;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != type) hr = MF_E_INVALIDTYPE;
  else hr = value_copy(value, &item->value);
  LeaveCriticalSection(&store->cs);
  return hr;
}

static AttrStore *store_of(IMFAttributes *iface) { return ((Face *)iface)->store; }

static HRESULT WINAPI attr_GetItem(IMFAttributes *iface, REFGUID key, PROPVARIANT *value) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (value) hr = value_copy(value, &item->value);
  LeaveCriticalSection(&store->cs);
  return hr;
}
static HRESULT WINAPI attr_GetItemType(IMFAttributes *iface, REFGUID key, MF_ATTRIBUTE_TYPE *type) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || !type) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (item) *type = (MF_ATTRIBUTE_TYPE)item->value.vt;
  else hr = MF_E_ATTRIBUTENOTFOUND;
  LeaveCriticalSection(&store->cs);
  return hr;
}
/* Whether the store has the key with this very value. A key that is not there compares unequal; that is no error. */
static HRESULT WINAPI attr_CompareItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value, BOOL *result) {
  AttrStore *store = store_of(iface);
  if (!key || !value || !result) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  *result = item && value_equal(&item->value, value);
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
/* Whether every item of this store is in `theirs` with the same value. */
static HRESULT compare_our_items(AttrStore *store, IMFAttributes *theirs, BOOL only_shared, BOOL *result) {
  HRESULT hr = S_OK;
  *result = TRUE;
  for (UINT32 i = 0; i < store->count && *result; ++i) {
    MF_ATTRIBUTE_TYPE type;
    if (only_shared && FAILED(IMFAttributes_GetItemType(theirs, &store->items[i].key, &type))) continue;
    if (FAILED(hr = IMFAttributes_CompareItem(theirs, &store->items[i].key, &store->items[i].value, result))) break;
  }
  return hr;
}
static HRESULT WINAPI attr_Compare(IMFAttributes *iface, IMFAttributes *theirs, MF_ATTRIBUTES_MATCH_TYPE type, BOOL *result) {
  AttrStore *store = store_of(iface);
  UINT32 their_count = 0;
  BOOL match = FALSE;
  HRESULT hr;
  if (!theirs || !result) return E_INVALIDARG;
  if (FAILED(hr = IMFAttributes_GetCount(theirs, &their_count))) return hr;
  EnterCriticalSection(&store->cs);
  switch (type) {
    case MF_ATTRIBUTES_MATCH_OUR_ITEMS: hr = compare_our_items(store, theirs, FALSE, &match); break;
    case MF_ATTRIBUTES_MATCH_THEIR_ITEMS: hr = IMFAttributes_Compare(theirs, iface, MF_ATTRIBUTES_MATCH_OUR_ITEMS, &match); break;
    case MF_ATTRIBUTES_MATCH_ALL_ITEMS:
      if (their_count == store->count) hr = compare_our_items(store, theirs, FALSE, &match);
      break;
    case MF_ATTRIBUTES_MATCH_INTERSECTION: hr = compare_our_items(store, theirs, TRUE, &match); break;
    case MF_ATTRIBUTES_MATCH_SMALLER:
      /* (the store with fewer items has all of them in the other) */
      if (store->count <= their_count) hr = compare_our_items(store, theirs, FALSE, &match);
      else hr = IMFAttributes_Compare(theirs, iface, MF_ATTRIBUTES_MATCH_OUR_ITEMS, &match);
      break;
    default: hr = E_INVALIDARG; break;
  }
  LeaveCriticalSection(&store->cs);
  if (SUCCEEDED(hr)) *result = match;
  return hr;
}
static HRESULT WINAPI attr_GetUINT32(IMFAttributes *iface, REFGUID key, UINT32 *value) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  if (SUCCEEDED(hr = store_get(store_of(iface), key, VT_UI4, &v))) *value = v.ulVal;
  return hr;
}
static HRESULT WINAPI attr_GetUINT64(IMFAttributes *iface, REFGUID key, UINT64 *value) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  if (SUCCEEDED(hr = store_get(store_of(iface), key, VT_UI8, &v))) *value = v.uhVal.QuadPart;
  return hr;
}
static HRESULT WINAPI attr_GetDouble(IMFAttributes *iface, REFGUID key, double *value) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  if (SUCCEEDED(hr = store_get(store_of(iface), key, VT_R8, &v))) *value = v.dblVal;
  return hr;
}
static HRESULT WINAPI attr_GetGUID(IMFAttributes *iface, REFGUID key, GUID *value) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || !value) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != VT_CLSID) hr = MF_E_INVALIDTYPE;
  else *value = *item->value.puuid;
  LeaveCriticalSection(&store->cs);
  return hr;
}
static HRESULT WINAPI attr_GetStringLength(IMFAttributes *iface, REFGUID key, UINT32 *length) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || !length) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != VT_LPWSTR) hr = MF_E_INVALIDTYPE;
  else *length = (UINT32)wide_length(item->value.pwszVal);
  LeaveCriticalSection(&store->cs);
  return hr;
}
/* The string into a buffer of `size` characters. The length (without the terminator) is given whether it fits or not. */
static HRESULT WINAPI attr_GetString(IMFAttributes *iface, REFGUID key, WCHAR *value, UINT32 size, UINT32 *length) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || !value) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != VT_LPWSTR) hr = MF_E_INVALIDTYPE;
  else {
    const UINT32 needed = (UINT32)wide_length(item->value.pwszVal);
    if (length) *length = needed;
    if (size <= needed) hr = E_NOT_SUFFICIENT_BUFFER_;
    else memcpy(value, item->value.pwszVal, ((SIZE_T)needed + 1) * sizeof(WCHAR));
  }
  LeaveCriticalSection(&store->cs);
  return hr;
}
static HRESULT WINAPI attr_GetAllocatedString(IMFAttributes *iface, REFGUID key, WCHAR **value, UINT32 *length) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !value || !length) return E_INVALIDARG;
  if (SUCCEEDED(hr = store_get(store_of(iface), key, VT_LPWSTR, &v))) {
    *value = v.pwszVal;      /* (the copy is the task allocator's: the caller frees it with CoTaskMemFree) */
    *length = (UINT32)wide_length(v.pwszVal);
  }
  return hr;
}
static HRESULT WINAPI attr_GetBlobSize(IMFAttributes *iface, REFGUID key, UINT32 *size) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || !size) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != VT_BLOB_) hr = MF_E_INVALIDTYPE;
  else *size = item->value.caub.cElems;
  LeaveCriticalSection(&store->cs);
  return hr;
}
static HRESULT WINAPI attr_GetBlob(IMFAttributes *iface, REFGUID key, UINT8 *buffer, UINT32 size, UINT32 *blob_size) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  if (!key || (!buffer && size)) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  const AttrItem *item = store_find(store, key);
  if (!item) hr = MF_E_ATTRIBUTENOTFOUND;
  else if (item->value.vt != VT_BLOB_) hr = MF_E_INVALIDTYPE;
  else {
    if (blob_size) *blob_size = item->value.caub.cElems;
    if (size < item->value.caub.cElems) hr = E_NOT_SUFFICIENT_BUFFER_;
    else memcpy(buffer, item->value.caub.pElems, item->value.caub.cElems);
  }
  LeaveCriticalSection(&store->cs);
  return hr;
}
static HRESULT WINAPI attr_GetAllocatedBlob(IMFAttributes *iface, REFGUID key, UINT8 **buffer, UINT32 *size) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !buffer || !size) return E_INVALIDARG;
  if (SUCCEEDED(hr = store_get(store_of(iface), key, VT_BLOB_, &v))) {
    *buffer = v.caub.pElems;
    *size = v.caub.cElems;
  }
  return hr;
}
static HRESULT WINAPI attr_GetUnknown(IMFAttributes *iface, REFGUID key, REFIID riid, void **out) {
  PROPVARIANT v;
  HRESULT hr;
  if (!key || !riid || !out) return E_INVALIDARG;
  *out = NULL;
  if (FAILED(hr = store_get(store_of(iface), key, VT_UNKNOWN, &v))) return hr;
  /* (an attribute set to a null pointer has no object to ask) */
  hr = v.punkVal ? IUnknown_QueryInterface(v.punkVal, riid, out) : MF_E_INVALIDTYPE;
  value_clear(&v);
  return hr;
}
static HRESULT WINAPI attr_SetItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value) {
  PROPVARIANT copy;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  if (FAILED(hr = value_copy(&copy, value))) return hr;
  return store_put(store_of(iface), key, &copy);
}
/* Deleting a key that is not there succeeds. */
static HRESULT WINAPI attr_DeleteItem(IMFAttributes *iface, REFGUID key) {
  AttrStore *store = store_of(iface);
  if (!key) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  AttrItem *item = store_find(store, key);
  if (item) {
    value_clear(&item->value);
    *item = store->items[--store->count];      /* (the order of the items is not kept, as in Windows) */
  }
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
static HRESULT WINAPI attr_DeleteAllItems(IMFAttributes *iface) {
  AttrStore *store = store_of(iface);
  EnterCriticalSection(&store->cs);
  store_clear_locked(store);
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
static HRESULT WINAPI attr_SetUINT32(IMFAttributes *iface, REFGUID key, UINT32 value) {
  PROPVARIANT v;
  if (!key) return E_INVALIDARG;
  memset(&v, 0, sizeof v);
  v.vt = VT_UI4;
  v.ulVal = value;
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_SetUINT64(IMFAttributes *iface, REFGUID key, UINT64 value) {
  PROPVARIANT v;
  if (!key) return E_INVALIDARG;
  memset(&v, 0, sizeof v);
  v.vt = VT_UI8;
  v.uhVal.QuadPart = value;
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_SetDouble(IMFAttributes *iface, REFGUID key, double value) {
  PROPVARIANT v;
  if (!key) return E_INVALIDARG;
  memset(&v, 0, sizeof v);
  v.vt = VT_R8;
  v.dblVal = value;
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_SetGUID(IMFAttributes *iface, REFGUID key, REFGUID value) {
  PROPVARIANT from, v;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  memset(&from, 0, sizeof from);
  from.vt = VT_CLSID;
  from.puuid = (GUID *)value;
  if (FAILED(hr = value_copy(&v, &from))) return hr;
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_SetString(IMFAttributes *iface, REFGUID key, const WCHAR *value) {
  PROPVARIANT from, v;
  HRESULT hr;
  if (!key || !value) return E_INVALIDARG;
  memset(&from, 0, sizeof from);
  from.vt = VT_LPWSTR;
  from.pwszVal = (WCHAR *)value;
  if (FAILED(hr = value_copy(&v, &from))) return hr;
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_SetBlob(IMFAttributes *iface, REFGUID key, const UINT8 *buffer, UINT32 size) {
  PROPVARIANT from, v;
  HRESULT hr;
  if (!key || (!buffer && size)) return E_INVALIDARG;
  memset(&from, 0, sizeof from);
  from.vt = VT_BLOB_;
  from.caub.cElems = size;
  from.caub.pElems = (UINT8 *)buffer;
  if (FAILED(hr = value_copy(&v, &from))) return hr;
  return store_put(store_of(iface), key, &v);
}
/* (a null pointer is a value too: the key is there, of the IUnknown kind, with no object) */
static HRESULT WINAPI attr_SetUnknown(IMFAttributes *iface, REFGUID key, IUnknown *unknown) {
  PROPVARIANT v;
  if (!key) return E_INVALIDARG;
  memset(&v, 0, sizeof v);
  v.vt = VT_UNKNOWN;
  v.punkVal = unknown;
  if (unknown) IUnknown_AddRef(unknown);
  return store_put(store_of(iface), key, &v);
}
static HRESULT WINAPI attr_LockStore(IMFAttributes *iface) {
  AttrStore *store = store_of(iface);
  EnterCriticalSection(&store->cs);
  store->lock_owner = GetCurrentThreadId();
  ++store->lock_depth;
  return S_OK;
}
static HRESULT WINAPI attr_UnlockStore(IMFAttributes *iface) {
  AttrStore *store = store_of(iface);
  /* (an unlock by a thread that holds no lock would corrupt the section: it is refused instead. Only the holder can read its own thread here: the owner is
   * cleared before the section is left.) */
  if (store->lock_owner != GetCurrentThreadId() || store->lock_depth <= 0) return E_UNEXPECTED;
  if (--store->lock_depth == 0) store->lock_owner = 0;
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
static HRESULT WINAPI attr_GetCount(IMFAttributes *iface, UINT32 *count) {
  AttrStore *store = store_of(iface);
  if (!count) return E_INVALIDARG;
  EnterCriticalSection(&store->cs);
  *count = store->count;
  LeaveCriticalSection(&store->cs);
  return S_OK;
}
static HRESULT WINAPI attr_GetItemByIndex(IMFAttributes *iface, UINT32 index, GUID *key, PROPVARIANT *value) {
  AttrStore *store = store_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&store->cs);
  if (index >= store->count) hr = E_INVALIDARG;
  else {
    if (key) *key = store->items[index].key;
    if (value) hr = value_copy(value, &store->items[index].value);
  }
  LeaveCriticalSection(&store->cs);
  return hr;
}
/* The destination ends up with exactly this store's items (what it had is deleted). */
static HRESULT WINAPI attr_CopyAllItems(IMFAttributes *iface, IMFAttributes *dest) {
  AttrStore *store = store_of(iface);
  HRESULT hr;
  if (!dest) return E_INVALIDARG;
  if (dest == iface) return S_OK;
  EnterCriticalSection(&store->cs);
  if (SUCCEEDED(hr = IMFAttributes_LockStore(dest))) {
    hr = IMFAttributes_DeleteAllItems(dest);
    for (UINT32 i = 0; i < store->count && SUCCEEDED(hr); ++i) hr = IMFAttributes_SetItem(dest, &store->items[i].key, &store->items[i].value);
    IMFAttributes_UnlockStore(dest);
  }
  LeaveCriticalSection(&store->cs);
  return hr;
}

/* ---- MFCreateAttributes: a store by itself ---- */

typedef struct Attributes {
  Face face;
  LONG ref;
  AttrStore store;
} Attributes;

static HRESULT WINAPI attributes_QueryInterface(IMFAttributes *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAttributes_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI attributes_AddRef(IMFAttributes *iface) { return (ULONG)InterlockedIncrement(&((Attributes *)iface)->ref); }
static ULONG WINAPI attributes_Release(IMFAttributes *iface) {
  Attributes *me = (Attributes *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static const IMFAttributesVtbl attributes_vtbl = {
  attributes_QueryInterface, attributes_AddRef, attributes_Release,
  attr_GetItem, attr_GetItemType, attr_CompareItem, attr_Compare, attr_GetUINT32, attr_GetUINT64, attr_GetDouble, attr_GetGUID, attr_GetStringLength, attr_GetString,
  attr_GetAllocatedString, attr_GetBlobSize, attr_GetBlob, attr_GetAllocatedBlob, attr_GetUnknown, attr_SetItem, attr_DeleteItem, attr_DeleteAllItems, attr_SetUINT32,
  attr_SetUINT64, attr_SetDouble, attr_SetGUID, attr_SetString, attr_SetBlob, attr_SetUnknown, attr_LockStore, attr_UnlockStore, attr_GetCount, attr_GetItemByIndex,
  attr_CopyAllItems,
};

/* `size` is the number of items the caller expects: room for them is made at once. */
EXPORT HRESULT WINAPI MFCreateAttributes(IMFAttributes **attributes, UINT32 size) {
  if (!attributes) return E_POINTER;
  *attributes = NULL;
  Attributes *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->face.vtbl = &attributes_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->ref = 1;
  store_init(&me->store);
  if (size && size <= 4096 && (me->store.items = mf_realloc_array(NULL, size, sizeof(AttrItem)))) me->store.capacity = size;
  *attributes = (IMFAttributes *)&me->face;
  return S_OK;
}

/* ---- The blob ----
 * A header (a signature and the number of items), then an entry for each item - its key, its kind and either the value itself (UINT32, UINT64, double) or the
 * size and the offset, from the start of the blob, of its data (GUID, string with its terminator, blob) - and the data of those items after the entries, the
 * first item's last. An IUnknown item has an entry and no data: an object cannot be written, and reading the blob back leaves the key out. */
#define BLOB_MAGIC 0x494d4641u      /* "AFMI" in the file: "IMFA" as a number */
typedef struct BlobHeader {
  UINT32 magic;
  UINT32 count;
} BlobHeader;
typedef struct BlobEntry {
  GUID key;
  UINT64 type;
  union {
    double number;
    UINT32 u32;
    UINT64 u64;
    struct { UINT64 size, offset; } data;
  } u;
} BlobEntry;
_Static_assert(sizeof(BlobHeader) == 8, "the blob header is 8 bytes");
_Static_assert(sizeof(BlobEntry) == 40, "a blob entry is 40 bytes");

/* The bytes of an item's data in the blob (0 for the kinds kept in the entry), or an error for a string that cannot be measured. */
static HRESULT blob_data_size(IMFAttributes *attributes, const GUID *key, MF_ATTRIBUTE_TYPE type, UINT32 *bytes) {
  UINT32 length = 0;
  HRESULT hr = S_OK;
  *bytes = 0;
  switch (type) {
    case MF_ATTRIBUTE_GUID: *bytes = sizeof(GUID); break;
    case MF_ATTRIBUTE_STRING:
      if (SUCCEEDED(hr = IMFAttributes_GetStringLength(attributes, key, &length))) {
        if (length > MAX_STRING_CHARS) hr = E_OUTOFMEMORY;
        else *bytes = (length + 1) * sizeof(WCHAR);
      }
      break;
    case MF_ATTRIBUTE_BLOB: hr = IMFAttributes_GetBlobSize(attributes, key, bytes); break;
    default: break;
  }
  return hr;
}

EXPORT HRESULT WINAPI MFGetAttributesAsBlobSize(IMFAttributes *attributes, UINT32 *size) {
  UINT32 count = 0;
  UINT64 total = sizeof(BlobHeader);
  HRESULT hr;
  if (!attributes || !size) return E_INVALIDARG;
  *size = 0;
  if (FAILED(hr = IMFAttributes_LockStore(attributes))) return hr;
  hr = IMFAttributes_GetCount(attributes, &count);
  for (UINT32 i = 0; i < count && SUCCEEDED(hr); ++i) {
    MF_ATTRIBUTE_TYPE type;
    GUID key;
    UINT32 bytes = 0;
    if (FAILED(hr = IMFAttributes_GetItemByIndex(attributes, i, &key, NULL))) break;
    if (FAILED(hr = IMFAttributes_GetItemType(attributes, &key, &type))) break;
    if (FAILED(hr = blob_data_size(attributes, &key, type, &bytes))) break;
    total += sizeof(BlobEntry) + bytes;
    if (total > 0xffffffffu) hr = HRESULT_FROM_WIN32(ERROR_ARITHMETIC_OVERFLOW);
  }
  IMFAttributes_UnlockStore(attributes);
  if (SUCCEEDED(hr)) *size = (UINT32)total;
  return hr;
}

EXPORT HRESULT WINAPI MFGetAttributesAsBlob(IMFAttributes *attributes, UINT8 *buffer, UINT size) {
  UINT32 needed = 0, count = 0;
  HRESULT hr;
  if (!attributes || !buffer) return E_INVALIDARG;
  if (FAILED(hr = IMFAttributes_LockStore(attributes))) return hr;
  /* (the size is taken again under the lock: what is written below is what was measured) */
  if (SUCCEEDED(hr = MFGetAttributesAsBlobSize(attributes, &needed)) && size < needed) hr = MF_E_BUFFERTOOSMALL;
  if (SUCCEEDED(hr)) hr = IMFAttributes_GetCount(attributes, &count);
  if (SUCCEEDED(hr)) {
    const BlobHeader header = {BLOB_MAGIC, count};
    SIZE_T entry_at = sizeof header, data_at = needed;      /* (entries grow up from the header, data down from the end of what was measured) */
    memcpy(buffer, &header, sizeof header);
    for (UINT32 i = 0; i < count && SUCCEEDED(hr); ++i) {
      BlobEntry entry;
      PROPVARIANT value;
      const void *data = NULL;
      SIZE_T bytes = 0;
      memset(&entry, 0, sizeof entry);
      memset(&value, 0, sizeof value);
      if (FAILED(hr = IMFAttributes_GetItemByIndex(attributes, i, &entry.key, &value))) break;
      entry.type = value.vt;
      switch (value.vt) {
        case VT_UI4: entry.u.u32 = value.ulVal; break;
        case VT_UI8: entry.u.u64 = value.uhVal.QuadPart; break;
        case VT_R8: entry.u.number = value.dblVal; break;
        case VT_CLSID: data = value.puuid; bytes = sizeof(GUID); break;
        case VT_LPWSTR: data = value.pwszVal; bytes = value.pwszVal ? (wide_length(value.pwszVal) + 1) * sizeof(WCHAR) : 0; break;
        case VT_BLOB_: data = value.caub.pElems; bytes = value.caub.cElems; break;
        default: break;      /* (VT_UNKNOWN: the entry alone) */
      }
      /* (a store of the program's own may hand out a value without its memory; and the room that is left between the entries and the data: a store whose items changed under a foreign LockStore cannot write outside the buffer) */
      if ((value.vt == VT_CLSID || value.vt == VT_LPWSTR || (value.vt == VT_BLOB_ && bytes)) && !data) hr = E_UNEXPECTED;
      else if (entry_at + sizeof entry > data_at || bytes > data_at - (entry_at + sizeof entry)) hr = MF_E_BUFFERTOOSMALL;
      else {
        if (data) {
          data_at -= bytes;
          entry.u.data.size = bytes;
          entry.u.data.offset = data_at;
          memcpy(buffer + data_at, data, bytes);
        }
        memcpy(buffer + entry_at, &entry, sizeof entry);
        entry_at += sizeof entry;
      }
      PropVariantClear(&value);
    }
  }
  IMFAttributes_UnlockStore(attributes);
  return hr;
}

/* The store gets the blob's items in place of its own; a blob that is not one, or is cut short, changes nothing. */
EXPORT HRESULT WINAPI MFInitAttributesFromBlob(IMFAttributes *dest, const UINT8 *buffer, UINT size) {
  BlobHeader header;
  IMFAttributes *loaded = NULL;
  HRESULT hr;
  if (!dest || !buffer) return E_INVALIDARG;
  if (size < sizeof header) return E_INVALIDARG;
  memcpy(&header, buffer, sizeof header);
  if (header.magic != BLOB_MAGIC) return E_UNEXPECTED;
  if (header.count > (size - sizeof header) / sizeof(BlobEntry)) return E_INVALIDARG;
  if (FAILED(hr = MFCreateAttributes(&loaded, header.count))) return hr;
  for (UINT32 i = 0; i < header.count && SUCCEEDED(hr); ++i) {
    BlobEntry entry;
    memcpy(&entry, buffer + sizeof header + (SIZE_T)i * sizeof entry, sizeof entry);
    const BOOL has_data = entry.type == MF_ATTRIBUTE_GUID || entry.type == MF_ATTRIBUTE_STRING || entry.type == MF_ATTRIBUTE_BLOB;
    if (has_data && (entry.u.data.offset > size || entry.u.data.size > size - entry.u.data.offset)) { hr = E_INVALIDARG; break; }
    const UINT8 *data = has_data ? buffer + (SIZE_T)entry.u.data.offset : NULL;
    const SIZE_T bytes = has_data ? (SIZE_T)entry.u.data.size : 0;
    switch (entry.type) {
      case MF_ATTRIBUTE_UINT32: hr = IMFAttributes_SetUINT32(loaded, &entry.key, entry.u.u32); break;
      case MF_ATTRIBUTE_UINT64: hr = IMFAttributes_SetUINT64(loaded, &entry.key, entry.u.u64); break;
      case MF_ATTRIBUTE_DOUBLE: hr = IMFAttributes_SetDouble(loaded, &entry.key, entry.u.number); break;
      case MF_ATTRIBUTE_GUID: {
        GUID value;
        if (bytes != sizeof value) { hr = E_UNEXPECTED; break; }
        memcpy(&value, data, sizeof value);
        hr = IMFAttributes_SetGUID(loaded, &entry.key, &value);
        break;
      }
      case MF_ATTRIBUTE_STRING: {
        /* (a whole number of characters, the last of them the terminator; copied out, since the blob need not be aligned for WCHARs) */
        WCHAR *text;
        if (bytes < sizeof(WCHAR) || bytes % sizeof(WCHAR) || data[bytes - 1] || data[bytes - 2]) { hr = E_UNEXPECTED; break; }
        if (!(text = mf_alloc(bytes))) { hr = E_OUTOFMEMORY; break; }
        memcpy(text, data, bytes);
        hr = IMFAttributes_SetString(loaded, &entry.key, text);
        mf_free(text);
        break;
      }
      case MF_ATTRIBUTE_BLOB:
        if (bytes > 0xffffffffu) { hr = E_INVALIDARG; break; }
        hr = IMFAttributes_SetBlob(loaded, &entry.key, data, (UINT32)bytes);
        break;
      case MF_ATTRIBUTE_IUNKNOWN: break;      /* (no object in a blob) */
      default: hr = E_UNEXPECTED; break;
    }
  }
  if (SUCCEEDED(hr)) hr = IMFAttributes_CopyAllItems(loaded, dest);
  IMFAttributes_Release(loaded);
  return hr;
}

/* ---- The stream form: the blob's size (4 bytes) and the blob. With MF_ATTRIBUTE_SERIALIZE_UNKNOWN_BYREF the IUnknown items follow: their number, then for
 * each its key and the object marshalled for this process (CoMarshalInterface); without it they are left out, as Windows documents. ---- */

static HRESULT stream_write(IStream *stream, const void *data, ULONG bytes) {
  ULONG written = 0;
  const HRESULT hr = IStream_Write(stream, data, bytes, &written);
  if (FAILED(hr)) return hr;
  return written == bytes ? S_OK : STG_E_MEDIUMFULL;
}
static HRESULT stream_read(IStream *stream, void *data, ULONG bytes) {
  ULONG got = 0;
  const HRESULT hr = IStream_Read(stream, data, bytes, &got);
  if (FAILED(hr)) return hr;
  return got == bytes ? S_OK : HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);
}

EXPORT HRESULT WINAPI MFSerializeAttributesToStream(IMFAttributes *attributes, DWORD flags, IStream *stream) {
  UINT32 size = 0, count = 0, objects = 0;
  UINT8 *blob;
  HRESULT hr;
  if (!attributes || !stream) return E_INVALIDARG;
  if (FAILED(hr = IMFAttributes_LockStore(attributes))) return hr;
  if (SUCCEEDED(hr = MFGetAttributesAsBlobSize(attributes, &size))) {
    if (!(blob = mf_alloc(size))) hr = E_OUTOFMEMORY;
    else {
      if (SUCCEEDED(hr = MFGetAttributesAsBlob(attributes, blob, size)) && SUCCEEDED(hr = stream_write(stream, &size, sizeof size))) hr = stream_write(stream, blob, size);
      mf_free(blob);
    }
  }
  if (SUCCEEDED(hr) && (flags & MF_ATTRIBUTE_SERIALIZE_UNKNOWN_BYREF)) {
    hr = IMFAttributes_GetCount(attributes, &count);
    for (int pass = 0; pass < 2 && SUCCEEDED(hr); ++pass) {      /* (count the objects, write the count, then write them) */
      if (pass == 1) hr = stream_write(stream, &objects, sizeof objects);
      for (UINT32 i = 0; i < count && SUCCEEDED(hr); ++i) {
        PROPVARIANT value;
        GUID key;
        memset(&value, 0, sizeof value);
        if (FAILED(hr = IMFAttributes_GetItemByIndex(attributes, i, &key, &value))) break;
        if (value.vt == VT_UNKNOWN && value.punkVal) {
          if (pass == 0) ++objects;
          else if (SUCCEEDED(hr = stream_write(stream, &key, sizeof key))) hr = CoMarshalInterface(stream, &IID_IUnknown, value.punkVal, MSHCTX_INPROC, NULL, MSHLFLAGS_NORMAL);
        }
        PropVariantClear(&value);
      }
    }
  }
  IMFAttributes_UnlockStore(attributes);
  return hr;
}

EXPORT HRESULT WINAPI MFDeserializeAttributesFromStream(IMFAttributes *attributes, DWORD flags, IStream *stream) {
  UINT32 size = 0, objects = 0;
  UINT8 *blob;
  HRESULT hr;
  if (!attributes || !stream) return E_INVALIDARG;
  if (FAILED(hr = stream_read(stream, &size, sizeof size))) return hr;
  if (size < sizeof(BlobHeader) || size > 0x10000000u) return E_INVALIDARG;      /* (a size no attribute store has: the stream is not one) */
  if (!(blob = mf_alloc(size))) return E_OUTOFMEMORY;
  if (SUCCEEDED(hr = stream_read(stream, blob, size))) hr = MFInitAttributesFromBlob(attributes, blob, size);
  mf_free(blob);
  if (SUCCEEDED(hr) && (flags & MF_ATTRIBUTE_SERIALIZE_UNKNOWN_BYREF)) {
    hr = stream_read(stream, &objects, sizeof objects);
    for (UINT32 i = 0; i < objects && SUCCEEDED(hr); ++i) {
      IUnknown *object = NULL;
      GUID key;
      if (FAILED(hr = stream_read(stream, &key, sizeof key))) break;
      if (SUCCEEDED(hr = CoUnmarshalInterface(stream, &IID_IUnknown, (void **)&object))) {
        hr = IMFAttributes_SetUnknown(attributes, &key, object);
        IUnknown_Release(object);
      }
    }
  }
  return hr;
}
