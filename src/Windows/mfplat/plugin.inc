/* mfplat.dll: the plug-in control (MFGetPluginControl: IMFPluginControl, IMFPluginControl2). Included by mfplat.c.
 *
 * For each kind of plug-in (MF_Plugin_Type: transforms by input type, media sources, transforms by output type, others) the process has a preferred list -
 * a class for a selector (a scheme such as "http:", a file extension, a MIME type, a subtype's GUID) - and a list of classes that are not to be used.
 * Both start from the machine's lists in the registry (HKLM\Software\Microsoft\Windows Media Foundation\Transforms and ...\MediaSources: the values of
 * "Preferred", a selector's name with the class as its text, and of "DoNotUse", a class as the value's name) and are then the process's own: what is set
 * here changes nothing in the registry or in another process, as Windows documents.
 * The source resolver (resolver.inc) asks the lists of MF_Plugin_Type_MediaSource; the enumeration of transforms (transform.inc) leaves out the disabled
 * classes of MF_Plugin_Type_MFT when it filters. The policy (IMFPluginControl2::SetPolicy) is kept. */

typedef struct PreferredPlugin {
  WCHAR *selector;
  CLSID clsid;
} PreferredPlugin;
typedef struct PluginList {
  PreferredPlugin *preferred;
  UINT32 preferred_count, preferred_capacity;
  CLSID *disabled;
  UINT32 disabled_count, disabled_capacity;
} PluginList;
enum { PLUGIN_LISTS = 4 };      /* MF_Plugin_Type_MFT, _MediaSource, _MFT_MatchOutputType, _Other */
static struct {
  CRITICAL_SECTION cs;
  BOOL loaded;
  PluginList lists[PLUGIN_LISTS];
  MF_PLUGIN_CONTROL_POLICY policy;
} g_plugins;

static void plugins_module_init(void) { InitializeCriticalSection(&g_plugins.cs); }

/* The list of a plug-in type, or NULL for a number that is not one. */
static PluginList *plugin_list(DWORD type) {
  if (type <= MF_Plugin_Type_MFT_MatchOutputType) return &g_plugins.lists[type];
  if (type == (DWORD)MF_Plugin_Type_Other) return &g_plugins.lists[3];
  return NULL;
}
/* The lock is held for the four below. */
static PreferredPlugin *plugin_find_preferred(PluginList *list, const WCHAR *selector) {
  for (UINT32 i = 0; i < list->preferred_count; ++i)
    if (wide_equal_nocase(list->preferred[i].selector, selector)) return &list->preferred[i];
  return NULL;
}
static HRESULT plugin_set_preferred(PluginList *list, const WCHAR *selector, const CLSID *clsid) {
  PreferredPlugin *entry = plugin_find_preferred(list, selector);
  if (!clsid) {
    if (entry) {
      mf_free(entry->selector);
      /* (the order of the others is kept: an index a caller is walking with stays meaningful) */
      memmove(entry, entry + 1, (SIZE_T)(&list->preferred[list->preferred_count] - (entry + 1)) * sizeof *entry);
      --list->preferred_count;
    }
    return S_OK;
  }
  if (entry) {
    entry->clsid = *clsid;
    return S_OK;
  }
  if (list->preferred_count == list->preferred_capacity) {
    const UINT32 capacity = list->preferred_capacity ? list->preferred_capacity * 2 : 8;
    PreferredPlugin *grown = capacity > list->preferred_capacity ? mf_realloc_array(list->preferred, capacity, sizeof *grown) : NULL;
    if (!grown) return E_OUTOFMEMORY;
    list->preferred = grown;
    list->preferred_capacity = capacity;
  }
  WCHAR *copy = wide_duplicate(selector);
  if (!copy) return E_OUTOFMEMORY;
  list->preferred[list->preferred_count].selector = copy;
  list->preferred[list->preferred_count++].clsid = *clsid;
  return S_OK;
}
static UINT32 plugin_find_disabled(const PluginList *list, const CLSID *clsid) {
  for (UINT32 i = 0; i < list->disabled_count; ++i)
    if (guid_equal(&list->disabled[i], clsid)) return i;
  return list->disabled_count;
}
static HRESULT plugin_set_disabled(PluginList *list, const CLSID *clsid, BOOL disabled) {
  const UINT32 at = plugin_find_disabled(list, clsid);
  if (!disabled) {
    /* (the order of the others is kept: an index a caller is walking with stays meaningful) */
    if (at < list->disabled_count) {
      memmove(&list->disabled[at], &list->disabled[at + 1], (SIZE_T)(list->disabled_count - at - 1) * sizeof(CLSID));
      --list->disabled_count;
    }
    return S_OK;
  }
  if (at < list->disabled_count) return S_OK;
  if (list->disabled_count == list->disabled_capacity) {
    const UINT32 capacity = list->disabled_capacity ? list->disabled_capacity * 2 : 8;
    CLSID *grown = capacity > list->disabled_capacity ? mf_realloc_array(list->disabled, capacity, sizeof *grown) : NULL;
    if (!grown) return E_OUTOFMEMORY;
    list->disabled = grown;
    list->disabled_capacity = capacity;
  }
  list->disabled[list->disabled_count++] = *clsid;
  return S_OK;
}

