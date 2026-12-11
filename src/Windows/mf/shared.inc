/* mf.dll: what the areas share - attribute methods over a store of mfplat.dll, media type helpers, the activation object. Included by mf.c. */

/* ---- The IMFAttributes methods of an interface that derives from it (IMFTopology, IMFTopologyNode, IMFActivate) ----
 * The object keeps its attributes in a store made by MFCreateAttributes, and each method goes to that store. Every such object begins with the virtual
 * table of the deriving interface and the store, so the one set of functions below serves them all, cast to the method's type in the interface (they
 * differ in the type of `this` alone). */
typedef struct AttrObject {
  const void *vtbl;
  IMFAttributes *attributes;
} AttrObject;
#define STORE(iface) (((AttrObject *)(iface))->attributes)

static HRESULT WINAPI attr_GetItem(IMFAttributes *iface, REFGUID key, PROPVARIANT *value) { return IMFAttributes_GetItem(STORE(iface), key, value); }
static HRESULT WINAPI attr_GetItemType(IMFAttributes *iface, REFGUID key, MF_ATTRIBUTE_TYPE *type) { return IMFAttributes_GetItemType(STORE(iface), key, type); }
static HRESULT WINAPI attr_CompareItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value, BOOL *result) {
  return IMFAttributes_CompareItem(STORE(iface), key, value, result);
}
static HRESULT WINAPI attr_Compare(IMFAttributes *iface, IMFAttributes *theirs, MF_ATTRIBUTES_MATCH_TYPE type, BOOL *result) {
  return IMFAttributes_Compare(STORE(iface), theirs, type, result);
}
static HRESULT WINAPI attr_GetUINT32(IMFAttributes *iface, REFGUID key, UINT32 *value) { return IMFAttributes_GetUINT32(STORE(iface), key, value); }
static HRESULT WINAPI attr_GetUINT64(IMFAttributes *iface, REFGUID key, UINT64 *value) { return IMFAttributes_GetUINT64(STORE(iface), key, value); }
static HRESULT WINAPI attr_GetDouble(IMFAttributes *iface, REFGUID key, double *value) { return IMFAttributes_GetDouble(STORE(iface), key, value); }
static HRESULT WINAPI attr_GetGUID(IMFAttributes *iface, REFGUID key, GUID *value) { return IMFAttributes_GetGUID(STORE(iface), key, value); }
static HRESULT WINAPI attr_GetStringLength(IMFAttributes *iface, REFGUID key, UINT32 *length) { return IMFAttributes_GetStringLength(STORE(iface), key, length); }
static HRESULT WINAPI attr_GetString(IMFAttributes *iface, REFGUID key, LPWSTR value, UINT32 size, UINT32 *length) {
  return IMFAttributes_GetString(STORE(iface), key, value, size, length);
}
static HRESULT WINAPI attr_GetAllocatedString(IMFAttributes *iface, REFGUID key, LPWSTR *value, UINT32 *length) {
  return IMFAttributes_GetAllocatedString(STORE(iface), key, value, length);
}
static HRESULT WINAPI attr_GetBlobSize(IMFAttributes *iface, REFGUID key, UINT32 *size) { return IMFAttributes_GetBlobSize(STORE(iface), key, size); }
static HRESULT WINAPI attr_GetBlob(IMFAttributes *iface, REFGUID key, UINT8 *buffer, UINT32 size, UINT32 *written) {
  return IMFAttributes_GetBlob(STORE(iface), key, buffer, size, written);
}
static HRESULT WINAPI attr_GetAllocatedBlob(IMFAttributes *iface, REFGUID key, UINT8 **buffer, UINT32 *size) {
  return IMFAttributes_GetAllocatedBlob(STORE(iface), key, buffer, size);
}
static HRESULT WINAPI attr_GetUnknown(IMFAttributes *iface, REFGUID key, REFIID riid, void **out) { return IMFAttributes_GetUnknown(STORE(iface), key, riid, out); }
static HRESULT WINAPI attr_SetItem(IMFAttributes *iface, REFGUID key, REFPROPVARIANT value) { return IMFAttributes_SetItem(STORE(iface), key, value); }
static HRESULT WINAPI attr_DeleteItem(IMFAttributes *iface, REFGUID key) { return IMFAttributes_DeleteItem(STORE(iface), key); }
static HRESULT WINAPI attr_DeleteAllItems(IMFAttributes *iface) { return IMFAttributes_DeleteAllItems(STORE(iface)); }
static HRESULT WINAPI attr_SetUINT32(IMFAttributes *iface, REFGUID key, UINT32 value) { return IMFAttributes_SetUINT32(STORE(iface), key, value); }
static HRESULT WINAPI attr_SetUINT64(IMFAttributes *iface, REFGUID key, UINT64 value) { return IMFAttributes_SetUINT64(STORE(iface), key, value); }
static HRESULT WINAPI attr_SetDouble(IMFAttributes *iface, REFGUID key, double value) { return IMFAttributes_SetDouble(STORE(iface), key, value); }
static HRESULT WINAPI attr_SetGUID(IMFAttributes *iface, REFGUID key, REFGUID value) { return IMFAttributes_SetGUID(STORE(iface), key, value); }
static HRESULT WINAPI attr_SetString(IMFAttributes *iface, REFGUID key, LPCWSTR value) { return IMFAttributes_SetString(STORE(iface), key, value); }
static HRESULT WINAPI attr_SetBlob(IMFAttributes *iface, REFGUID key, const UINT8 *buffer, UINT32 size) { return IMFAttributes_SetBlob(STORE(iface), key, buffer, size); }
static HRESULT WINAPI attr_SetUnknown(IMFAttributes *iface, REFGUID key, IUnknown *unknown) { return IMFAttributes_SetUnknown(STORE(iface), key, unknown); }
static HRESULT WINAPI attr_LockStore(IMFAttributes *iface) { return IMFAttributes_LockStore(STORE(iface)); }
static HRESULT WINAPI attr_UnlockStore(IMFAttributes *iface) { return IMFAttributes_UnlockStore(STORE(iface)); }
static HRESULT WINAPI attr_GetCount(IMFAttributes *iface, UINT32 *count) { return IMFAttributes_GetCount(STORE(iface), count); }
static HRESULT WINAPI attr_GetItemByIndex(IMFAttributes *iface, UINT32 index, GUID *key, PROPVARIANT *value) {
  return IMFAttributes_GetItemByIndex(STORE(iface), index, key, value);
}
static HRESULT WINAPI attr_CopyAllItems(IMFAttributes *iface, IMFAttributes *destination) { return IMFAttributes_CopyAllItems(STORE(iface), destination); }

