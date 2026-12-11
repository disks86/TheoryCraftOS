/* mfplat.dll: the registry of Media Foundation transforms. Included by mfplat.c.
 *
 * A transform is registered for the machine in the registry (MFTRegister):
 *   HKCR\MediaFoundation\Transforms\<clsid>                          (default) = name, InputTypes and OutputTypes = arrays of MFT_REGISTER_TYPE_INFO,
 *                                                                    MFTFlags = MFT_ENUM_FLAG_*, Attributes = an attribute blob
 *   HKCR\MediaFoundation\Transforms\Categories\<category>\<clsid>    one key for each category the transform is in
 * (GUIDs as 8-4-4-4-12 hexadecimal digits without braces), or for this process alone (MFTRegisterLocal, MFTRegisterLocalByCLSID). MFTEnumEx and MFTEnum2 give
 * an IMFActivate for each transform that matches, which makes the transform when it is asked to; MFTEnum gives the class identifiers of the machine's. */

static const WCHAR kTransformsKey[] = L"MediaFoundation\\Transforms";
static const WCHAR kCategoriesKey[] = L"MediaFoundation\\Transforms\\Categories";
#define GUID_CHARS 36
#define MAX_REGISTERED_TYPES 0x10000u

static void guid_to_text(const GUID *guid, WCHAR text[GUID_CHARS + 1]) {
  static const char digits[] = "0123456789abcdef";
  /* (the bytes in the order they are written, a dash before the ones marked) */
  const BYTE bytes[16] = {
    (BYTE)(guid->Data1 >> 24), (BYTE)(guid->Data1 >> 16), (BYTE)(guid->Data1 >> 8), (BYTE)guid->Data1, (BYTE)(guid->Data2 >> 8), (BYTE)guid->Data2,
    (BYTE)(guid->Data3 >> 8), (BYTE)guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2], guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6],
    guid->Data4[7],
  };
  DWORD at = 0;
  for (DWORD i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) text[at++] = '-';
    text[at++] = (WCHAR)digits[bytes[i] >> 4];
    text[at++] = (WCHAR)digits[bytes[i] & 15];
  }
  text[at] = 0;
}
static BOOL guid_from_text(const WCHAR *text, GUID *guid) {
  BYTE bytes[16];
  DWORD at = 0;
  /* (a key written with braces is read too) */
  if (text[0] == '{') ++text;
  for (DWORD i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      if (text[at] != '-') return FALSE;
      ++at;
    }
    BYTE value = 0;
    for (DWORD digit = 0; digit < 2; ++digit) {
      const WCHAR c = wide_lower(text[at++]);
      const DWORD d = (DWORD)(c - '0') < 10 ? (DWORD)(c - '0') : (DWORD)(c - 'a') < 6 ? (DWORD)(c - 'a') + 10 : 16;
      if (d > 15) return FALSE;
      value = (BYTE)(value << 4 | d);
    }
    bytes[i] = value;
  }
  if (text[at] && !(text[at] == '}' && !text[at + 1])) return FALSE;
  guid->Data1 = (DWORD)bytes[0] << 24 | (DWORD)bytes[1] << 16 | (DWORD)bytes[2] << 8 | bytes[3];
  guid->Data2 = (WORD)(bytes[4] << 8 | bytes[5]);
  guid->Data3 = (WORD)(bytes[6] << 8 | bytes[7]);
  memcpy(guid->Data4, &bytes[8], 8);
  return TRUE;
}

/* ---- A registration: what is known of one transform in one category ---- */

typedef struct Registration {
  struct Registration *next;
  CLSID clsid;
  GUID category;
  IClassFactory *factory;      /* a local registration by class factory */
  BOOL local;
  WCHAR *name;
  UINT32 flags;
  MFT_REGISTER_TYPE_INFO *inputs, *outputs;
  UINT32 input_count, output_count;
  UINT8 *attributes;      /* the attribute blob of a machine registration */
  UINT32 attributes_size;
} Registration;

static CRITICAL_SECTION g_local_cs;
static Registration *g_local, **g_local_end = &g_local;      /* in the order they were registered */
static void transforms_module_init(void) { InitializeCriticalSection(&g_local_cs); }