/* The machine's lists, read once (the lock is held). A value that is not what it should be is passed over. */
static void plugins_load_key(PluginList *list, const WCHAR *path, BOOL preferred) {
  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS) return;
  for (DWORD index = 0;; ++index) {
    WCHAR name[260];
    DWORD chars = sizeof name / sizeof(WCHAR), bytes = 0;
    CLSID clsid;
    const LONG enumerated = RegEnumValueW(key, index, name, &chars, NULL, NULL, NULL, NULL);
    if (enumerated == ERROR_MORE_DATA) continue;
    if (enumerated != ERROR_SUCCESS) break;
    if (!preferred) {
      if (guid_from_text(name, &clsid)) plugin_set_disabled(list, &clsid, TRUE);
      continue;
    }
    WCHAR *text = registry_value(key, name, REG_SZ, &bytes);
    if (text && name[0] && guid_from_text(text, &clsid)) plugin_set_preferred(list, name, &clsid);
    mf_free(text);
  }
  RegCloseKey(key);
}
static void plugins_load_locked(void) {
  if (g_plugins.loaded) return;
  g_plugins.loaded = TRUE;
  plugins_load_key(&g_plugins.lists[MF_Plugin_Type_MFT], L"Software\\Microsoft\\Windows Media Foundation\\Transforms\\Preferred", TRUE);
  plugins_load_key(&g_plugins.lists[MF_Plugin_Type_MFT], L"Software\\Microsoft\\Windows Media Foundation\\Transforms\\DoNotUse", FALSE);
  plugins_load_key(&g_plugins.lists[MF_Plugin_Type_MediaSource], L"Software\\Microsoft\\Windows Media Foundation\\MediaSources\\Preferred", TRUE);
  plugins_load_key(&g_plugins.lists[MF_Plugin_Type_MediaSource], L"Software\\Microsoft\\Windows Media Foundation\\MediaSources\\DoNotUse", FALSE);
}

/* For the other areas: whether a class is on a type's disabled list, and the preferred class of a selector. */
static BOOL plugin_disabled(DWORD type, const CLSID *clsid) {
  PluginList *list = plugin_list(type);
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  const BOOL disabled = list && plugin_find_disabled(list, clsid) < list->disabled_count;
  LeaveCriticalSection(&g_plugins.cs);
  return disabled;
}
static BOOL plugin_preferred(DWORD type, const WCHAR *selector, CLSID *clsid) {
  PluginList *list = plugin_list(type);
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  const PreferredPlugin *entry = list ? plugin_find_preferred(list, selector) : NULL;
  if (entry) *clsid = entry->clsid;
  LeaveCriticalSection(&g_plugins.cs);
  return entry != NULL;
}

/* ---- The object: one for the process, never freed ---- */

