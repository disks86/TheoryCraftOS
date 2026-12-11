/* mfplat.dll: the DXGI device manager. Included by mfplat.c.
 *
 * The manager shares one Direct3D 11 device between the parts of a pipeline. A part opens a handle, and with it asks for the device (GetVideoService) or
 * takes the device for itself for a while (LockDevice, UnlockDevice). When the program gives the manager another device (ResetDevice, which needs the token
 * the manager was made with) every handle open at that moment goes stale: its owner is told MF_E_DXGI_NEW_VIDEO_DEVICE, closes it and opens a new one.
 * The device lock belongs to a thread, which may take it several times; another thread waits for it or is told MF_E_DXGI_VIDEO_DEVICE_LOCKED. */

/* ID3D10Multithread, which a device that has it is asked to protect itself with: the manager hands the device to several threads. */
DEFINE_GUID(IID_ID3D10Multithread_, 0x9b7e4e00, 0x342c, 0x4106, 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0);
typedef struct Multithread_ Multithread_;
typedef struct MultithreadVtbl_ {
  HRESULT (WINAPI *QueryInterface)(Multithread_ *, REFIID, void **);
  ULONG (WINAPI *AddRef)(Multithread_ *);
  ULONG (WINAPI *Release)(Multithread_ *);
  void (WINAPI *Enter)(Multithread_ *);
  void (WINAPI *Leave)(Multithread_ *);
  BOOL (WINAPI *SetMultithreadProtected)(Multithread_ *, BOOL);
  BOOL (WINAPI *GetMultithreadProtected)(Multithread_ *);
} MultithreadVtbl_;
struct Multithread_ { const MultithreadVtbl_ *lpVtbl; };

enum { HANDLE_FREE, HANDLE_OPEN, HANDLE_STALE };
typedef struct DeviceHandle {
  BYTE state;
  DWORD locks;      /* the device locks taken through this handle */
} DeviceHandle;
typedef struct DeviceManager {
  IMFDXGIDeviceManager IMFDXGIDeviceManager_iface;
  LONG ref;
  UINT token;
  CRITICAL_SECTION cs;
  CONDITION_VARIABLE unlocked;
  IUnknown *device;
  DeviceHandle *handles;
  DWORD handle_count;
  DWORD lock_thread, lock_depth;      /* the thread that holds the device, and how many times */
} DeviceManager;

static DeviceManager *manager_of(IMFDXGIDeviceManager *iface) { return CONTAINING_RECORD(iface, DeviceManager, IMFDXGIDeviceManager_iface); }
static HRESULT WINAPI manager_QueryInterface(IMFDXGIDeviceManager *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFDXGIDeviceManager) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFDXGIDeviceManager_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI manager_AddRef(IMFDXGIDeviceManager *iface) { return (ULONG)InterlockedIncrement(&manager_of(iface)->ref); }
static ULONG WINAPI manager_Release(IMFDXGIDeviceManager *iface) {
  DeviceManager *me = manager_of(iface);
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->device) IUnknown_Release(me->device);
    mf_free(me->handles);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The entry of a handle that is open or stale, or NULL. The lock is held. A handle is its entry's index plus one. */