static void registration_free(Registration *r) {
  if (!r) return;
  if (r->factory) IClassFactory_Release(r->factory);
  mf_free(r->name);
  mf_free(r->inputs);
  mf_free(r->outputs);
  mf_free(r->attributes);
  mf_free(r);
}
static WCHAR *wide_duplicate(const WCHAR *text) {
  const SIZE_T bytes = (wide_length(text) + 1) * sizeof(WCHAR);
  WCHAR *copy = mf_alloc(bytes);
  if (copy) memcpy(copy, text, bytes);
  return copy;
}
static BOOL types_duplicate(const MFT_REGISTER_TYPE_INFO *types, UINT32 count, MFT_REGISTER_TYPE_INFO **out) {
  *out = NULL;
  if (!count) return TRUE;
  if (!(*out = mf_realloc_array(NULL, count, sizeof **out))) return FALSE;
  memcpy(*out, types, (SIZE_T)count * sizeof **out);
  return TRUE;
}
static BOOL types_have(const MFT_REGISTER_TYPE_INFO *types, UINT32 count, const MFT_REGISTER_TYPE_INFO *wanted) {
  for (UINT32 i = 0; i < count; ++i)
    if (guid_equal(&types[i].guidMajorType, &wanted->guidMajorType) && guid_equal(&types[i].guidSubtype, &wanted->guidSubtype)) return TRUE;
  return FALSE;
}
/* Whether an enumeration with these flags and types gives this transform. A transform that says nothing of its model is synchronous; one that is for a field
 * of use or for transcoding only is given only when the flags ask for those. */
static BOOL registration_matches(const Registration *r, const GUID *category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output) {
  const UINT32 models = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE;
  const UINT32 model = r->flags & models ? r->flags & models : MFT_ENUM_FLAG_SYNCMFT;
  if (!guid_equal(&r->category, category)) return FALSE;
  if (!(model & flags)) return FALSE;
  if (r->flags & ~flags & (MFT_ENUM_FLAG_FIELDOFUSE | MFT_ENUM_FLAG_TRANSCODE_ONLY)) return FALSE;
  if (input && !types_have(r->inputs, r->input_count, input)) return FALSE;
  if (output && !types_have(r->outputs, r->output_count, output)) return FALSE;
  return TRUE;
}

/* ---- The registry ---- */