#define ATTR_METHOD(I, m) (__typeof__(((I##Vtbl *)0)->m))(void (*)(void))attr_##m
#define ATTR_METHODS(I) \
  ATTR_METHOD(I, GetItem), ATTR_METHOD(I, GetItemType), ATTR_METHOD(I, CompareItem), ATTR_METHOD(I, Compare), ATTR_METHOD(I, GetUINT32), ATTR_METHOD(I, GetUINT64), \
  ATTR_METHOD(I, GetDouble), ATTR_METHOD(I, GetGUID), ATTR_METHOD(I, GetStringLength), ATTR_METHOD(I, GetString), ATTR_METHOD(I, GetAllocatedString), \
  ATTR_METHOD(I, GetBlobSize), ATTR_METHOD(I, GetBlob), ATTR_METHOD(I, GetAllocatedBlob), ATTR_METHOD(I, GetUnknown), ATTR_METHOD(I, SetItem), \
  ATTR_METHOD(I, DeleteItem), ATTR_METHOD(I, DeleteAllItems), ATTR_METHOD(I, SetUINT32), ATTR_METHOD(I, SetUINT64), ATTR_METHOD(I, SetDouble), \
  ATTR_METHOD(I, SetGUID), ATTR_METHOD(I, SetString), ATTR_METHOD(I, SetBlob), ATTR_METHOD(I, SetUnknown), ATTR_METHOD(I, LockStore), ATTR_METHOD(I, UnlockStore), \
  ATTR_METHOD(I, GetCount), ATTR_METHOD(I, GetItemByIndex), ATTR_METHOD(I, CopyAllItems)

/* ---- Media types ---- */

/* A media type of its own with the items of `type`. */
static HRESULT media_type_clone(IMFMediaType *type, IMFMediaType **clone) {
  HRESULT hr;
  *clone = NULL;
  if (FAILED(hr = MFCreateMediaType(clone))) return hr;
  if (FAILED(hr = IMFMediaType_CopyAllItems(type, (IMFAttributes *)*clone))) {
    IMFMediaType_Release(*clone);
    *clone = NULL;
  }
  return hr;
}
/* Whether two media types describe the same format: the major type, the subtype and the format's own items agree (IMFMediaType::IsEqual; the items that
 * are no part of the format - a user's own - may differ). */