static HRESULT WINAPI plugincontrol_QueryInterface(IMFPluginControl2 *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (riid && (guid_equal(riid, &IID_IMFPluginControl2) || guid_equal(riid, &IID_IMFPluginControl) || guid_equal(riid, &IID_IUnknown))) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI plugincontrol_AddRef(IMFPluginControl2 *iface) { return 2; }
static ULONG WINAPI plugincontrol_Release(IMFPluginControl2 *iface) { return 1; }
static HRESULT WINAPI plugincontrol_GetPreferredClsid(IMFPluginControl2 *iface, DWORD type, const WCHAR *selector, CLSID *clsid) {
  if (!plugin_list(type) || !selector || !clsid) return E_INVALIDARG;
  return plugin_preferred(type, selector, clsid) ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
static HRESULT WINAPI plugincontrol_GetPreferredClsidByIndex(IMFPluginControl2 *iface, DWORD type, DWORD index, WCHAR **selector, CLSID *clsid) {
  PluginList *list = plugin_list(type);
  HRESULT hr = S_OK;
  if (selector) *selector = NULL;
  if (!list || !selector || !clsid) return E_INVALIDARG;
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  if (index >= list->preferred_count) hr = HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS);
  else {
    /* (the task allocator's: the caller frees it with CoTaskMemFree) */
    const SIZE_T bytes = (wide_length(list->preferred[index].selector) + 1) * sizeof(WCHAR);
    if (!(*selector = CoTaskMemAlloc(bytes))) hr = E_OUTOFMEMORY;
    else {
      memcpy(*selector, list->preferred[index].selector, bytes);
      *clsid = list->preferred[index].clsid;
    }
  }
  LeaveCriticalSection(&g_plugins.cs);
  return hr;
}
/* A class for a selector; no class (NULL) takes the selector off the list. */
static HRESULT WINAPI plugincontrol_SetPreferredClsid(IMFPluginControl2 *iface, DWORD type, const WCHAR *selector, const CLSID *clsid) {
  PluginList *list = plugin_list(type);
  if (!list || !selector) return E_INVALIDARG;
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  const HRESULT hr = plugin_set_preferred(list, selector, clsid);
  LeaveCriticalSection(&g_plugins.cs);
  return hr;
}
/* S_OK for a class that is on the disabled list, ERROR_NOT_FOUND for one that is not. */
static HRESULT WINAPI plugincontrol_IsDisabled(IMFPluginControl2 *iface, DWORD type, REFCLSID clsid) {
  if (!plugin_list(type) || !clsid) return E_INVALIDARG;
  return plugin_disabled(type, clsid) ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
static HRESULT WINAPI plugincontrol_GetDisabledByIndex(IMFPluginControl2 *iface, DWORD type, DWORD index, CLSID *clsid) {
  PluginList *list = plugin_list(type);
  HRESULT hr = S_OK;
  if (!list || !clsid) return E_INVALIDARG;
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  if (index >= list->disabled_count) hr = HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS);
  else *clsid = list->disabled[index];
  LeaveCriticalSection(&g_plugins.cs);
  return hr;
}
static HRESULT WINAPI plugincontrol_SetDisabled(IMFPluginControl2 *iface, DWORD type, REFCLSID clsid, BOOL disabled) {
  PluginList *list = plugin_list(type);
  if (!list || !clsid) return E_INVALIDARG;
  EnterCriticalSection(&g_plugins.cs);
  plugins_load_locked();
  const HRESULT hr = plugin_set_disabled(list, clsid, disabled);
  LeaveCriticalSection(&g_plugins.cs);
  return hr;
}
static HRESULT WINAPI plugincontrol_SetPolicy(IMFPluginControl2 *iface, MF_PLUGIN_CONTROL_POLICY policy) {
  if ((DWORD)policy > MF_PLUGIN_CONTROL_POLICY_USE_WEB_PLUGINS_EDGEMODE) return E_INVALIDARG;
  EnterCriticalSection(&g_plugins.cs);
  g_plugins.policy = policy;
  LeaveCriticalSection(&g_plugins.cs);
  return S_OK;
}
static const IMFPluginControl2Vtbl plugincontrol_vtbl = {
  plugincontrol_QueryInterface, plugincontrol_AddRef, plugincontrol_Release, plugincontrol_GetPreferredClsid, plugincontrol_GetPreferredClsidByIndex,
  plugincontrol_SetPreferredClsid, plugincontrol_IsDisabled, plugincontrol_GetDisabledByIndex, plugincontrol_SetDisabled, plugincontrol_SetPolicy,
};
static IMFPluginControl2 g_plugin_control = {(IMFPluginControl2Vtbl *)&plugincontrol_vtbl};

EXPORT HRESULT WINAPI MFGetPluginControl(IMFPluginControl **control) {
  if (!control) return E_POINTER;
  *control = (IMFPluginControl *)&g_plugin_control;
  return S_OK;
}