/* A value of a key as a new block (NULL when it is not there, is of another type, or is empty). */
static void *registry_value(HKEY key, const WCHAR *name, DWORD wanted_type, DWORD *bytes) {
  DWORD type = 0, size = 0;
  *bytes = 0;
  if (RegQueryValueExW(key, name, NULL, &type, NULL, &size) != ERROR_SUCCESS || type != wanted_type || !size || size > 0x1000000) return NULL;
  BYTE *data = mf_calloc((SIZE_T)size + sizeof(WCHAR));      /* (room for a terminator a string was stored without) */
  if (!data) return NULL;
  if (RegQueryValueExW(key, name, NULL, &type, data, &size) != ERROR_SUCCESS || type != wanted_type) {
    mf_free(data);
    return NULL;
  }
  *bytes = size;
  return data;
}
/* Reads a machine registration. ERROR_FILE_NOT_FOUND when the class is not registered. */
static HRESULT registry_read(const CLSID *clsid, Registration **out) {
  WCHAR path[sizeof kTransformsKey / sizeof(WCHAR) + 1 + GUID_CHARS];
  DWORD bytes = 0;
  HKEY key;
  *out = NULL;
  memcpy(path, kTransformsKey, sizeof kTransformsKey);
  path[sizeof kTransformsKey / sizeof(WCHAR) - 1] = '\\';
  guid_to_text(clsid, &path[sizeof kTransformsKey / sizeof(WCHAR)]);
  if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  Registration *r = mf_calloc(sizeof *r);
  if (!r) {
    RegCloseKey(key);
    return E_OUTOFMEMORY;
  }
  r->clsid = *clsid;
  r->name = registry_value(key, NULL, REG_SZ, &bytes);
  r->inputs = registry_value(key, L"InputTypes", REG_BINARY, &bytes);
  r->input_count = bytes / sizeof(MFT_REGISTER_TYPE_INFO);
  r->outputs = registry_value(key, L"OutputTypes", REG_BINARY, &bytes);
  r->output_count = bytes / sizeof(MFT_REGISTER_TYPE_INFO);
  r->attributes = registry_value(key, L"Attributes", REG_BINARY, &bytes);
  r->attributes_size = bytes;
  DWORD type = 0, flags = 0, size = sizeof flags;
  if (RegQueryValueExW(key, L"MFTFlags", NULL, &type, (BYTE *)&flags, &size) == ERROR_SUCCESS && type == REG_DWORD) r->flags = flags;
  RegCloseKey(key);
  *out = r;
  return S_OK;
}
static HRESULT registry_set(HKEY key, const WCHAR *name, DWORD type, const void *data, SIZE_T bytes) {
  if (bytes > 0x7fffffffu) return E_INVALIDARG;
  const LONG error = RegSetValueExW(key, name, 0, type, data, (DWORD)bytes);
  return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

/* Registers a transform for the machine, or replaces what was registered for the class. A transform may be registered in several categories by registering
 * it once for each. */
EXPORT HRESULT WINAPI MFTRegister(CLSID clsid, GUID category, LPWSTR name, UINT32 flags, UINT32 input_count, MFT_REGISTER_TYPE_INFO *inputs, UINT32 output_count,
                                  MFT_REGISTER_TYPE_INFO *outputs, IMFAttributes *attributes) {
  WCHAR path[sizeof kCategoriesKey / sizeof(WCHAR) + 2 * (GUID_CHARS + 1)];
  UINT8 *blob = NULL;
  UINT32 blob_size = 0;
  HKEY key;
  HRESULT hr;
  LONG error;
  if ((input_count && !inputs) || (output_count && !outputs) || input_count > MAX_REGISTERED_TYPES || output_count > MAX_REGISTERED_TYPES) return E_INVALIDARG;
  if (attributes) {
    if (FAILED(hr = MFGetAttributesAsBlobSize(attributes, &blob_size))) return hr;
    if (!(blob = mf_calloc(blob_size))) return E_OUTOFMEMORY;
    if (FAILED(hr = MFGetAttributesAsBlob(attributes, blob, blob_size))) {
      mf_free(blob);
      return hr;
    }
  }
  memcpy(path, kTransformsKey, sizeof kTransformsKey);
  path[sizeof kTransformsKey / sizeof(WCHAR) - 1] = '\\';
  guid_to_text(&clsid, &path[sizeof kTransformsKey / sizeof(WCHAR)]);
  if ((error = RegCreateKeyExW(HKEY_CLASSES_ROOT, path, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL)) != ERROR_SUCCESS) {
    mf_free(blob);
    return HRESULT_FROM_WIN32(error);
  }
  hr = name ? registry_set(key, NULL, REG_SZ, name, (wide_length(name) + 1) * sizeof(WCHAR)) : S_OK;
  if (!name) RegDeleteValueW(key, NULL);
  if (SUCCEEDED(hr)) hr = registry_set(key, L"MFTFlags", REG_DWORD, &flags, sizeof flags);
  /* (what an earlier registration of the class had and this one has not goes) */
  if (SUCCEEDED(hr) && input_count) hr = registry_set(key, L"InputTypes", REG_BINARY, inputs, (SIZE_T)input_count * sizeof *inputs);
  if (!input_count) RegDeleteValueW(key, L"InputTypes");
  if (SUCCEEDED(hr) && output_count) hr = registry_set(key, L"OutputTypes", REG_BINARY, outputs, (SIZE_T)output_count * sizeof *outputs);
  if (!output_count) RegDeleteValueW(key, L"OutputTypes");
  if (SUCCEEDED(hr) && blob) hr = registry_set(key, L"Attributes", REG_BINARY, blob, blob_size);
  if (!blob) RegDeleteValueW(key, L"Attributes");
  RegCloseKey(key);
  mf_free(blob);
  if (FAILED(hr)) return hr;
  memcpy(path, kCategoriesKey, sizeof kCategoriesKey);
  DWORD at = sizeof kCategoriesKey / sizeof(WCHAR) - 1;
  path[at++] = '\\';
  guid_to_text(&category, &path[at]);
  at += GUID_CHARS;
  path[at++] = '\\';
  guid_to_text(&clsid, &path[at]);
  if ((error = RegCreateKeyExW(HKEY_CLASSES_ROOT, path, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL)) != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
  RegCloseKey(key);
  return S_OK;
}
/* Takes a class out of the machine's registrations: its key, and its entry in every category. A class that was not registered is no error. */
EXPORT HRESULT WINAPI MFTUnregister(CLSID clsid) {
  WCHAR text[GUID_CHARS + 1], category[64];
  HKEY transforms, categories;
  LONG error = ERROR_SUCCESS;
  guid_to_text(&clsid, text);
  if (RegOpenKeyExW(HKEY_CLASSES_ROOT, kTransformsKey, 0, KEY_READ | KEY_WRITE, &transforms) == ERROR_SUCCESS) {
    error = RegDeleteKeyW(transforms, text);
    RegCloseKey(transforms);
    if (error == ERROR_FILE_NOT_FOUND) error = ERROR_SUCCESS;
  }
  if (RegOpenKeyExW(HKEY_CLASSES_ROOT, kCategoriesKey, 0, KEY_READ, &categories) == ERROR_SUCCESS) {
    for (DWORD index = 0;; ++index) {
      DWORD chars = sizeof category / sizeof(WCHAR);
      HKEY key;
      const LONG enumerated = RegEnumKeyExW(categories, index, category, &chars, NULL, NULL, NULL, NULL);
      if (enumerated == ERROR_MORE_DATA) continue;      /* (a longer name is no category of ours) */
      if (enumerated != ERROR_SUCCESS) break;
      if (RegOpenKeyExW(categories, category, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) continue;
      const LONG deleted = RegDeleteKeyW(key, text);
      if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND && error == ERROR_SUCCESS) error = deleted;
      RegCloseKey(key);
    }
    RegCloseKey(categories);
  }
  return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

/* What is registered for a class. Each out-pointer may be NULL; what comes back is freed with CoTaskMemFree (the attributes are released). */
EXPORT HRESULT WINAPI MFTGetInfo(CLSID clsid, LPWSTR *name, MFT_REGISTER_TYPE_INFO **inputs, UINT32 *input_count, MFT_REGISTER_TYPE_INFO **outputs, UINT32 *output_count,
                                 IMFAttributes **attributes) {
  Registration *r;
  HRESULT hr;
  if (name) *name = NULL;
  if (inputs) *inputs = NULL;
  if (input_count) *input_count = 0;
  if (outputs) *outputs = NULL;
  if (output_count) *output_count = 0;
  if (attributes) *attributes = NULL;
  if (FAILED(hr = registry_read(&clsid, &r))) return hr;
  WCHAR *name_copy = NULL;
  MFT_REGISTER_TYPE_INFO *input_copy = NULL, *output_copy = NULL;
  IMFAttributes *attribute_copy = NULL;
  if (name && r->name) {
    const SIZE_T bytes = (wide_length(r->name) + 1) * sizeof(WCHAR);
    if (!(name_copy = CoTaskMemAlloc(bytes))) hr = E_OUTOFMEMORY;
    else memcpy(name_copy, r->name, bytes);
  }
  if (SUCCEEDED(hr) && inputs && r->input_count) {
    if (!(input_copy = CoTaskMemAlloc((SIZE_T)r->input_count * sizeof *input_copy))) hr = E_OUTOFMEMORY;
    else memcpy(input_copy, r->inputs, (SIZE_T)r->input_count * sizeof *input_copy);
  }
  if (SUCCEEDED(hr) && outputs && r->output_count) {
    if (!(output_copy = CoTaskMemAlloc((SIZE_T)r->output_count * sizeof *output_copy))) hr = E_OUTOFMEMORY;
    else memcpy(output_copy, r->outputs, (SIZE_T)r->output_count * sizeof *output_copy);
  }
  if (SUCCEEDED(hr) && attributes && SUCCEEDED(hr = MFCreateAttributes(&attribute_copy, 0)) && r->attributes)
    hr = MFInitAttributesFromBlob(attribute_copy, r->attributes, r->attributes_size);
  if (SUCCEEDED(hr)) {
    if (name) *name = name_copy;
    if (inputs) *inputs = input_copy;
    if (input_count) *input_count = r->input_count;
    if (outputs) *outputs = output_copy;
    if (output_count) *output_count = r->output_count;
    if (attributes) *attributes = attribute_copy;
  } else {
    CoTaskMemFree(name_copy);
    CoTaskMemFree(input_copy);
    CoTaskMemFree(output_copy);
    if (attribute_copy) IMFAttributes_Release(attribute_copy);
  }
  registration_free(r);
  return hr;
}

/* ---- Local registrations ---- */

static HRESULT local_register(IClassFactory *factory, const CLSID *clsid, REFGUID category, const WCHAR *name, UINT32 flags, UINT32 input_count,
                              const MFT_REGISTER_TYPE_INFO *inputs, UINT32 output_count, const MFT_REGISTER_TYPE_INFO *outputs) {
  if (!category || (input_count && !inputs) || (output_count && !outputs) || input_count > MAX_REGISTERED_TYPES || output_count > MAX_REGISTERED_TYPES) return E_INVALIDARG;
  Registration *r = mf_calloc(sizeof *r), *replaced = NULL;
  if (!r) return E_OUTOFMEMORY;
  r->local = TRUE;
  if (clsid) r->clsid = *clsid;
  r->category = *category;
  r->flags = flags;
  r->input_count = input_count;
  r->output_count = output_count;
  if ((name && !(r->name = wide_duplicate(name))) || !types_duplicate(inputs, input_count, &r->inputs) || !types_duplicate(outputs, output_count, &r->outputs)) {
    registration_free(r);
    return E_OUTOFMEMORY;
  }
  if ((r->factory = factory)) IClassFactory_AddRef(factory);
  EnterCriticalSection(&g_local_cs);
  /* (a factory or class registered again: the new registration takes the old one's place in the order) */
  Registration **link = &g_local;
  while (*link && !(factory ? (*link)->factory == factory : !(*link)->factory && guid_equal(&(*link)->clsid, clsid))) link = &(*link)->next;
  if (*link) {
    replaced = *link;
    r->next = replaced->next;
    *link = r;
    if (g_local_end == &replaced->next) g_local_end = &r->next;
  } else {
    *g_local_end = r;
    g_local_end = &r->next;
  }
  LeaveCriticalSection(&g_local_cs);
  registration_free(replaced);
  return S_OK;
}
/* Takes out the local registrations of a factory, of a class, or (both NULL) all of them. */
static HRESULT local_unregister(IClassFactory *factory, const CLSID *clsid) {
  Registration *removed = NULL;
  EnterCriticalSection(&g_local_cs);
  for (Registration **link = &g_local; *link;) {
    Registration *r = *link;
    const BOOL match = factory ? r->factory == factory : clsid ? !r->factory && guid_equal(&r->clsid, clsid) : TRUE;
    if (!match) {
      link = &r->next;
      continue;
    }
    *link = r->next;
    r->next = removed;
    removed = r;
  }
  g_local_end = &g_local;
  while (*g_local_end) g_local_end = &(*g_local_end)->next;
  LeaveCriticalSection(&g_local_cs);
  if (!removed) return factory || clsid ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND) : S_OK;
  while (removed) {
    Registration *next = removed->next;
    registration_free(removed);
    removed = next;
  }
  return S_OK;
}
EXPORT HRESULT WINAPI MFTRegisterLocal(IClassFactory *factory, REFGUID category, LPCWSTR name, UINT32 flags, UINT32 input_count, const MFT_REGISTER_TYPE_INFO *inputs,
                                       UINT32 output_count, const MFT_REGISTER_TYPE_INFO *outputs) {
  if (!factory) return E_INVALIDARG;
  return local_register(factory, NULL, category, name, flags, input_count, inputs, output_count, outputs);
}
EXPORT HRESULT WINAPI MFTRegisterLocalByCLSID(REFCLSID clsid, REFGUID category, LPCWSTR name, UINT32 flags, UINT32 input_count, const MFT_REGISTER_TYPE_INFO *inputs,
                                              UINT32 output_count, const MFT_REGISTER_TYPE_INFO *outputs) {
  if (!clsid) return E_INVALIDARG;
  return local_register(NULL, clsid, category, name, flags, input_count, inputs, output_count, outputs);
}
EXPORT HRESULT WINAPI MFTUnregisterLocal(IClassFactory *factory) { return local_unregister(factory, NULL); }
EXPORT HRESULT WINAPI MFTUnregisterLocalByCLSID(CLSID clsid) { return local_unregister(NULL, &clsid); }

/* ---- IMFActivate of a transform: an attribute store that makes the transform of its MFT_TRANSFORM_CLSID_Attribute (or of its class factory) once ---- */

typedef struct Activate {
  Face face;
  LONG ref;
  AttrStore store;      /* (its lock guards the two below as well) */
  IClassFactory *factory;
  IUnknown *object;
} Activate;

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
    if (me->factory) IClassFactory_Release(me->factory);
    store_destroy(&me->store);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI activate_ActivateObject(IMFActivate *iface, REFIID riid, void **out) {
  Activate *me = (Activate *)iface;
  IUnknown *object = NULL;
  HRESULT hr = S_OK;
  if (!out) return E_POINTER;
  *out = NULL;
  EnterCriticalSection(&me->store.cs);
  if ((object = me->object)) IUnknown_AddRef(object);
  LeaveCriticalSection(&me->store.cs);
  if (!object) {
    /* (made outside the lock: the transform's constructor is the program's code. Of two threads that both make one, the second's is dropped) */
    CLSID clsid;
    if (me->factory) hr = IClassFactory_CreateInstance(me->factory, NULL, &IID_IMFTransform, (void **)&object);
    else if (SUCCEEDED(hr = IMFActivate_GetGUID(iface, &MFT_TRANSFORM_CLSID_Attribute, &clsid)))
      hr = CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&object);
    if (FAILED(hr)) return hr;
    if (!object) return E_UNEXPECTED;
    IUnknown *mine = object;
    EnterCriticalSection(&me->store.cs);
    if (me->object) object = me->object;
    else me->object = mine;
    IUnknown_AddRef(object);
    LeaveCriticalSection(&me->store.cs);
    if (object != mine) IUnknown_Release(mine);
  }
  hr = IUnknown_QueryInterface(object, riid, out);
  IUnknown_Release(object);
  return hr;
}
/* The activation object lets go of the transform; the next ActivateObject makes a new one. */
static HRESULT activate_drop(Activate *me) {
  EnterCriticalSection(&me->store.cs);
  IUnknown *object = me->object;
  me->object = NULL;
  LeaveCriticalSection(&me->store.cs);
  if (object) IUnknown_Release(object);
  return S_OK;
}
static HRESULT WINAPI activate_ShutdownObject(IMFActivate *iface) { return activate_drop((Activate *)iface); }
static HRESULT WINAPI activate_DetachObject(IMFActivate *iface) { return activate_drop((Activate *)iface); }
static const IMFActivateVtbl activate_vtbl = {
  activate_QueryInterface, activate_AddRef, activate_Release, ATTR_METHODS(IMFActivate), activate_ActivateObject, activate_ShutdownObject, activate_DetachObject,
};
static Activate *activate_new(void) {
  Activate *me = mf_calloc(sizeof *me);
  if (!me) return NULL;
  me->face.vtbl = &activate_vtbl;
  me->face.store = &me->store;
  me->face.owner = me;
  me->ref = 1;
  store_init(&me->store);
  return me;
}
EXPORT HRESULT WINAPI MFCreateTransformActivate(IMFActivate **activate) {
  if (!activate) return E_POINTER;
  *activate = NULL;
  Activate *me = activate_new();
  if (!me) return E_OUTOFMEMORY;
  *activate = (IMFActivate *)&me->face;
  return S_OK;
}

/* ---- Enumeration ---- */

typedef struct Found {
  IMFActivate *activate;
  UINT32 rank;      /* 0 a local transform, 1 a hardware one, 2 the rest */
  UINT32 merit;
} Found;
typedef struct FoundList {
  Found *items;
  UINT32 count, capacity;
} FoundList;

/* The activation object of a registration: the registration's own attributes, and over them what the enumeration says of it. */
static HRESULT registration_activate(const Registration *r, IMFActivate **out, UINT32 *merit) {
  Activate *me = activate_new();
  *out = NULL;
  *merit = 0;
  if (!me) return E_OUTOFMEMORY;
  IMFActivate *activate = (IMFActivate *)&me->face;
  HRESULT hr = S_OK;
  if (r->attributes && SUCCEEDED(MFInitAttributesFromBlob((IMFAttributes *)activate, r->attributes, r->attributes_size)))
    IMFActivate_GetUINT32(activate, &MFT_CODEC_MERIT_Attribute, merit);
  if ((me->factory = r->factory)) IClassFactory_AddRef(r->factory);
  else hr = IMFActivate_SetGUID(activate, &MFT_TRANSFORM_CLSID_Attribute, &r->clsid);
  if (SUCCEEDED(hr)) hr = IMFActivate_SetUINT32(activate, &MF_TRANSFORM_FLAGS_Attribute, r->flags);
  if (SUCCEEDED(hr)) hr = IMFActivate_SetGUID(activate, &MF_TRANSFORM_CATEGORY_Attribute, &r->category);
  if (SUCCEEDED(hr) && r->name) hr = IMFActivate_SetString(activate, &MFT_FRIENDLY_NAME_Attribute, r->name);
  if (SUCCEEDED(hr) && r->input_count)
    hr = IMFActivate_SetBlob(activate, &MFT_INPUT_TYPES_Attributes, (const UINT8 *)r->inputs, r->input_count * (UINT32)sizeof *r->inputs);
  if (SUCCEEDED(hr) && r->output_count)
    hr = IMFActivate_SetBlob(activate, &MFT_OUTPUT_TYPES_Attributes, (const UINT8 *)r->outputs, r->output_count * (UINT32)sizeof *r->outputs);
  if (FAILED(hr)) IMFActivate_Release(activate);
  else *out = activate;
  return hr;
}
static HRESULT found_add(FoundList *list, const Registration *r) {
  if (list->count == list->capacity) {
    const UINT32 capacity = list->capacity ? list->capacity * 2 : 16;
    Found *items = capacity > list->capacity ? mf_realloc_array(list->items, capacity, sizeof *items) : NULL;
    if (!items) return E_OUTOFMEMORY;
    list->items = items;
    list->capacity = capacity;
  }
  Found *found = &list->items[list->count];
  const HRESULT hr = registration_activate(r, &found->activate, &found->merit);
  if (FAILED(hr)) return hr;
  found->rank = r->local ? 0 : r->flags & MFT_ENUM_FLAG_HARDWARE ? 1 : 2;
  ++list->count;
  return S_OK;
}
static void found_free(FoundList *list) {
  for (UINT32 i = 0; i < list->count; ++i) IMFActivate_Release(list->items[i].activate);
  mf_free(list->items);
  list->items = NULL;
  list->count = list->capacity = 0;
}
/* Collects the transforms of a category that match. No registered transform at all is an empty list, not an error. */
static HRESULT transforms_find(const GUID *category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output, FoundList *list) {
  WCHAR path[sizeof kCategoriesKey / sizeof(WCHAR) + GUID_CHARS + 1], text[64];
  HRESULT hr = S_OK;
  HKEY key;
  memset(list, 0, sizeof *list);
  if (flags & MFT_ENUM_FLAG_LOCALMFT) {
    EnterCriticalSection(&g_local_cs);
    for (const Registration *r = g_local; r && SUCCEEDED(hr); r = r->next)
      if (registration_matches(r, category, flags, input, output)) hr = found_add(list, r);
    LeaveCriticalSection(&g_local_cs);
  }
  memcpy(path, kCategoriesKey, sizeof kCategoriesKey);
  path[sizeof kCategoriesKey / sizeof(WCHAR) - 1] = '\\';
  guid_to_text(category, &path[sizeof kCategoriesKey / sizeof(WCHAR)]);
  if (SUCCEEDED(hr) && RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ, &key) == ERROR_SUCCESS) {
    for (DWORD index = 0; SUCCEEDED(hr); ++index) {
      DWORD chars = sizeof text / sizeof(WCHAR);
      Registration *r;
      CLSID clsid;
      const LONG enumerated = RegEnumKeyExW(key, index, text, &chars, NULL, NULL, NULL, NULL);
      if (enumerated == ERROR_MORE_DATA) continue;
      if (enumerated != ERROR_SUCCESS) break;
      if (!guid_from_text(text, &clsid) || FAILED(registry_read(&clsid, &r))) continue;      /* (a category entry with nothing behind it) */
      /* (filtering leaves out the classes the plug-in control has disabled) */
      if ((flags & MFT_ENUM_FLAG_SORTANDFILTER) && plugin_disabled(MF_Plugin_Type_MFT, &clsid)) {
        registration_free(r);
        continue;
      }
      r->category = *category;
      if (registration_matches(r, category, flags, input, output)) hr = found_add(list, r);
      registration_free(r);
    }
    RegCloseKey(key);
  }
  if (FAILED(hr)) {
    found_free(list);
    return hr;
  }
  /* Sorted: the process's own first, then hardware by merit, then the rest; within those, the order they were found in (an insertion sort keeps it). */
  if (flags & MFT_ENUM_FLAG_SORTANDFILTER) {
    for (UINT32 i = 1; i < list->count; ++i) {
      const Found moving = list->items[i];
      UINT32 at = i;
      while (at && (list->items[at - 1].rank > moving.rank || (moving.rank == 1 && list->items[at - 1].rank == 1 && list->items[at - 1].merit < moving.merit))) {
        list->items[at] = list->items[at - 1];
        --at;
      }
      list->items[at] = moving;
    }
  }
  return S_OK;
}
static HRESULT transforms_enum(const GUID *category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output, IMFActivate ***activate,
                               UINT32 *count) {
  FoundList list;
  HRESULT hr;
  if (!activate || !count) return E_INVALIDARG;
  *activate = NULL;
  *count = 0;
  if (!flags) flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
  if (FAILED(hr = transforms_find(category, flags, input, output, &list))) return hr;
  if (list.count) {
    IMFActivate **array = CoTaskMemAlloc((SIZE_T)list.count * sizeof *array);
    if (!array) {
      found_free(&list);
      return E_OUTOFMEMORY;
    }
    for (UINT32 i = 0; i < list.count; ++i) array[i] = list.items[i].activate;      /* (with the list's references) */
    *activate = array;
    *count = list.count;
  }
  mf_free(list.items);
  return S_OK;
}
EXPORT HRESULT WINAPI MFTEnumEx(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output, IMFActivate ***activate,
                                UINT32 *count) {
  return transforms_enum(&category, flags, input, output, activate, count);
}
/* As MFTEnumEx. The attributes can name a video adapter (MFT_ENUM_ADAPTER_LUID) whose hardware transforms are wanted: no transform here is bound to an
 * adapter, so the list is the same for every adapter. */