static DeviceHandle *manager_handle(DeviceManager *me, HANDLE handle) {
  const ULONG_PTR value = (ULONG_PTR)handle;
  if (!value || value > me->handle_count || me->handles[value - 1].state == HANDLE_FREE) return NULL;
  return &me->handles[value - 1];
}
/* Gives back the device locks a handle holds. The lock is held; the caller wakes the waiters. */
static BOOL manager_drop_locks(DeviceManager *me, DeviceHandle *entry) {
  if (!entry->locks) return FALSE;
  me->lock_depth -= entry->locks < me->lock_depth ? entry->locks : me->lock_depth;
  entry->locks = 0;
  if (!me->lock_depth) me->lock_thread = 0;
  return !me->lock_depth;
}
static HRESULT WINAPI manager_CloseDeviceHandle(IMFDXGIDeviceManager *iface, HANDLE handle) {
  DeviceManager *me = manager_of(iface);
  BOOL wake = FALSE;
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  DeviceHandle *entry = manager_handle(me, handle);
  if (!entry) hr = E_HANDLE;
  else {
    wake = manager_drop_locks(me, entry);      /* (closing the handle that locked the device unlocks it) */
    entry->state = HANDLE_FREE;
  }
  LeaveCriticalSection(&me->cs);
  if (wake) WakeAllConditionVariable(&me->unlocked);
  return hr;
}
static HRESULT WINAPI manager_GetVideoService(IMFDXGIDeviceManager *iface, HANDLE handle, REFIID riid, void **service) {
  DeviceManager *me = manager_of(iface);
  IUnknown *device = NULL;
  HRESULT hr = S_OK;
  if (!service) return E_POINTER;
  *service = NULL;
  EnterCriticalSection(&me->cs);
  DeviceHandle *entry = manager_handle(me, handle);
  if (!me->device) hr = MF_E_DXGI_DEVICE_NOT_INITIALIZED;
  else if (!entry) hr = E_HANDLE;
  else if (entry->state == HANDLE_STALE) hr = MF_E_DXGI_NEW_VIDEO_DEVICE;
  else {
    device = me->device;
    IUnknown_AddRef(device);
  }
  LeaveCriticalSection(&me->cs);
  if (device) {
    hr = IUnknown_QueryInterface(device, riid, service);
    IUnknown_Release(device);
  }
  return hr;
}
static HRESULT WINAPI manager_LockDevice(IMFDXGIDeviceManager *iface, HANDLE handle, REFIID riid, void **device, BOOL block) {
  DeviceManager *me = manager_of(iface);
  const DWORD self = GetCurrentThreadId();
  HRESULT hr = S_OK;
  if (!device) return E_POINTER;
  *device = NULL;
  EnterCriticalSection(&me->cs);
  if (!me->device) hr = MF_E_DXGI_DEVICE_NOT_INITIALIZED;
  else if (me->lock_thread && me->lock_thread != self) {
    if (!block) hr = MF_E_DXGI_VIDEO_DEVICE_LOCKED;
    else
      while (me->lock_thread) SleepConditionVariableCS(&me->unlocked, &me->cs, INFINITE);
  }
  if (SUCCEEDED(hr)) {
    /* (looked up after the wait: the handle may have been closed, or the device replaced, meanwhile) */
    DeviceHandle *entry = manager_handle(me, handle);
    if (!me->device) hr = MF_E_DXGI_DEVICE_NOT_INITIALIZED;
    else if (!entry) hr = E_HANDLE;
    else if (entry->state == HANDLE_STALE) hr = MF_E_DXGI_NEW_VIDEO_DEVICE;
    else if (SUCCEEDED(hr = IUnknown_QueryInterface(me->device, riid, device))) {
      me->lock_thread = self;
      ++me->lock_depth;
      ++entry->locks;
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI manager_OpenDeviceHandle(IMFDXGIDeviceManager *iface, HANDLE *handle) {
  DeviceManager *me = manager_of(iface);
  HRESULT hr = S_OK;
  if (!handle) return E_POINTER;
  *handle = NULL;
  EnterCriticalSection(&me->cs);
  if (!me->device) hr = MF_E_DXGI_DEVICE_NOT_INITIALIZED;
  else {
    DWORD index = 0;
    while (index < me->handle_count && me->handles[index].state != HANDLE_FREE) ++index;
    if (index == me->handle_count) {
      const DWORD count = me->handle_count ? me->handle_count * 2 : 8;
      DeviceHandle *handles = count > me->handle_count && count <= 0x100000 ? mf_realloc_array(me->handles, count, sizeof *handles) : NULL;
      if (!handles) hr = E_OUTOFMEMORY;
      else {
        memset(&handles[me->handle_count], 0, (SIZE_T)(count - me->handle_count) * sizeof *handles);
        me->handles = handles;
        me->handle_count = count;
      }
    }
    if (SUCCEEDED(hr)) {
      me->handles[index].state = HANDLE_OPEN;
      me->handles[index].locks = 0;
      *handle = (HANDLE)(ULONG_PTR)(index + 1);
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The device must be a Direct3D 11 device, and the token the one MFCreateDXGIDeviceManager gave. */
static HRESULT WINAPI manager_ResetDevice(IMFDXGIDeviceManager *iface, IUnknown *device, UINT token) {
  DeviceManager *me = manager_of(iface);
  ID3D11Device *d3d11 = NULL;
  Multithread_ *multithread = NULL;
  if (!device || token != me->token) return E_INVALIDARG;
  if (FAILED(IUnknown_QueryInterface(device, &IID_ID3D11Device, (void **)&d3d11)) || !d3d11) return E_INVALIDARG;
  if (SUCCEEDED(IUnknown_QueryInterface(device, &IID_ID3D10Multithread_, (void **)&multithread)) && multithread) {
    multithread->lpVtbl->SetMultithreadProtected(multithread, TRUE);
    multithread->lpVtbl->Release(multithread);
  }
  EnterCriticalSection(&me->cs);
  IUnknown *old = me->device;
  me->device = (IUnknown *)d3d11;
  for (DWORD i = 0; i < me->handle_count; ++i)
    if (me->handles[i].state == HANDLE_OPEN) me->handles[i].state = HANDLE_STALE;
  LeaveCriticalSection(&me->cs);
  if (old) IUnknown_Release(old);
  return S_OK;
}
static HRESULT WINAPI manager_TestDevice(IMFDXGIDeviceManager *iface, HANDLE handle) {
  DeviceManager *me = manager_of(iface);
  HRESULT hr = S_OK;
  EnterCriticalSection(&me->cs);
  DeviceHandle *entry = manager_handle(me, handle);
  if (!entry) hr = E_HANDLE;
  else if (entry->state == HANDLE_STALE) hr = MF_E_DXGI_NEW_VIDEO_DEVICE;
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Gives back one lock taken through this handle by this thread: E_INVALIDARG when there is none. */
static HRESULT WINAPI manager_UnlockDevice(IMFDXGIDeviceManager *iface, HANDLE handle, BOOL save_state) {
  DeviceManager *me = manager_of(iface);
  BOOL wake = FALSE;
  HRESULT hr = S_OK;
  (void)save_state;      /* (a Direct3D 9 notion: the DXGI manager ignores it) */
  EnterCriticalSection(&me->cs);
  DeviceHandle *entry = manager_handle(me, handle);
  if (!entry) hr = E_HANDLE;
  else if (me->lock_thread != GetCurrentThreadId() || !entry->locks) hr = E_INVALIDARG;
  else {
    --entry->locks;
    if (--me->lock_depth == 0) {
      me->lock_thread = 0;
      wake = TRUE;
    }
  }
  LeaveCriticalSection(&me->cs);
  if (wake) WakeAllConditionVariable(&me->unlocked);
  return hr;
}
static const IMFDXGIDeviceManagerVtbl manager_vtbl = {
  manager_QueryInterface, manager_AddRef, manager_Release, manager_CloseDeviceHandle, manager_GetVideoService, manager_LockDevice, manager_OpenDeviceHandle,
  manager_ResetDevice, manager_TestDevice, manager_UnlockDevice,
};

static LONG g_manager_tokens;
EXPORT HRESULT WINAPI MFCreateDXGIDeviceManager(UINT *token, IMFDXGIDeviceManager **manager) {
  LARGE_INTEGER counter;
  if (!token || !manager) return E_POINTER;
  *manager = NULL;
  DeviceManager *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->IMFDXGIDeviceManager_iface.lpVtbl = (void *)&manager_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  InitializeConditionVariable(&me->unlocked);
  /* A token that another manager does not have and a program cannot guess from the last one: never zero. */
  counter.QuadPart = 0;
  QueryPerformanceCounter(&counter);
  UINT value = (UINT)counter.LowPart ^ (UINT)((ULONG_PTR)me >> 4) ^ ((UINT)InterlockedIncrement(&g_manager_tokens) * 0x9e3779b1u);
  value ^= value >> 15;
  value *= 0x2c1b3c6du;
  value ^= value >> 12;
  me->token = value ? value : 1;
  *token = me->token;
  *manager = &me->IMFDXGIDeviceManager_iface;
  return S_OK;
}

/* The process's shared manager: made by the first MFLockDXGIDeviceManager, and gone with the last MFUnlockDXGIDeviceManager. */
static CRITICAL_SECTION g_shared_manager_cs;
static IMFDXGIDeviceManager *g_shared_manager;
static UINT g_shared_manager_token;
static DWORD g_shared_manager_locks;
static void dxgi_module_init(void) { InitializeCriticalSection(&g_shared_manager_cs); }
EXPORT HRESULT WINAPI MFLockDXGIDeviceManager(UINT *token, IMFDXGIDeviceManager **manager) {
  HRESULT hr = S_OK;
  if (!manager) return E_POINTER;
  *manager = NULL;
  EnterCriticalSection(&g_shared_manager_cs);
  if (!g_shared_manager) hr = MFCreateDXGIDeviceManager(&g_shared_manager_token, &g_shared_manager);
  if (SUCCEEDED(hr)) {
    ++g_shared_manager_locks;
    *manager = g_shared_manager;
    IMFDXGIDeviceManager_AddRef(g_shared_manager);
    if (token) *token = g_shared_manager_token;
  }
  LeaveCriticalSection(&g_shared_manager_cs);
  return hr;
}
EXPORT HRESULT WINAPI MFUnlockDXGIDeviceManager(void) {
  IMFDXGIDeviceManager *released = NULL;
  EnterCriticalSection(&g_shared_manager_cs);
  if (g_shared_manager_locks && --g_shared_manager_locks == 0) {
    released = g_shared_manager;
    g_shared_manager = NULL;
    g_shared_manager_token = 0;
  }
  LeaveCriticalSection(&g_shared_manager_cs);
  if (released) IMFDXGIDeviceManager_Release(released);
  return S_OK;
}