static BOOL media_types_match(IMFMediaType *a, IMFMediaType *b) {
  const DWORD wanted = MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_DATA;
  DWORD flags = 0;
  const HRESULT hr = IMFMediaType_IsEqual(a, b, &flags);
  return hr == S_OK || (SUCCEEDED(hr) && (flags & wanted) == wanted);
}

/* ---- The activation object: an attribute store that makes one object when asked, and keeps it until it is shut down or detached ----
 * What it makes is its kind's business: the sample grabber's sink, a capture device's source. */
typedef struct Activate Activate;
typedef struct ActivateKind {
  HRESULT (*make)(Activate *activate, IUnknown **object);
  void (*shutdown)(IUnknown *object);      /* (the object's own shutdown, for ShutdownObject) */
  void (*release)(void *context);
} ActivateKind;
struct Activate {
  IMFActivate iface;
  IMFAttributes *attributes;      /* (the two first: an AttrObject) */
  LONG ref;
  CRITICAL_SECTION cs;
  const ActivateKind *kind;
  void *context;
  IUnknown *object;
};

static HRESULT WINAPI activate_QueryInterface(IMFActivate *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFActivate) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFActivate_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI activate_AddRef(IMFActivate *iface) { return (ULONG)InterlockedIncrement(&((Activate *)iface)->ref); }
static ULONG WINAPI activate_Release(IMFActivate *iface) {
  Activate *me = (Activate *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->object) IUnknown_Release(me->object);
    if (me->kind->release) me->kind->release(me->context);
    IMFAttributes_Release(me->attributes);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The object is made once; every later call answers with the same one. (Made under the lock: two threads must not both make one.) */
static HRESULT WINAPI activate_ActivateObject(IMFActivate *iface, REFIID riid, void **out) {
  Activate *me = (Activate *)iface;
  HRESULT hr = S_OK;
  if (!out) return E_POINTER;
  *out = NULL;
  EnterCriticalSection(&me->cs);
  if (!me->object) {
    hr = me->kind->make(me, &me->object);
    if (SUCCEEDED(hr) && !me->object) hr = E_UNEXPECTED;
  }
  if (SUCCEEDED(hr)) hr = IUnknown_QueryInterface(me->object, riid, out);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static IUnknown *activate_take(Activate *me) {
  EnterCriticalSection(&me->cs);
  IUnknown *object = me->object;
  me->object = NULL;
  LeaveCriticalSection(&me->cs);
  return object;
}
/* Shuts the object down and lets go of it; the next ActivateObject makes a new one. */
static HRESULT WINAPI activate_ShutdownObject(IMFActivate *iface) {
  Activate *me = (Activate *)iface;
  IUnknown *object = activate_take(me);
  if (object) {
    if (me->kind->shutdown) me->kind->shutdown(object);
    IUnknown_Release(object);
  }
  return S_OK;
}
/* Lets go of the object without shutting it down: that is the caller's to do now. */
static HRESULT WINAPI activate_DetachObject(IMFActivate *iface) {
  IUnknown *object = activate_take((Activate *)iface);
  if (object) IUnknown_Release(object);
  return S_OK;
}
static const IMFActivateVtbl activate_vtbl = {
  activate_QueryInterface, activate_AddRef, activate_Release, ATTR_METHODS(IMFActivate), activate_ActivateObject, activate_ShutdownObject, activate_DetachObject,
};
/* The context is the activation object's from here on, also when this fails. */
static HRESULT activate_create(const ActivateKind *kind, void *context, IMFActivate **activate) {
  HRESULT hr = E_OUTOFMEMORY;
  Activate *me = mf_calloc(sizeof *me);
  *activate = NULL;
  if (me && SUCCEEDED(hr = MFCreateAttributes(&me->attributes, 0))) {
    me->iface.lpVtbl = (IMFActivateVtbl *)&activate_vtbl;
    me->ref = 1;
    me->kind = kind;
    me->context = context;
    InitializeCriticalSection(&me->cs);
    *activate = &me->iface;
    return S_OK;
  }
  mf_free(me);
  if (kind->release) kind->release(context);
  return hr;
}