EXPORT HRESULT WINAPI MFTEnum2(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output, IMFAttributes *attributes,
                               IMFActivate ***activate, UINT32 *count) {
  (void)attributes;
  return transforms_enum(&category, flags, input, output, activate, count);
}
/* The class identifiers of the machine's synchronous transforms in a category (the function of Windows Vista, before there were local and asynchronous
 * ones): MF_E_NOT_FOUND when there is none. */
EXPORT HRESULT WINAPI MFTEnum(GUID category, UINT32 flags, MFT_REGISTER_TYPE_INFO *input, MFT_REGISTER_TYPE_INFO *output, IMFAttributes *attributes, CLSID **clsids,
                              UINT32 *count) {
  FoundList list;
  HRESULT hr;
  (void)flags; (void)attributes;      /* (both reserved) */
  if (!clsids || !count) return E_INVALIDARG;
  *clsids = NULL;
  *count = 0;
  if (FAILED(hr = transforms_find(&category, MFT_ENUM_FLAG_SYNCMFT, input, output, &list))) return hr;
  if (!list.count) hr = MF_E_NOT_FOUND;
  else {
    CLSID *array = CoTaskMemAlloc((SIZE_T)list.count * sizeof *array);
    if (!array) hr = E_OUTOFMEMORY;
    else {
      for (UINT32 i = 0; i < list.count && SUCCEEDED(hr); ++i) hr = IMFActivate_GetGUID(list.items[i].activate, &MFT_TRANSFORM_CLSID_Attribute, &array[i]);
      if (SUCCEEDED(hr)) {
        *clsids = array;
        *count = list.count;
      } else CoTaskMemFree(array);
    }
  }
  found_free(&list);
  return hr;
}
